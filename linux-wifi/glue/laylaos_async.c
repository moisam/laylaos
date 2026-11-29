#include <linux/workqueue.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>
#include <linux/timer.h>
#include <linux/hrtimer.h>
#include <linux/jiffies.h>
#include <linux/completion.h>
#include "laylaos_glue.h"

#define MAX_CORES                       32
#define ASYNC_QUEUE_SIZE                32

extern void *get_cur_task(void);
extern int32_t get_cpuid(void);

static struct native_mutex_t bh_mutex[MAX_CORES];
volatile void *bh_owner[MAX_CORES] = { NULL };
int bh_nest_count[MAX_CORES] = { 0 };

void laylaos_bh_lock(const char *caller, int line);
void laylaos_bh_unlock(void);


struct async_job_with_delay_t
{
    struct delayed_work *dwork;
    struct workqueue_struct *wq;
    int cpu;
    unsigned long long when;
};

struct async_job_t
{
    union
    {
        struct work_struct *work;
        struct tasklet_struct *tasklet;
        struct timer_list *timer;
        struct hrtimer *hrtimer;
        struct async_job_with_delay_t dwork;
    };
};

struct async_queue_t
{
    struct async_job_t jobs[ASYNC_QUEUE_SIZE];
    volatile uint32_t head;
    volatile uint32_t tail;
    struct native_mutex_t queue_lock; 
};


static volatile struct async_queue_t wq_queue = { 0, };
static volatile struct async_queue_t dwq_queue = { 0, };
static volatile struct async_queue_t tasklet_queue = { 0, };
static volatile struct async_queue_t timer_queue = { 0, };
static volatile struct async_queue_t hrtimer_queue = { 0, };

volatile struct task_t *wq_task = NULL;
volatile struct task_t *dwq_task = NULL;
volatile struct task_t *tasklet_task = NULL;
volatile struct task_t *timer_task = NULL;

struct timer_list *running_timer = NULL;
struct hrtimer *hrrunning_timer = NULL;


void wlan_init_queues(void)
{
    init_native_mutex(&wq_queue.queue_lock);
    init_native_mutex(&dwq_queue.queue_lock);
    init_native_mutex(&tasklet_queue.queue_lock);
    init_native_mutex(&timer_queue.queue_lock);
    init_native_mutex(&hrtimer_queue.queue_lock);

    for(int i = 0; i < MAX_CORES; i++)
    {
        init_native_mutex(&bh_mutex[i]);
        bh_owner[i] = NULL;
        bh_nest_count[i] = 0;
    }
}


/* ==========================================================================
 * WORKQUEUES
 * ========================================================================== */

/* The driver looks for pre-defined system execution threads */
struct workqueue_struct *system_wq             = (struct workqueue_struct *)0x1;
struct workqueue_struct *system_dfl_wq         = (struct workqueue_struct *)0x2;
struct workqueue_struct *system_freezable_wq   = (struct workqueue_struct *)0x3;
struct workqueue_struct *system_percpu_wq      = (struct workqueue_struct *)0x4;
struct workqueue_struct *system_power_efficient_wq = (struct workqueue_struct *)0x5;

unsigned long __preempt_count = 0;
unsigned long this_cpu_off = 0;


void wq_worker_func(void *arg)
{
    (void)arg;

    struct async_job_t current_job = { 0, };

    while(1)
    {
        volatile int has_job = 0;

        native_mutex_lock(&(wq_queue.queue_lock));

        //printk("wq_worker_func: head %d, tail %d\n", wq_queue.head, wq_queue.tail);
        //screen_refresh(NULL);

        if(wq_queue.head != wq_queue.tail)
        {
            current_job = wq_queue.jobs[wq_queue.tail];
            __atomic_store_n(&(wq_queue.jobs[wq_queue.tail].work), NULL, __ATOMIC_SEQ_CST);
            wq_queue.tail = (wq_queue.tail + 1) % ASYNC_QUEUE_SIZE;
            has_job = 1;

            if(current_job.work)
            {
                __atomic_store_n(&(current_job.work->is_pending), 0, __ATOMIC_SEQ_CST);
                __atomic_store_n(&(current_job.work->is_running), 1, __ATOMIC_SEQ_CST);
            }
        }

        native_mutex_unlock(&(wq_queue.queue_lock));

        if(has_job)
        {
            if(current_job.work)
            {
                //printk("wq_worker_func: func %lx, job %lx\n", current_job.work->func, current_job.work);
                //screen_refresh(NULL);
                //switch_tty(1);
                //printk("wq_worker_func: func %lx, job %lx\n", current_job.work->func, current_job.work);

                if(current_job.work->func)
                {
                    current_job.work->func(current_job.work);
                }

                __atomic_store_n(&(current_job.work->is_running), 0, __ATOMIC_SEQ_CST);
                //printk("wq_worker_func: func %lx, job %lx -- done\n", current_job.work->func, current_job.work);
                //screen_refresh(NULL);
                //printk("wq_worker_func: func %lx, job %lx - done\n", current_job.work->func, current_job.work);
            }
        }
        else
        {
            //printk("wq_worker_func: NO JOBS\n");
            //screen_refresh(NULL);

            //mod_task_timeout(&wq_task, 10);
            mod_task_sleep(&wq_task);
        }
    }
}

