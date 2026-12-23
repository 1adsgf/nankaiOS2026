#include <default_pmm.h>
#include <defs.h>
#include <error.h>
#include <kmalloc.h>
#include <memlayout.h>
#include <mmu.h>
#include <pmm.h>
#include <proc.h>
#include <sbi.h>
#include <dtb.h>
#include <stdio.h>
#include <string.h>
#include <sync.h>
#include <vmm.h>
#include <riscv.h>

// virtual address of physical page array
struct Page *pages;
// amount of physical memory (in pages)
size_t npage = 0;
// The kernel image is mapped at VA=KERNBASE and PA=info.base
uint_t va_pa_offset;
// memory starts at 0x80000000 in RISC-V
const size_t nbase = DRAM_BASE / PGSIZE;

// virtual address of boot-time page directory
pde_t *boot_pgdir_va = NULL;
// physical address of boot-time page directory
uintptr_t boot_pgdir_pa;

// physical memory management
const struct pmm_manager *pmm_manager;

static void check_alloc_page(void);
static void check_pgdir(void);
static void check_boot_pgdir(void);

// init_pmm_manager - initialize a pmm_manager instance
static void init_pmm_manager(void)
{
    pmm_manager = &default_pmm_manager;
    cprintf("memory management: %s\n", pmm_manager->name);
    pmm_manager->init();
}

// init_memmap - call pmm->init_memmap to build Page struct for free memory
static void init_memmap(struct Page *base, size_t n)
{
    pmm_manager->init_memmap(base, n);
}

// alloc_pages - call pmm->alloc_pages to allocate a continuous n*PAGESIZE
// memory
struct Page *alloc_pages(size_t n)
{
    struct Page *page = NULL;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        page = pmm_manager->alloc_pages(n);
    }
    local_intr_restore(intr_flag);
    return page;
}

// free_pages - call pmm->free_pages to free a continuous n*PAGESIZE memory
void free_pages(struct Page *base, size_t n)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        pmm_manager->free_pages(base, n);
    }
    local_intr_restore(intr_flag);
}

// nr_free_pages - call pmm->nr_free_pages to get the size (nr*PAGESIZE)
// of current free memory
size_t nr_free_pages(void)
{
    size_t ret;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        ret = pmm_manager->nr_free_pages();
    }
    local_intr_restore(intr_flag);
    return ret;
}

//lab2 请补充你在lab2中的代码
static void page_init(void) {
    extern char end[];
    const uintptr_t kernel_pa = KERNBASE - PHYSICAL_MEMORY_OFFSET;

    // Get the physical memory range reported by the device tree.
    uint64_t mem_base = get_memory_base();
    uint64_t mem_size = get_memory_size();

    // The device tree information must describe a usable memory range that
    // contains the kernel image; otherwise there is nothing to manage.
    if (mem_size == 0 || mem_base < DRAM_BASE ||
        mem_base > kernel_pa) {
        panic("page_init: invalid physical memory range from DTB");
    }
    if (mem_size > (uint64_t)-1 - mem_base) {
        panic("page_init: physical memory range overflows");
    }

    uint64_t mem_end = mem_base + mem_size;

    // The kernel image must be inside the detected physical memory.
    if (mem_end <= kernel_pa) {
        panic("page_init: kernel image is outside physical memory");
    }

    // npage is the upper bound (as a page number) of the physical pages
    // described by the page descriptor array; nbase is the first page number
    // that has a descriptor.
    npage = PPN(mem_end);
    if (npage <= nbase) {
        panic("page_init: no physical page to manage");
    }

    // The boot page table maps KERNBASE to kernel_pa.
    va_pa_offset = PHYSICAL_MEMORY_OFFSET;

    // All physical pages that have a descriptor: [nbase, npage).
    size_t page_count = npage - nbase;

    // Put the page descriptor array right after the kernel image, page
    // aligned, so that it never overlaps the kernel itself.
    uintptr_t pages_va = ROUNDUP((uintptr_t)end, PGSIZE);
    pages = (struct Page *)pages_va;

    // End (exclusive, page aligned) of the physical memory occupied by the
    // page descriptor array.
    uintptr_t pages_end_va =
        ROUNDUP(pages_va + page_count * sizeof(struct Page), PGSIZE);
    uintptr_t pages_end_pa = PADDR(pages_end_va);

    if (pages_end_pa > mem_end) {
        panic("page_init: page descriptor array does not fit in memory");
    }

    // Initially every described page is reserved: OpenSBI, the kernel image
    // and the page descriptor array must never be handed to the allocator.
    for (size_t i = 0; i < page_count; i++) {
        struct Page *p = pages + i;
        p->flags = 0;
        p->property = 0;
        set_page_ref(p, 0);
        SetPageReserved(p);
    }

    // The first free page is the first complete page after the kernel image
    // and the page descriptor array, excluding OpenSBI and the kernel image.
    uintptr_t free_start_pa = pages_end_pa;
    size_t free_pages = 0;
    if (free_start_pa < mem_end) {
        ppn_t free_start_ppn = PPN(free_start_pa);
        if (free_start_ppn < npage) {
            free_pages = npage - free_start_ppn;
        }
    }

    // Only register the free area when at least one complete page exists.
    if (free_pages > 0) {
        init_memmap(pa2page(free_start_pa), free_pages);
    }

    cprintf("Physical memory: 0x%016lx - 0x%016lx, size: 0x%016lx bytes\n",
            (uint64_t)mem_base, (uint64_t)(mem_end - 1), mem_size);
    cprintf("npage: 0x%lx, pages: 0x%016lx (physical 0x%016lx)\n",
            (uint64_t)npage, (uint64_t)(uintptr_t)pages,
            (uint64_t)PADDR((uintptr_t)pages));
    cprintf("Free physical memory: 0x%016lx - 0x%016lx, %lu pages\n",
            (uint64_t)free_start_pa, (uint64_t)(mem_end - 1),
            (unsigned long)free_pages);
}

