#ifdef SCHED_BENCH
#include <default_sched.h>
#include <proc.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Run the actual callbacks with a deterministic clock and simultaneous arrivals.
static void run_case(struct sched_class *sc, int id, const int length[3])
{
    static struct proc_struct jobs[3];
    struct run_queue queue;
    int left[3], time = 0, response = 0, turnaround = 0, dispatches = 0;
    memset(jobs, 0, sizeof(jobs));
    sc->init(&queue);
    for (int i = 0; i < 3; i++)
    {
        list_init(&jobs[i].run_link);
        jobs[i].last_burst = left[i] = length[i];
        sc->enqueue(&queue, &jobs[i]);
    }
    while (queue.proc_num)
    {
        struct proc_struct *p = sc->pick_next(&queue);
        sc->dequeue(&queue, p);
        int i = p - jobs;
        if (p->runs++ == 0)
            response += time;
        dispatches++;
        p->need_resched = 0;
        do
        {
            time++;
            left[i]--;
            sc->proc_tick(&queue, p);
        } while (left[i] && !p->need_resched);
        if (left[i])
            sc->enqueue(&queue, p);
        else
            turnaround += time;
    }
    assert(sc->pick_next(&queue) == NULL);
    cprintf("case %d %s response=%d wait=%d turnaround=%d dispatches=%d\n",
            id, sc->name, response, turnaround - time, turnaround, dispatches);
}

void sched_bench(void)
{
    const int cases[][3] = {{12, 2, 4}, {6, 6, 6}, {2, 4, 12}};
    for (int i = 0; i < 3; i++)
    {
        run_case(&fifo_sched_class, i, cases[i]);
        run_case(&sjf_sched_class, i, cases[i]);
        run_case(&default_sched_class, i, cases[i]);
    }
}
#endif