void dwq_worker_func(void *arg)
{
    (void)arg;

    struct async_job_with_delay_t current_job = { 0, };

    while(1)
    {
        volatile int i;
        unsigned long long when;

        native_mutex_lock(&(dwq_queue.queue_lock));

        for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
        {
            if(dwq_queue.jobs[i].dwork.dwork == NULL)
            {
                continue;
            }

            when = __atomic_load_n(&(dwq_queue.jobs[i].dwork.when), __ATOMIC_SEQ_CST);

            if(when && when < ticks)
            {
                current_job = dwq_queue.jobs[i].dwork;

                __atomic_store_n(&(dwq_queue.jobs[i].dwork.dwork), NULL, __ATOMIC_SEQ_CST);
                __atomic_store_n(&(dwq_queue.jobs[i].dwork.when), 0, __ATOMIC_SEQ_CST);

                native_mutex_unlock(&(dwq_queue.queue_lock));

                //switch_tty(1);
                //printk("dwq_worker_func: cpu %d, job %lx\n", current_job.cpu, current_job.wq);

                queue_work_on(current_job.cpu, 
                              current_job.wq,
                              &current_job.dwork->work);

                native_mutex_lock(&(dwq_queue.queue_lock));
            }
        }

        native_mutex_unlock(&(dwq_queue.queue_lock));

        mod_task_timeout(&dwq_task, 10);
        /*
        set_task_waitchan(this_core->cur_task, &dwq_task);
        block_task_timeout(this_core->cur_task, 50);
        */
    }
}

struct workqueue_struct *alloc_workqueue_noprof(const char *fmt, unsigned int flags, 
                                                 int max_active, ...)
{
    /* Return a mock pointer */
    return (struct workqueue_struct *)0x99;
}

void destroy_workqueue(struct workqueue_struct *wq)
{
    return;
}

bool queue_work_on(int cpu, struct workqueue_struct *wq, struct work_struct *work)
{
    if(!work)
    {
        //switch_tty(1);
        //printk("queue_work_on: cancel\n");
        unblock_task_no_preempt(wq_task);
        return false;
    }

    // avoid duplicates
    uint32_t i;

    native_mutex_lock(&(wq_queue.queue_lock));

    if(__atomic_load_n(&(work->is_pending), __ATOMIC_SEQ_CST))
    {
        //switch_tty(1);
        //printk("queue_work_on: func %lx, job %lx - already queued\n", work->func, work);
        native_mutex_unlock(&(wq_queue.queue_lock));
        unblock_task_no_preempt(wq_task);
        return true;
    }
    /*
    for(i = wq_queue.tail; i != wq_queue.head; i = (i + 1) % ASYNC_QUEUE_SIZE)
    {
        if(wq_queue.jobs[i].work &&
           wq_queue.jobs[i].work == work &&
           wq_queue.jobs[i].work->func == work->func)
        {
            native_mutex_unlock(&(wq_queue.queue_lock));
            return true;
        }
    }
    */

    // add new work item
    uint32_t next_head = (wq_queue.head + 1) % ASYNC_QUEUE_SIZE;

    if(next_head != wq_queue.tail)
    {
        __atomic_store_n(&(work->is_pending), 1, __ATOMIC_SEQ_CST);
        //__atomic_store_n(&(work->is_running), 0, __ATOMIC_SEQ_CST);
        wq_queue.jobs[wq_queue.head].work = work;
        wq_queue.head = next_head;
    }
    else
    {
        //switch_tty(1);
        printk("wlan: wq queue overflow!\n");
        //printk("wq_worker_func: head %d, tail %d\n", wq_queue.head, wq_queue.tail);
        //screen_refresh(NULL);
        //for(;;);
        native_mutex_unlock(&(wq_queue.queue_lock));
        unblock_task_no_preempt(wq_task);
        return false;
    }

    native_mutex_unlock(&(wq_queue.queue_lock));
    unblock_task_no_preempt(wq_task);

    return true;
}