// boot_map_segment - setup&enable the paging mechanism
// parameters
//  la:   linear address of this memory need to map (after x86 segment map)
//  size: memory size
//  pa:   physical address of this memory
//  perm: permission of this memory
static void boot_map_segment(pde_t *pgdir, uintptr_t la, size_t size,
                             uintptr_t pa, uint32_t perm)
{
    assert(PGOFF(la) == PGOFF(pa));
    size_t n = ROUNDUP(size + PGOFF(la), PGSIZE) / PGSIZE;
    la = ROUNDDOWN(la, PGSIZE);
    pa = ROUNDDOWN(pa, PGSIZE);
    for (; n > 0; n--, la += PGSIZE, pa += PGSIZE)
    {
        pte_t *ptep = get_pte(pgdir, la, 1);
        assert(ptep != NULL);
        *ptep = pte_create(pa >> PGSHIFT, PTE_V | perm);
    }
}

// boot_alloc_page - allocate one page using pmm->alloc_pages(1)
// return value: the kernel virtual address of this allocated page
// note: this function is used to get the memory for PDT(Page Directory
// Table)&PT(Page Table)
static void *boot_alloc_page(void)
{
    struct Page *p = alloc_page();
    if (p == NULL)
    {
        panic("boot_alloc_page failed.\n");
    }
    return page2kva(p);
}

// pmm_init - setup a pmm to manage physical memory, build PDT&PT to setup
// paging mechanism
//         - check the correctness of pmm & paging mechanism, print PDT&PT
void pmm_init(void)
{
    // We need to alloc/free the physical memory (granularity is 4KB or other
    // size).
    // So a framework of physical memory manager (struct pmm_manager)is defined
    // in pmm.h
    // First we should init a physical memory manager(pmm) based on the
    // framework.
    // Then pmm can alloc/free the physical memory.
    // Now the first_fit/best_fit/worst_fit/buddy_system pmm are available.
    init_pmm_manager();

    // detect physical memory space, reserve already used memory,
    // then use pmm->init_memmap to create free page list
    page_init();

    // use pmm->check to verify the correctness of the alloc/free function in a
    // pmm
    check_alloc_page();

    // create boot_pgdir, an initial page directory(Page Directory Table, PDT)
    extern char boot_page_table_sv39[];
    boot_pgdir_va = (pte_t *)boot_page_table_sv39;
    boot_pgdir_pa = PADDR(boot_pgdir_va);
    // The kernel is executing at its higher-half address now.
    boot_pgdir_va[PDX1(DRAM_BASE)] = 0;
    flush_tlb();

    check_pgdir();

    static_assert(KERNBASE % PTSIZE == 0 && KERNTOP % PTSIZE == 0);

    // now the basic virtual memory map(see memalyout.h) is established.
    // check the correctness of the basic virtual memory map.
    check_boot_pgdir();

    kmalloc_init();
}

