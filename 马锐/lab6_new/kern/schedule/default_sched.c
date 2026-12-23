#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

//lab6 function2 2411584

static void RR_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->lab6_run_pool = NULL;
    rq->proc_num = 0;
    rq->max_time_slice = MAX_TIME_SLICE;
}

static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL && list_empty(&proc->run_link));
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
        proc->time_slice = rq->max_time_slice;
    list_add_before(&rq->run_list, &proc->run_link);
    proc->rq = rq;
    rq->proc_num++;
}

static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0 && !list_empty(&proc->run_link));
    list_del_init(&proc->run_link);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *RR_pick_next(struct run_queue *rq)
{
    if (list_empty(&rq->run_list))
        return NULL;
    return le2proc(list_next(&rq->run_list), run_link);
}

static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->time_slice > 0)
        proc->time_slice--;
    if (proc->time_slice == 0)
        proc->need_resched = 1;
}

struct sched_class default_sched_class = {
    .name = "RR_scheduler",
    .init = RR_init,
    .enqueue = RR_enqueue,
    .dequeue = RR_dequeue,
    .pick_next = RR_pick_next,
    .proc_tick = RR_proc_tick,
};

// Challenge 1. Both policies run until yield, block or exit.
static void fifo_tick(struct run_queue *rq, struct proc_struct *proc)
{
}

struct sched_class fifo_sched_class = {
    .name = "FIFO_scheduler",
    .init = RR_init,
    .enqueue = RR_enqueue,
    .dequeue = RR_dequeue,
    .pick_next = RR_pick_next,
    .proc_tick = fifo_tick,
};

static void sjf_tick(struct run_queue *rq, struct proc_struct *proc)
{
    proc->burst_ticks++;
}

static void sjf_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->runs != 0)
        proc->last_burst = proc->burst_ticks ? proc->burst_ticks : 1;
    else if (proc->last_burst == 0)
        proc->last_burst = rq->max_time_slice;
    proc->burst_ticks = 0;
    RR_enqueue(rq, proc);
}

static struct proc_struct *sjf_pick_next(struct run_queue *rq)
{
    struct proc_struct *best = NULL;
    list_entry_t *head = &rq->run_list;
    for (list_entry_t *le = list_next(head); le != head; le = list_next(le))
    {
        struct proc_struct *p = le2proc(le, run_link);
        if (best == NULL || p->last_burst < best->last_burst)
            best = p;
    }
    return best;
}

struct sched_class sjf_sched_class = {
    .name = "SJF_scheduler",
    .init = RR_init,
    .enqueue = sjf_enqueue,
    .dequeue = RR_dequeue,
    .pick_next = sjf_pick_next,
    .proc_tick = sjf_tick,
};