bool queue_delayed_work_on(int cpu, struct workqueue_struct *wq, 
                           struct delayed_work *dwork, unsigned long delay)
{
    volatile int i;

    if(!dwork)
    {
        return false;
    }

    if(delay == 0)
    {
        return queue_work_on(cpu, wq, &dwork->work);
    }

    native_mutex_lock(&(dwq_queue.queue_lock));

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        if(dwq_queue.jobs[i].dwork.dwork == NULL)
        {
            dwq_queue.jobs[i].dwork.wq = wq;
            dwq_queue.jobs[i].dwork.cpu = cpu;
            __atomic_store_n(&(dwq_queue.jobs[i].dwork.when), (ticks + delay), __ATOMIC_SEQ_CST);
            __atomic_store_n(&(dwq_queue.jobs[i].dwork.dwork), dwork, __ATOMIC_SEQ_CST);
            break;
        }
    }

    native_mutex_unlock(&(dwq_queue.queue_lock));

    return (i == ASYNC_QUEUE_SIZE) ? false : true;
}

/*
 * This function should cancel work if it is not running.
 * It currently simply waits for work to finish and then return.
 */
bool cancel_work_sync(struct work_struct *work)
{
    unblock_task_no_preempt(wq_task);

    volatile bool pending = __atomic_load_n(&(work->is_pending), __ATOMIC_SEQ_CST);
    volatile bool running = __atomic_load_n(&(work->is_running), __ATOMIC_SEQ_CST);

    while(pending || running)
    {
        scheduler();
        //__asm__ __volatile__("pause":::"memory");
        pending = __atomic_load_n(&(work->is_pending), __ATOMIC_SEQ_CST);
        running = __atomic_load_n(&(work->is_running), __ATOMIC_SEQ_CST);
    }

    return true;
}

bool cancel_delayed_work(struct delayed_work *dwork)
{
    volatile int i;
    unsigned long long when;
    struct delayed_work *__dwork;

    if(!dwork)
    {
        return false;
    }

    native_mutex_lock(&(dwq_queue.queue_lock));

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        __dwork = __atomic_load_n(&(dwq_queue.jobs[i].dwork.dwork), __ATOMIC_SEQ_CST);

        if(__dwork == dwork)
        {
            when = __atomic_load_n(&(dwq_queue.jobs[i].dwork.when), __ATOMIC_SEQ_CST);

            if(when)
            {
                __atomic_store_n(&(dwq_queue.jobs[i].dwork.dwork), NULL, __ATOMIC_SEQ_CST);
                __atomic_store_n(&(dwq_queue.jobs[i].dwork.when), 0, __ATOMIC_SEQ_CST);
            }

            native_mutex_unlock(&(dwq_queue.queue_lock));

            return when ? true : false;
        }
    }

    native_mutex_unlock(&(dwq_queue.queue_lock));

    return false;
}

bool cancel_delayed_work_sync(struct delayed_work *dwork)
{
    cancel_delayed_work(dwork);
    cancel_work_sync(&dwork->work);

    return true;
}

void __flush_workqueue(struct workqueue_struct *wq)
{
    while(1)
    {
        native_mutex_lock(&(wq_queue.queue_lock));
        volatile uint32_t head = wq_queue.head;
        volatile uint32_t tail = wq_queue.tail;
        native_mutex_unlock(&(wq_queue.queue_lock));

        if(head != tail)
        {
            unblock_task_no_preempt(wq_task);
            mod_task_timeout(&wq_task, 10);
            /*
            set_task_waitchan(this_core->cur_task, &wq_task);
            block_task_timeout(this_core->cur_task, 10);
            */
        }
        else
        {
            break;
        }
    }
}

void finish_wait(wait_queue_head_t *wq_head, wait_queue_entry_t *wait)
{
    return;
}

int __wake_up(struct wait_queue_head *wq_head, unsigned int mode, int nr_exclusive, void *key)
{
    unblock_task_no_preempt(wq_task);

    if(!wq_head)
    {
        return 0;
    }

    return 1;
}