// get_pte - get pte and return the kernel virtual address of this pte for la
//        - if the PT contians this pte didn't exist, alloc a page for PT
// parameter:
//  pgdir:  the kernel virtual base address of PDT
//  la:     the linear address need to map
//  create: a logical value to decide if alloc a page for PT
// return vaule: the kernel virtual address of this pte
pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create)
{
    pde_t *pdep1 = &pgdir[PDX1(la)];
    if (!(*pdep1 & PTE_V))
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            return NULL;
        }
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        *pdep1 = ptd_create(page2ppn(page));
    }

    pde_t *pdep0 = &((pde_t *)KADDR(PDE_ADDR(*pdep1)))[PDX0(la)];
    if (!(*pdep0 & PTE_V))
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            return NULL;
        }
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        *pdep0 = ptd_create(page2ppn(page));
    }
    return &((pte_t *)KADDR(PDE_ADDR(*pdep0)))[PTX(la)];
}

// get_page - get related Page struct for linear address la using PDT pgdir
struct Page *get_page(pde_t *pgdir, uintptr_t la, pte_t **ptep_store)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep_store != NULL)
    {
        *ptep_store = ptep;
    }
    if (ptep != NULL && *ptep & PTE_V)
    {
        return pte2page(*ptep);
    }
    return NULL;
}

static void page_update_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep, pte_t pte)
{
    *ptep = pte;
    // Order the PTE store and any later page reuse around sfence.vma.
    asm volatile("" ::: "memory");
    tlb_invalidate(pgdir, la);//使 la 对应的旧地址翻译失效。映射目标或权限变化后，CPU 需要重新查表。
    asm volatile("" ::: "memory");
}

// page_remove_pte - free an Page sturct which is related linear address la
//                - and clean(invalidate) pte which is related linear address la
// note: PT is changed, so the TLB need to be invalidate
static inline void page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep)
{
    if (*ptep & PTE_V)
    {
        struct Page *page = pte2page(*ptep);
        page_update_pte(pgdir, la, ptep, 0);
        if (page_ref_dec(page) == 0)
        {
            free_page(page);
        }
    }
}

void unmap_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do
    {
        pte_t *ptep = get_pte(pgdir, start, 0);
        if (ptep == NULL)
        {
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (*ptep != 0)
        {
            page_remove_pte(pgdir, start, ptep);
        }
        start += PGSIZE;
    } while (start != 0 && start < end);
}

static bool page_table_empty(const pte_t *table)
{
    for (size_t i = 0; i < NPTEENTRY; i++)
    {
        if (table[i] & PTE_V)
        {
            return 0;
        }
    }
    return 1;
}

void exit_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    uintptr_t d1start, d0start;
    pde_t *pd0, pde1, pde0;
    d1start = ROUNDDOWN(start, PDSIZE);
    d0start = ROUNDDOWN(start, PTSIZE);
    do
    {
        // level 1 page directory entry
        pde1 = pgdir[PDX1(d1start)];
        // if there is a valid entry, get into level 0
        // and try to free all page tables pointed to by
        // all valid entries in level 0 page directory,
        // then try to free this level 0 page directory
        // and update level 1 entry
        if (pde1 & PTE_V)
        {
            pd0 = page2kva(pde2page(pde1));
            do
            {
                pde0 = pd0[PDX0(d0start)];
                if (pde0 & PTE_V)
                {
                    if (page_table_empty(page2kva(pde2page(pde0))))
                    {
                        pd0[PDX0(d0start)] = 0;
                        free_page(pde2page(pde0));
                    }
                }
                d0start += PTSIZE;
            } while (d0start != 0 && d0start < d1start + PDSIZE && d0start < end);
            // free level 0 page directory only when all pde0s in it are already invalid
            if (page_table_empty(pd0))
            {
                pgdir[PDX1(d1start)] = 0;
                free_page(pde2page(pde1));
            }
        }
        d1start += PDSIZE;
        d0start = d1start;
    } while (d1start != 0 && d1start < end);
}


