#include <stdio.h>
#include <ulib.h>

int zero;

int
main(void) {
    int result;
    // Exercise the RISC-V instruction directly, since C division by zero is undefined.
    asm volatile("divw %0, %1, %2" : "=r"(result) : "r"(1), "r"(zero));
    cprintf("value is %d.\n", result);
    panic("FAIL: T.T\n");
}