long prepare_to_wait_event(struct wait_queue_head *wq_head, struct wait_queue_entry *wait, int state)
{
    /* 
     * Set thread state to sleep (e.g. TASK_INTERRUPTIBLE). 
     */
    return 0;
}

void __init_waitqueue_head(struct wait_queue_head *wq_head, const char *name, struct lock_class_key *key)
{
    return;
}

void __init_swait_queue_head(struct swait_queue_head *q, const char *name, struct lock_class_key *key)
{
    return;
}

void init_wait_entry(struct wait_queue_entry *wq_entry, int flags)
{
    return;
}

/* Asynchronous bottom-half hardware processing triggers */
bool irq_work_queue(struct irq_work *work)
{
    return true; 
}

bool flush_work(struct work_struct *work)
{
    return cancel_work_sync(work);
}

bool flush_delayed_work(struct delayed_work *dwork)
{
    if(!dwork)
    {
        return false;
    }

    return flush_work(&dwork->work);
}

/* ==========================================================================
 * TASKLETS (Bottom-Half Fast Handlers)
 * ========================================================================== */

void tasklet_worker_func(void *arg)
{
    (void)arg;

    struct async_job_t current_job = { 0, };

    while(1)
    {
        volatile int has_job = 0;

        native_mutex_lock(&(tasklet_queue.queue_lock));

        //printk("tasklet_worker_func: head %d, tail %d\n", tasklet_queue.head, tasklet_queue.tail);
        //screen_refresh(NULL);

        if(tasklet_queue.head != tasklet_queue.tail)
        {
            current_job = tasklet_queue.jobs[tasklet_queue.tail];
            __atomic_store_n(&(tasklet_queue.jobs[tasklet_queue.tail].tasklet), NULL, __ATOMIC_SEQ_CST);
            tasklet_queue.tail = (tasklet_queue.tail + 1) % ASYNC_QUEUE_SIZE;
            has_job = 1;

            if(current_job.tasklet)
            {
                __sync_or_and_fetch(&(current_job.tasklet->state), (1 << TASKLET_STATE_RUN));
                __sync_and_and_fetch(&(current_job.tasklet->state), ~(1 << TASKLET_STATE_SCHED));
            }
        }

        native_mutex_unlock(&(tasklet_queue.queue_lock));

        if(has_job)
        {
            if(current_job.tasklet)
            {
                struct tasklet_struct *t = current_job.tasklet;

                /*
                volatile unsigned long state = __atomic_load_n(&(current_job.tasklet->state), __ATOMIC_SEQ_CST);

                printk("tasklet_worker_func: state %x (%x), cb %lx\n", state, (1 << TASKLET_STATE_SCHED), current_job.tasklet->callback);
                char *z = (char *)current_job.tasklet->callback;
                for(int x = 0; x < 8; x++) printk("%x ", z[x]);
                printk("\n");
                */

                if(atomic_read(&t->count) != 0)
                {
                    //switch_tty(1);
                    //printk("tasklet_worker_func: cb %lx, count %d\n", t->callback, t->count);
                    //screen_refresh(NULL);
                    __tasklet_schedule(t);
                    mod_task_timeout(&tasklet_task, 2);
                    //printk("tasklet_worker_func: resume\n");
                    continue;
                }

                //switch_tty(1);
                //printk("tasklet_worker_func: cb %lx\n", t->callback);

                //if(state & (1 << TASKLET_STATE_SCHED))
                if(t->callback)
                {
                    laylaos_bh_lock(__func__, __LINE__);
                    t->callback(t);
                    laylaos_bh_unlock();
                }

                __sync_and_and_fetch(&(t->state), ~(1 << TASKLET_STATE_RUN));
                //printk("tasklet_worker_func: cb %lx - done\n", t->callback);
            }
        }
        else
        {
            mod_task_sleep(&tasklet_task);
            /*
            //set_task_waitchan(this_core->cur_task, &wq_task);
            //block_task_timeout(this_core->cur_task, 10);
            set_task_waitchan(this_core->cur_task, &tasklet_task);
            set_task_state(this_core->cur_task, TASK_SLEEPING);
            scheduler();
            */
        }
    }
}

void tasklet_setup(struct tasklet_struct *t, void (*func)(struct tasklet_struct *))
{
    if(!t)
    {
        return;
    }

    __atomic_store_n(&(t->next), NULL, __ATOMIC_SEQ_CST);
    __atomic_store_n(&(t->callback), func, __ATOMIC_SEQ_CST);
    __atomic_store_n(&(t->data), 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&(t->state), 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&(t->use_callback), true, __ATOMIC_SEQ_CST);
    atomic_set(&t->count, 0);
}