//lab5 function3 2411584 
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end) && to != from);

    for (uintptr_t la = start; la < end; la += PGSIZE)
    {
        pte_t *pte;
        struct Page *source = get_page(from, la, &pte);
        if (source == NULL)
        {
            continue;
        }

        uint32_t perm = *pte & PTE_USER;
        if (share)
        {
            int ret = page_insert(to, source, la, perm);
            if (ret != 0)
            {
                return ret;
            }
        }
        else
        {
            struct Page *page = pgdir_alloc_page(to, la, perm);
            if (page == NULL)
            {
                return -E_NO_MEM;
            }
            memcpy(page2kva(page), page2kva(source), PGSIZE);
        }
    }
    return 0;
}

//lab4 请补充你在lab4中的代码

int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm)
{
    pte_t *ptep = get_pte(pgdir, la, 1);//找页表项
    if (ptep == NULL)
    {
        return -E_NO_MEM;
    }

    pte_t old_pte = *ptep;
    struct Page *old_page = (old_pte & PTE_V) ? pte2page(old_pte) : NULL;
    if (old_page != page)
    {
        page_ref_inc(page);
    }

    page_update_pte(pgdir, la, ptep, pte_create(page2ppn(page), perm));
    if (old_page != NULL && old_page != page && page_ref_dec(old_page) == 0)
    {
        free_page(old_page);
    }
    return 0;
}

void page_remove(pde_t *pgdir, uintptr_t la)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep != NULL)
    {
        page_remove_pte(pgdir, la, ptep);
    }
}

// invalidate a TLB entry, but only if the page tables being
// edited are the ones currently in use by the processor.
void tlb_invalidate(pde_t *pgdir, uintptr_t la)
{
    asm volatile("sfence.vma %0" : : "r"(la));
}

// pgdir_alloc_page - call alloc_page & page_insert functions to
//                  - allocate a page size memory & setup an addr map
//                  - pa<->la with linear address la and the PDT pgdir
struct Page *pgdir_alloc_page(pde_t *pgdir, uintptr_t la, uint32_t perm)
{
    struct Page *page = alloc_page();
    if (page != NULL)
    {
        if (page_insert(pgdir, page, la, perm) != 0)
        {
            free_page(page);
            return NULL;
        }
        // swap_map_swappable(check_mm_struct, la, page, 0);
        page->pra_vaddr = la;
        assert(page_ref(page) == 1);
        // cprintf("get No. %d  page: pra_vaddr %x, pra_link.prev %x,
        // pra_link_next %x in pgdir_alloc_page\n", (page-pages),
        // page->pra_vaddr,page->pra_page_link.prev,
        // page->pra_page_link.next);
    }

    return page;
}

static void check_alloc_page(void)
{
    pmm_manager->check();
    cprintf("check_alloc_page() succeeded!\n");
}

static void check_pgdir(void)
{
    // assert(npage <= KMEMSIZE / PGSIZE);
    // The memory starts at 2GB in RISC-V
    // so npage is always larger than KMEMSIZE / PGSIZE
    size_t nr_free_store;

    nr_free_store = nr_free_pages();

    assert(npage <= KERNTOP / PGSIZE);
    assert(boot_pgdir_va != NULL && (uint32_t)PGOFF(boot_pgdir_va) == 0);
    assert(get_page(boot_pgdir_va, 0x0, NULL) == NULL);

    struct Page *p1, *p2;
    p1 = alloc_page();
    assert(page_insert(boot_pgdir_va, p1, 0x0, 0) == 0);

    pte_t *ptep;
    assert((ptep = get_pte(boot_pgdir_va, 0x0, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert(page_ref(p1) == 1);

    ptep = (pte_t *)KADDR(PDE_ADDR(boot_pgdir_va[0]));
    ptep = (pte_t *)KADDR(PDE_ADDR(ptep[0])) + 1;
    assert(get_pte(boot_pgdir_va, PGSIZE, 0) == ptep);

    p2 = alloc_page();
    assert(page_insert(boot_pgdir_va, p2, PGSIZE, PTE_U | PTE_W) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(*ptep & PTE_U);
    assert(*ptep & PTE_W);
    assert((boot_pgdir_va[0] & PTE_U) == 0);
    assert(page_ref(p2) == 1);

    assert(page_insert(boot_pgdir_va, p1, PGSIZE, 0) == 0);
    assert(page_ref(p1) == 2);
    assert(page_ref(p2) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert((*ptep & PTE_U) == 0);

    page_remove(boot_pgdir_va, 0x0);
    assert(page_ref(p1) == 1);
    assert(page_ref(p2) == 0);

    page_remove(boot_pgdir_va, PGSIZE);
    assert(page_ref(p1) == 0);
    assert(page_ref(p2) == 0);

    assert(page_ref(pde2page(boot_pgdir_va[0])) == 1);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_pgdir() succeeded!\n");
}

static void check_boot_pgdir(void)
{
    size_t nr_free_store;
    pte_t *ptep;
    int i;

    nr_free_store = nr_free_pages();

    for (i = ROUNDDOWN(KERNBASE, PGSIZE); i < npage * PGSIZE; i += PGSIZE)
    {
        assert((ptep = get_pte(boot_pgdir_va, (uintptr_t)KADDR(i), 0)) != NULL);
        assert(PTE_ADDR(*ptep) == i);
    }

    assert(boot_pgdir_va[0] == 0);

    struct Page *p;
    p = alloc_page();
    assert(page_insert(boot_pgdir_va, p, 0x100, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 1);
    assert(page_insert(boot_pgdir_va, p, 0x100 + PGSIZE, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 2);

    const char *str = "ucore: Hello world!!";
    strcpy((void *)0x100, str);
    assert(strcmp((void *)0x100, (void *)(0x100 + PGSIZE)) == 0);

    *(char *)(page2kva(p) + 0x100) = '\0';
    assert(strlen((const char *)0x100) == 0);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(p);
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_boot_pgdir() succeeded!\n");
}

static void perm2str(int perm, char str[5])
{
    str[0] = (perm & PTE_U) ? 'u' : '-';
    str[1] = (perm & PTE_R) ? 'r' : '-';
    str[2] = (perm & PTE_W) ? 'w' : '-';
    str[3] = (perm & PTE_X) ? 'x' : '-';
    str[4] = '\0';
}

// Find the next run of valid entries with the same permissions.
static int get_pgtable_items(const pte_t *table, size_t start, size_t limit,
                            size_t *first, size_t *last)
{
    while (start < limit && !(table[start] & PTE_V))
    {
        start++;
    }
    if (start == limit)
    {
        return 0;
    }

    *first = start;
    int perm = table[start++] & PTE_USER;
    while (start < limit && (table[start] & PTE_USER) == perm)
    {
        start++;
    }
    *last = start;
    return perm;
}

static void print_user_page_table(const pte_t *table, uintptr_t base, size_t span)
{
    size_t remaining = (USERTOP - base) / span;
    size_t limit = remaining < NPTEENTRY ? remaining : NPTEENTRY;
    size_t first, last = 0;
    int perm;
    while ((perm = get_pgtable_items(table, last, limit, &first, &last)) != 0)
    {
        if (perm & (PTE_R | PTE_W | PTE_X))
        {
            uintptr_t start = base + first * span;
            uintptr_t end = base + last * span;
            if ((perm & PTE_U) && end > USERBASE)
            {
                char flags[5];
                perm2str(perm, flags);
                if (start < USERBASE)
                {
                    start = USERBASE;
                }
                cprintf("%016lx-%016lx %s\n", start, end, flags);
            }
        }
        else if (span > PGSIZE)
        {
            for (size_t i = first; i < last; i++)
            {
                print_user_page_table(KADDR(PDE_ADDR(table[i])),
                                      base + i * span, span / NPTEENTRY);
            }
        }
    }
}

void print_pgdir(void)
{
    if (current == NULL || current->mm == NULL || current->mm->pgdir == NULL)
    {
        cprintf("No user page table.\n");
        return;
    }

    cprintf("User page mappings (permissions):\n");
    print_user_page_table(current->mm->pgdir, 0, PDSIZE);
}