void __tasklet_schedule(struct tasklet_struct *t)
{
    if(!t)
    {
        unblock_task_no_preempt(tasklet_task);
        return;
    }

    /*
     * Tasklets are high-priority bottom halves. In Linux, they run right after
     * an interrupt handler before returning to user space.
     */

    native_mutex_lock(&(tasklet_queue.queue_lock));

    /*
    unsigned long state = __atomic_load_n(&(t->state), __ATOMIC_SEQ_CST);

    if(state & (1 << TASKLET_STATE_SCHED))
    {
        native_mutex_unlock(&(tasklet_queue.queue_lock));
        return;
    }
    */

    // add new tasklet
    uint32_t next_head = (tasklet_queue.head + 1) % ASYNC_QUEUE_SIZE;

    if(next_head != tasklet_queue.tail)
    {
        //__sync_or_and_fetch(&(t->state), (1 << TASKLET_STATE_SCHED));
        tasklet_queue.jobs[tasklet_queue.head].tasklet = t;
        tasklet_queue.head = next_head;
    }
    else
    {
        //switch_tty(1);
        printk("wlan: tasklet queue overflow!\n");
        //printk("tasklet_worker_func: head %d, tail %d\n", tasklet_queue.head, tasklet_queue.tail);
        //screen_refresh(NULL);
        //for(;;);
    }

    native_mutex_unlock(&(tasklet_queue.queue_lock));
    unblock_task_no_preempt(tasklet_task);
}

void tasklet_kill(struct tasklet_struct *t)
{
    unblock_task_no_preempt(tasklet_task);

    if(!t)
    {
        return;
    }

    /*
    native_mutex_lock(&(tasklet_queue.queue_lock));

    volatile unsigned long state = __atomic_load_n(&(t->state), __ATOMIC_SEQ_CST);

    if(state & (1 << TASKLET_STATE_SCHED))
    {
        __sync_and_and_fetch(&(t->state), ~(1 << TASKLET_STATE_SCHED));
    }

    native_mutex_unlock(&(tasklet_queue.queue_lock));

    while(state & (1 << TASKLET_STATE_RUN))
    {
        __asm__ __volatile__("pause":::"memory");
        state = __atomic_load_n(&(t->state), __ATOMIC_SEQ_CST);
    }
    */

    while(test_and_set_bit(TASKLET_STATE_SCHED, &t->state))
    {
        unblock_task_no_preempt(tasklet_task);
        __asm__ __volatile__("pause" ::: "memory");
    }

    tasklet_unlock_wait(t);

    clear_bit(TASKLET_STATE_SCHED, &t->state);
}

void tasklet_unlock_wait(struct tasklet_struct *t)
{
    if(!t)
    {
        return;
    }

    int32_t cpu = get_cpuid();
    struct task_t *cur = (struct task_t *)get_cur_task();
    int saved_nest = 0;

    // if we hold bh_mutex, release it while waiting for the running tasklet to finish
    if(cpu >= 0 && cpu < MAX_CORES && bh_owner[cpu] == cur && bh_nest_count[cpu] > 0)
    {
        saved_nest = bh_nest_count[cpu];
        bh_nest_count[cpu] = 0;
        bh_owner[cpu] = NULL;
        native_mutex_unlock(&bh_mutex[cpu]);
    }

    unblock_task_no_preempt(tasklet_task);

    while(__atomic_load_n(&(t->state), __ATOMIC_SEQ_CST) & (1 << TASKLET_STATE_RUN))
    {
        __asm__ __volatile__("pause" ::: "memory");
    }

    if(saved_nest > 0 && cpu >= 0 && cpu < MAX_CORES)
    {
        native_mutex_lock(&bh_mutex[cpu]);
        bh_owner[cpu] = cur;
        bh_nest_count[cpu] = saved_nest;
    }
}

void tasklet_unlock_spin_wait(struct tasklet_struct *t)
{
    tasklet_unlock_wait(t);
}


/* ==========================================================================
 * KERNEL TIMERS
 * ========================================================================== */

void timer_worker_func(void *arg)
{
    (void)arg;

    struct async_job_t current_job = { 0, };

    while(1)
    {
        volatile int i;
        unsigned long long when;

        // 1 - timer queue
        native_mutex_lock(&(timer_queue.queue_lock));

        for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
        {
            if(timer_queue.jobs[i].timer == NULL)
            {
                continue;
            }

            when = __atomic_load_n(&(timer_queue.jobs[i].timer->ticks), __ATOMIC_SEQ_CST);
            __atomic_store_n(&running_timer, timer_queue.jobs[i].timer, __ATOMIC_SEQ_CST);

            if(when && when < ticks)
            {
                current_job = timer_queue.jobs[i];

                __atomic_store_n(&(timer_queue.jobs[i].timer->ticks), 0, __ATOMIC_SEQ_CST);

                native_mutex_unlock(&(timer_queue.queue_lock));

                //switch_tty(1);
                //printk("timer_worker_func: func %lx\n", current_job.timer->function);

                if(current_job.timer->function)
                {
                    laylaos_bh_lock(__func__, __LINE__);
                    current_job.timer->function(current_job.timer);
                    laylaos_bh_unlock();
                }

                //printk("timer_worker_func: func %lx - done\n", current_job.timer->function);
                native_mutex_lock(&(timer_queue.queue_lock));
            }

            __atomic_store_n(&running_timer, NULL, __ATOMIC_SEQ_CST);
        }

        native_mutex_unlock(&(timer_queue.queue_lock));

        // 2 - hrtimer queue
        native_mutex_lock(&(hrtimer_queue.queue_lock));

        for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
        {
            if(hrtimer_queue.jobs[i].hrtimer == NULL)
            {
                continue;
            }

            if(hrtimer_queue.jobs[i].hrtimer->is_queued == 0)
            {
                continue;
            }

            when = __atomic_load_n(&(hrtimer_queue.jobs[i].hrtimer->ticks), __ATOMIC_SEQ_CST);
            __atomic_store_n(&hrrunning_timer, hrtimer_queue.jobs[i].hrtimer, __ATOMIC_SEQ_CST);

            if(when && when < ticks)
            {
                current_job = hrtimer_queue.jobs[i];

                __atomic_store_n(&(hrtimer_queue.jobs[i].hrtimer->ticks), 0, __ATOMIC_SEQ_CST);

                native_mutex_unlock(&(hrtimer_queue.queue_lock));

                //switch_tty(1);
                //printk("timer_worker_func: hrfunc %lx\n", current_job.hrtimer->function);

                if(current_job.hrtimer->function)
                {
                    laylaos_bh_lock(__func__, __LINE__);
                    current_job.hrtimer->function(current_job.hrtimer);
                    laylaos_bh_unlock();
                }

                //printk("timer_worker_func: hrfunc %lx - done\n", current_job.hrtimer->function);
                native_mutex_lock(&(hrtimer_queue.queue_lock));
            }

            __atomic_store_n(&hrrunning_timer, NULL, __ATOMIC_SEQ_CST);
        }

        native_mutex_unlock(&(hrtimer_queue.queue_lock));

        mod_task_timeout(&timer_task, 10);
        /*
        set_task_waitchan(this_core->cur_task, &dwq_task);
        block_task_timeout(this_core->cur_task, 50);
        */
    }
}

void timer_init_key(struct timer_list *timer, void (*func)(struct timer_list *), 
                    unsigned int flags, const char *name, struct lock_class_key *key)
{
    if(!timer)
    {
        return;
    }

    timer->function = func;
    timer->expires = 0;
    timer->flags = flags;
    timer->ticks = 0;
}

int mod_timer(struct timer_list *timer, unsigned long expires)
{
    volatile int i;
    bool ret = false;

    if(!timer)
    {
        return 0;
    }

    __atomic_store_n(&(timer->expires), expires, __ATOMIC_SEQ_CST);
    __atomic_store_n(&(timer->ticks), (/* ticks + */ expires), __ATOMIC_SEQ_CST);

    native_mutex_lock(&(timer_queue.queue_lock));

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        if(timer_queue.jobs[i].timer == timer)
        {
            native_mutex_unlock(&(timer_queue.queue_lock));
            return true;
        }
    }

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        if(timer_queue.jobs[i].timer == NULL)
        {
            __atomic_store_n(&(timer_queue.jobs[i].timer), timer, __ATOMIC_SEQ_CST);
            ret = true;
            break;
        }
    }

    native_mutex_unlock(&(timer_queue.queue_lock));

    return ret;
}

int timer_delete(struct timer_list *timer)
{
    volatile int i;
    struct timer_list *__timer;

    if(!timer)
    {
        return false;
    }

    native_mutex_lock(&(timer_queue.queue_lock));

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        __timer = __atomic_load_n(&(timer_queue.jobs[i].timer), __ATOMIC_SEQ_CST);

        if(__timer == timer)
        {
            __atomic_store_n(&(timer_queue.jobs[i].timer), NULL, __ATOMIC_SEQ_CST);

            native_mutex_unlock(&(timer_queue.queue_lock));

            return (timer->ticks) ? true : false;
        }
    }

    native_mutex_unlock(&(timer_queue.queue_lock));

    return false;
}

int __timer_delete_sync(struct timer_list *timer)
{
    volatile struct timer_list *running;

    if(!timer)
    {
        return false;
    }

    running = __atomic_load_n(&(running_timer), __ATOMIC_SEQ_CST);

    while(running == timer)
    {
        __asm__ __volatile__("pause":::"memory");
        running = __atomic_load_n(&(running_timer), __ATOMIC_SEQ_CST);
    }

    return timer_delete(timer);
}

int timer_delete_sync(struct timer_list *timer)
{
    return __timer_delete_sync(timer);
}

int timer_shutdown_sync(struct timer_list *timer)
{
    bool ret = __timer_delete_sync(timer);

    if(timer)
    {
        timer->function = NULL;
    }

    return ret;
}

void delayed_work_timer_fn(struct timer_list *t)
{
    return;
}


/* ==========================================================================
 * HIGH RESOLUTION TIMERS
 * ========================================================================== */

void hrtimer_setup(struct hrtimer *timer, enum hrtimer_restart (*function)(struct hrtimer *),
                   clockid_t clock_id, enum hrtimer_mode mode)
{
    if(!timer)
    {
        return;
    }

    timer->function = function;
    __atomic_store_n(&(timer->is_queued), 0, __ATOMIC_SEQ_CST);
}

void hrtimer_start_range_ns(struct hrtimer *timer, ktime_t tim, u64 range_ns, const enum hrtimer_mode mode)
{
    volatile int i;

    if(!timer)
    {
        return;
    }

    __atomic_store_n(&(timer->is_queued), 1, __ATOMIC_SEQ_CST);

    /* 
     * Convert nanoseconds to Jiffies. With HZ=100, 1 tick = 10,000,000 ns.
     */
    unsigned long long delay_ticks = tim / 10000000;

    if(delay_ticks == 0)
    {
        delay_ticks = 1;
    }

    if(mode != HRTIMER_MODE_ABS)
    {
        delay_ticks += ticks;
    }

    __atomic_store_n(&(timer->ticks), (delay_ticks), __ATOMIC_SEQ_CST);

    native_mutex_lock(&(hrtimer_queue.queue_lock));

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        if(hrtimer_queue.jobs[i].hrtimer == timer)
        {
            native_mutex_unlock(&(hrtimer_queue.queue_lock));
            return;
        }
    }

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        if(hrtimer_queue.jobs[i].hrtimer == NULL)
        {
            __atomic_store_n(&(hrtimer_queue.jobs[i].hrtimer), timer, __ATOMIC_SEQ_CST);
            break;
        }
    }

    native_mutex_unlock(&(hrtimer_queue.queue_lock));
}

int hrtimer_cancel(struct hrtimer *timer)
{
    volatile int i;
    struct hrtimer *__timer;

    if(!timer || timer->is_queued == 0)
    {
        return 0;
    }

    __atomic_store_n(&(timer->is_queued), 0, __ATOMIC_SEQ_CST);

    native_mutex_lock(&(hrtimer_queue.queue_lock));

    for(i = 0; i < ASYNC_QUEUE_SIZE; i++)
    {
        __timer = __atomic_load_n(&(hrtimer_queue.jobs[i].hrtimer), __ATOMIC_SEQ_CST);

        if(__timer == timer)
        {
            __atomic_store_n(&(hrtimer_queue.jobs[i].hrtimer), NULL, __ATOMIC_SEQ_CST);

            native_mutex_unlock(&(hrtimer_queue.queue_lock));

            return (timer->ticks) ? 1 : 0;
        }
    }

    native_mutex_unlock(&(hrtimer_queue.queue_lock));

    return 1;
}

void hwrng_msleep(unsigned int msecs)
{
    unsigned long target_jiffies = ticks + (msecs / 10);

    while(ticks < target_jiffies)
    {
        __asm__ __volatile__("pause":::"memory");
    }
}


/* ==========================================================================
 * TIME
 * ========================================================================== */

ktime_t ktime_get(void)
{
    /* Convert current Jiffies to Nanoseconds (1 tick = 10ms = 10,000,000 ns) */
    return (ktime_t)(ticks * 10000000);
}

ktime_t ktime_get_raw(void)
{
    return ktime_get();
}

ktime_t ktime_get_with_offset(enum tk_offsets type)
{
    return ktime_get();
}

time64_t ktime_get_seconds(void)
{
    /* Convert current Jiffies to seconds (jiffies / HZ) */
    return ticks / 100;
}

unsigned long round_jiffies(unsigned long j)
{
    return j;
}

unsigned long round_jiffies_relative(unsigned long j)
{
    return j;
}

unsigned long round_jiffies_up(unsigned long j)
{
    return j;
}


/* ==========================================================================
 * BOTTOM HALVES
 * ========================================================================== */

void laylaos_bh_lock(const char *caller, int line)
{
    int32_t cpu = get_cpuid();
    struct task_t *cur = (struct task_t *)get_cur_task();

    if(cpu < 0 || cpu >= MAX_CORES)
    {
        return;
    }

    if(cur && bh_owner[cpu] == cur && bh_nest_count[cpu] > 0)
    {
        bh_nest_count[cpu]++;
        return;
    }

    _native_mutex_lock(&bh_mutex[cpu], caller, line);

    if(cur)
    {
        mod_set_task_property(PROPERTY_PIN_TO_CPU);
    }

    bh_owner[cpu] = cur;
    bh_nest_count[cpu] = 1;
}

void laylaos_bh_unlock(void)
{
    int32_t cpu = get_cpuid();
    struct task_t *cur = (struct task_t *)get_cur_task();

    if(cpu < 0 || cpu >= MAX_CORES)
    {
        return;
    }

    if(bh_owner[cpu] != cur || bh_nest_count[cpu] <= 0)
    {
        return;
    }

    if(--bh_nest_count[cpu] == 0)
    {
        bh_owner[cpu] = NULL;

        if(cur)
        {
            mod_unset_task_property(PROPERTY_PIN_TO_CPU);
        }

        native_mutex_unlock(&bh_mutex[cpu]);
    }
}

void __local_bh_disable_ip(unsigned long ip, unsigned int cnt)
{
    (void)ip;
    (void)cnt;
    laylaos_bh_lock(__func__, __LINE__);
}

void __local_bh_enable_ip(unsigned long ip, unsigned int cnt)
{
    (void)ip;
    (void)cnt;
    laylaos_bh_unlock();
}


/* ==========================================================================
 * COMPLETION
 * ========================================================================== */

void complete(struct completion *x)
{
    if(!x)
    {
        return;
    }

    x->done++;
    
    /* 
     * ACTION FOR LAYLAOS:
     * Wake up any worker threads currently sleeping on this completion tracking block.
     * e.g., layla_condition_broadcast(&x->wait);
     */
}

void wait_for_completion(struct completion *x)
{
    if(!x)
    {
        return;
    }
    
    /*
     * ACTION FOR LAYLAOS:
     * Block the current thread execution path until complete() increments the done counter.
     */
    while (x->done == 0)
    {
        // layla_thread_sleep_on(&x->wait);
        __asm__ __volatile__("pause"); 
    }

    x->done--;
}

unsigned long wait_for_completion_timeout(struct completion *x, unsigned long timeout)
{
    /* Perform standard wait; return remaining jiffies if woken early, or 0 if expired */
    wait_for_completion(x);
    return timeout;
}


/* ==========================================================================
 * MISC
 * ========================================================================== */

void schedule(void)
{
    scheduler();
    return;
}

long schedule_timeout(long timeout)
{
    if(timeout <= 0)
    {
        scheduler();
        return 0;
    }

    unsigned long long target = ticks + (unsigned long long)timeout;

    while(ticks < target)
    {
        scheduler();
    }

    return 0;
}

bool mod_delayed_work_on(int cpu, struct workqueue_struct *wq, struct delayed_work *dwork, unsigned long delay)
{
    return queue_delayed_work_on(cpu, wq, dwork, delay);
}

void synchronize_rcu(void)
{
    return;
}

void synchronize_net(void)
{
    return;
}

void synchronize_irq(unsigned int irq)
{
    return;
}

