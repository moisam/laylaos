/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2021, 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: task.c
 *    This file is part of LaylaOS.
 *
 *    LaylaOS is free software: you can redistribute it and/or modify
 *    it under the terms of the GNU General Public License as published by
 *    the Free Software Foundation, either version 3 of the License, or
 *    (at your option) any later version.
 *
 *    LaylaOS is distributed in the hope that it will be useful,
 *    but WITHOUT ANY WARRANTY; without even the implied warranty of
 *    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *    GNU General Public License for more details.
 *
 *    You should have received a copy of the GNU General Public License
 *    along with LaylaOS.  If not, see <http://www.gnu.org/licenses/>.
 */    

/**
 *  \file task.c
 *
 *  The kernel tasking implementation.
 */

//#define __DEBUG

#define __USE_XOPEN_EXTENDED

#define KQUEUE_DEFINE_INLINES   1
#define KQUEUE_SIZE             TTY_BUF_SIZE

#include <string.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/ptrace.h>
#include <kernel/pic.h>
#include <kernel/laylaos.h>
#include <kernel/task.h>
#include <kernel/clock.h>
#include <kernel/asm.h>
#include <kernel/ksignal.h>
#include <kernel/syscall.h>
#include <kernel/ptrace.h>
#include <kernel/tty.h>
#include <kernel/ipc.h>
#include <kernel/ksigset.h>
#include <kernel/fpu.h>
#include <kernel/msr.h>
#include <kernel/reboot.h>
#include <kernel/user.h>
#include <mm/kheap.h>
#include <mm/kstack.h>
#include <mm/mmap.h>
#include <fs/procfs.h>
#include <gui/vbe.h>
#include <sys/list.h>

#include "task_funcs.c"
#include "tty_inlines.h"

static struct task_t *task_alloc_internal(int flags);
STATIC_INLINE volatile struct task_t *get_next_runnable(void);
STATIC_INLINE void cleanup_blocked_queue(void);
//STATIC_INLINE void cleanup_sleeping_queue(void);

/* next pid for creating new tasks */
pid_t next_pid = 0;

/* pointer to init task */
struct task_t *init_task = 0;

/* task run queues and master task table */
#define NR_QUEUE                100

struct task_queue_t ready_queue[NR_QUEUE];
struct task_queue_t blocked_queue;
struct task_queue_t zombie_queue;
//struct task_queue_t sleeping_queue;

volatile struct kernel_mutex_t task_table_lock;
volatile struct kernel_mutex_t scheduler_lock;
volatile struct task_t *task_table[NR_TASKS];
int total_tasks = 0;

// Global task hash bucket tracking tables
volatile struct task_t *pid_hash_table[PID_HASH_BUCKETS];
volatile struct task_t *tgid_hash_table[PID_HASH_BUCKETS];

// Global fine-grained spinlocks to protect task mapping states safely
volatile struct kernel_mutex_t pid_hash_lock;
volatile struct kernel_mutex_t tgid_hash_lock;

struct task_t placeholder_task;

int user_has_ready_tasks = 0;
int rr_has_ready_tasks = 0;
int fifo_has_ready_tasks = 0;

volatile int IRQ_disable_counter = 0;


struct task_t *get_cpu_idle_task(int cpuid)
{
    int i;

    for(i = 0; i < NR_TASKS; i++)
    {
        if(task_table[i] == NULL)
        {
            continue;
        }

        if(task_table[i]->pid == cpuid + 2)
        {
            return (struct task_t *)(task_table[i]);
        }
    }

    kpanic("Could not find idle task!\n");
    __builtin_unreachable();
}


void create_idle_task(int taskid)
{
    struct task_t *cur_task = task_alloc_internal(TASK_ALLOC_VM_STRUCT | 
                                                  TASK_ALLOC_COMMON_STRUCTS);
    int i;

    // we don't need to lock the task table here as we now we are the only
    // code accessing it during boot time
    for(i = 0; i < NR_TASKS; i++)
    {
        if(task_table[i] == NULL)
        {
            task_table[i] = cur_task;
            break;
        }
    }

    __atomic_fetch_add(&total_tasks, 1, __ATOMIC_SEQ_CST);

    //cur_task->pid = next_pid;   // all idles have pid == 0
    cur_task->pid = taskid;
    cur_task->pgid = 0; // cur_task->pid;
    cur_task->pd_virt = (virtual_addr)vmmngr_get_directory_virt();
    cur_task->pd_phys = (physical_addr)vmmngr_get_directory_phys();
    //cur_task->sched_policy = SCHED_IDLE;
    cur_task->priority = 0;
    cur_task->sched_policy = SCHED_OTHER;
    cur_task->timeslice = 1;
    cur_task->time_left = 1;
    cur_task->fs->umask = 022;
    cur_task->fs->root = system_root_node;
    cur_task->fs->cwd = system_root_node;
    cur_task->ctty = 0;
    set_task_comm(cur_task, "idle");
    __sync_or_and_fetch(&cur_task->properties, PROPERTY_IDLE);

    init_kernel_mutex(&cur_task->ofiles->mutex);
    init_kernel_mutex(&cur_task->fs->mutex);
    init_kernel_mutex(&cur_task->threads->mutex);
    init_kernel_mutex(&cur_task->mem->mutex);

    // init idle task's thread info
    cur_task->threads->thread_group_leader = cur_task;
    cur_task->threads->thread_count = 1;
    //cur_task->threads->tgid = next_pid;
    cur_task->threads->tgid = cur_task->pid;
    cur_task->thread_group_next = NULL;

    cur_task->ldt.base = 0;
    cur_task->ldt.limit = 0xFFFFFFFF;

    // init idle task's memory map
    memregion_alloc_and_attach(cur_task, NULL, 0, 0,
                               KERNEL_MEM_START, KERNEL_MEM_END,
                               PROT_NONE, MEMREGION_TYPE_KERNEL, 
                               MAP_SHARED, 0);

    // set all supplementary groups to -1 (as 0 is the root user's gid)
    for(int i = 0; i < NGROUPS_MAX; i++)
    {
        cur_task->extra_groups[i] = (gid_t)-1;
    }

    if(get_kstack(cur_task) != 0)
    {
        kpanic("Failed to get idle task kstack!\n");
    }

    cur_task->cpuid = this_core->cpuid; // we will fix this later in ap_main()

    set_task_state(cur_task, TASK_RUNNING);
    set_task_rlimits(cur_task);
}


/*
 * Initialize tasking.
 */
void tasking_init(void)
{
    int i;

    //A_memset(&sleeping_queue, 0, sizeof(sleeping_queue));
    A_memset(&ready_queue, 0, sizeof(ready_queue));
    A_memset(&blocked_queue, 0, sizeof(blocked_queue));
    A_memset(&zombie_queue, 0, sizeof(zombie_queue));
    A_memset((void *)task_table, 0, sizeof(struct task_t *) * NR_TASKS);
    A_memset(&placeholder_task, 0, sizeof(struct task_t));

    for(i = 0; i < NR_QUEUE; i++)
    {
        ready_queue[i].head.next = &ready_queue[i].head;
        ready_queue[i].head.prev = &ready_queue[i].head;
    }

    blocked_queue.head.next = &blocked_queue.head;
    blocked_queue.head.prev = &blocked_queue.head;
    zombie_queue.head.next = &zombie_queue.head;
    zombie_queue.head.prev = &zombie_queue.head;
    //sleeping_queue.head.next = &sleeping_queue.head;
    //sleeping_queue.head.prev = &sleeping_queue.head;

    init_kernel_mutex(&task_table_lock);
    init_kernel_mutex(&scheduler_lock);

    if(processor_count < 1)
    {
        processor_count = 1;
    }

    for(i = 0; i < processor_count; i++)
    {
        create_idle_task(i + 2);
    }

    this_core->idle_task = get_cpu_idle_task(0);
    this_core->cur_task = this_core->idle_task;
    this_core->prev_ticks = ticks;

    init_signals();

    // switch our early timer to the proper tasking timer
    switch_timer();
}


/**
 * @brief Lock the scheduler.
 *
 * Lock the scheduler.
 *
 * The following function is taken from:
 *    https://wiki.osdev.org/Brendan%27s_Multi-tasking_Tutorial
 *
 * @return  nothing.
 */
static inline void __lock_scheduler(void)
{
    __set_cpu_flag(SMP_FLAG_SCHEDULER_BUSY);

    while(!__sync_bool_compare_and_swap(&scheduler_holding_cpu, -1, this_core->cpuid))
    {
        if(scheduler_holding_cpu == this_core->cpuid)
        {
            system_state = SYSTEM_STATE_SHUTDOWN;
            switch_tty(1);
            printk("cpu[%d]: scheduler already locked by me\n", this_core->cpuid);
            kpanic("scheduler self locked\n");
            break;
        }
    }
}

static inline uintptr_t lock_scheduler(void)
{
    uintptr_t s = int_off();
    __lock_scheduler();
    return s;
}

/**
 * @brief Unlock the scheduler.
 *
 * Unlock the scheduler.
 *
 * The following function is taken from:
 *    https://wiki.osdev.org/Brendan%27s_Multi-tasking_Tutorial
 *
 * @return  nothing.
 */
static inline void __unlock_scheduler(void)
{
    __sync_bool_compare_and_swap(&scheduler_holding_cpu, this_core->cpuid, -1);
    __clear_cpu_flag(SMP_FLAG_SCHEDULER_BUSY);
}

static inline void unlock_scheduler(uintptr_t s)
{
    __unlock_scheduler();
    int_on(s);
}


/*
 * The scheduler.
 */
void scheduler(void)
{
    cli();
    __lock_scheduler();

    volatile struct task_t *t = this_core->cur_task;
    int state = get_task_state(t);

    if(state == TASK_RUNNING)
    {
        set_task_state(t, TASK_READY);
        
        /*
         * A running SCHED_FIFO thread that has been preempted by another 
         * thread of higher priority will stay at the head of the list for
         * its priority and will resume execution as soon as all threads of
         * higher priority are blocked again.
         *
         * If a SCHED_RR thread has been running for a time period
         * equal to or longer than the time quantum, it will be put at the
         * end of the list for its priority.  A SCHED_RR thread that has
         * been preempted by a higher priority thread and subsequently
         * resumes execution as a running thread will complete the unexpired
         * portion of its round-robin time quantum.  The length of the time
         * quantum can be retrieved using sched_rr_get_interval(2).
         */
        if(t->sched_policy == SCHED_RR)
        {
            if(t->time_left <= 0)
            {
                move_to_queue_end(t);
                reset_task_timeslice(t);
            }
        }
        else if(t->sched_policy == SCHED_OTHER)
        {
            rlim_t limit = t->task_rlimits[RLIMIT_CPU].rlim_cur;

            if(limit != RLIM_INFINITY &&
               (t->user_time + t->sys_time) >= (limit * PIT_FREQUENCY))
            {
                user_add_task_signal(t, SIGXCPU, 1);
            }

            if(t->next)
            {
                move_to_queue_end(t);
            }

            reset_task_timeslice(t);
        }
    }
    else if((state == TASK_ZOMBIE) &&
            (t->properties & PROPERTY_FINISHING))
    {
        // task is dying, let it finish
        __unlock_scheduler();
        sti();
    	return;
    }
    else if(state == TASK_WAITING || 
            state == TASK_SLEEPING /* ||
            state == TASK_STOPPED */)
    {
        remove_from_ready_queue(t);
        append_to_queue(t, /* t->sleep_until ? &sleeping_queue : */ &blocked_queue);
    }

    if(state != TASK_ZOMBIE)
    {
        update_task_times(t);
    }

    cleanup_blocked_queue();
    //cleanup_sleeping_queue();

    volatile struct task_t *next = get_next_runnable();

    set_task_state(next, TASK_RUNNING);

    if(next->properties & PROPERTY_PIN_TO_CPU)
    {
        if(next->pinned_cpuid != this_core->cpuid)
        {
            system_state = SYSTEM_STATE_SHUTDOWN;
            switch_tty(1);
            printk("task %d (%s) pinned to cpu %d but scheduled now on cpu %d\n",
                    next->pid, next->command, next->pinned_cpuid, this_core->cpuid);
        	kpanic("scheduler: task scheduled on wrong cpu!\n");
        }
    }

    __atomic_store_n(&(next->cpuid), this_core->cpuid, __ATOMIC_SEQ_CST);

    if(next != t)
    {
        //printk("t %d, next %d\n", t->pid, next->pid);
        __atomic_store_n(&(t->prev_cpuid), t->cpuid, __ATOMIC_SEQ_CST);
        //t->prev_cpuid = t->cpuid;
        system_context_switches++;

#ifdef __x86_64__
        fpu_state_save(t);
#endif

    	// return value of 1 means we came back from a context switch
    	if(save_context(t) == 1)
    	{

#ifdef __x86_64__
            fpu_state_restore(this_core->cur_task);
#endif

            //t->cpuid = -1;
            __unlock_scheduler();
            sti();
            return;
    	}

        // 0x30 - DATA Descriptor for TLS
#ifdef __x86_64__
        wrmsr(IA32_FS_BASE, next->ldt.base);
#else
        gdt_add_descriptor(GDT_TLS_DESCRIPTOR, 
                            next->ldt.base, next->ldt.limit, 0xF2);
#endif

        //t->cpuid = -1;
        __asm__ __volatile__("":::"memory");

    	// this call comes back to:
    	//   - resume_user() if this is the first run of a forked task
    	//   - after save_context() call above for everything else
    	restore_context((struct task_t *)next);
    	kpanic("scheduler: we should not be here!\n");
    }

    __unlock_scheduler();
    sti();
}


struct task_t *get_init_task(void)
{
    return init_task;
}


volatile struct task_t *get_cur_task(void)
{
    return this_core->cur_task;
}


volatile struct task_t *get_idle_task(void)
{
    return this_core->idle_task;
}


void set_init_task(struct task_t *task)
{
    static int init_set = 0;
    
    if(init_set)
    {
        kpanic("Trying to re-set init task!");
    }
    
    init_set = 1;
    init_task = task;
}


/*
 * Set task command field.
 */
void set_task_comm(struct task_t *task, char *command)
{
    if(strlen(command) < TASK_COMM_LEN)
    {
        strcpy(task->command, command);
    }
    else
    {
        memcpy(task->command, command, TASK_COMM_LEN - 1);
        task->command[TASK_COMM_LEN - 1] = '\0';
    }
}


virtual_addr task_get_xxx_end(volatile struct task_t *task, int type)
{
    virtual_addr res = 0;
    struct memregion_t *tmp;

    if(!task->mem)      // task is a zombie
    {
        return 0;
    }

    for(tmp = task->mem->first_region; tmp != NULL; tmp = tmp->next)
    {
        if(tmp->type == type)
        {
            virtual_addr start = tmp->addr;
            virtual_addr end = start + (tmp->size * PAGE_SIZE);
            
            if(end > res)
            {
                res = end;
            }
        }
    }
    
    return res;
}


virtual_addr task_get_code_end(volatile struct task_t *task)
{
    return task_get_xxx_end(task, MEMREGION_TYPE_TEXT);
}


virtual_addr task_get_data_end(volatile struct task_t *task)
{
    return task_get_xxx_end(task, MEMREGION_TYPE_DATA);
}


virtual_addr task_get_xxx_start(volatile struct task_t *task, int type)
{
    virtual_addr res = -1;
    struct memregion_t *tmp;

    if(!task->mem)      // task is a zombie
    {
        return 0;
    }

    for(tmp = task->mem->first_region; tmp != NULL; tmp = tmp->next)
    {
        if(tmp->type == type)
        {
            virtual_addr start = tmp->addr;
            virtual_addr end = start + (tmp->size * PAGE_SIZE);
            
            if(end < res)
            {
                res = end;
            }
        }
    }
    
    return res;
}


virtual_addr task_get_code_start(volatile struct task_t *task)
{
    return task_get_xxx_start(task, MEMREGION_TYPE_TEXT);
}


virtual_addr task_get_data_start(volatile struct task_t *task)
{
    return task_get_xxx_start(task, MEMREGION_TYPE_DATA);
}


static struct task_t *task_alloc_internal(int flags)
{
    struct task_t *new_task = kmalloc(sizeof(struct task_t));
    int alloc_vm_struct = (flags & TASK_ALLOC_VM_STRUCT);
    int alloc_common_structs = (flags & TASK_ALLOC_COMMON_STRUCTS);

    if(!new_task)
    {
        return NULL;
    }
        
    A_memset(new_task, 0, sizeof(struct task_t));
    
#define kmalloc_struct(st)      (struct st *)kmalloc(sizeof(struct st))

    if(alloc_vm_struct)
    {
        if(!(new_task->mem = kmalloc_struct(task_vm_t)))
        {
            kfree(new_task);
            return NULL;
        }

        A_memset(new_task->mem, 0, sizeof(struct task_vm_t));
    }

    if(alloc_common_structs)
    {
        if(!(new_task->ofiles = kmalloc_struct(task_files_t)) ||
           !(new_task->fs = kmalloc_struct(task_fs_t)) ||
           !(new_task->sig = kmalloc_struct(task_sig_t)) ||
           !(new_task->threads = kmalloc_struct(task_threads_t)) ||
           !(new_task->common = kmalloc_struct(task_common_t)))
        {
            kfree(new_task->ofiles);
            kfree(new_task->fs);
            kfree(new_task->sig);
            kfree(new_task->threads);

            if(alloc_vm_struct)
            {
                kfree(new_task->mem);
            }

            kfree(new_task->common);
            kfree(new_task);
            return NULL;
        }

        A_memset(new_task->ofiles, 0, sizeof(struct task_files_t));
        A_memset(new_task->fs, 0, sizeof(struct task_fs_t));
        A_memset(new_task->sig, 0, sizeof(struct task_sig_t));
        A_memset(new_task->threads, 0, sizeof(struct task_threads_t));
        A_memset(new_task->common, 0, sizeof(struct task_common_t));

        new_task->last_timerid = 3;
    }

    new_task->cpuid = -1;
    new_task->prev_cpuid = -1;
    new_task->cpu_affinity = (uint64_t)-1;

#ifdef __x86_64__
    uintptr_t __fpregs = (uintptr_t)&new_task->__fpregs;

    if(__fpregs & 0x0f)
    {
        new_task->fpregs = (uint64_t *)(__fpregs + 16 - (__fpregs & 0x0f));
    }
    else
    {
        new_task->fpregs = (uint64_t *)__fpregs;
    }
#endif

    return new_task;
}


/*
 * Allocate a new task struct.
 *
 * As this function is only called during fork/clone, we don't bother 
 * allocating memory for the new task's vm struct, as fork/clone will
 * free the vm struct and make a copy (fork) or use the parent's vm
 * struct (clone).
 */
struct task_t *task_alloc(int flags)
{
    if(total_tasks >= NR_TASKS)
    {
        return NULL;
    }

retry:

    __sync_fetch_and_add(&next_pid, 1);
    
    /* account for pid roundup */
    if(next_pid < 0)
    {
        __atomic_store_n(&next_pid, 1, __ATOMIC_SEQ_CST);
    }

    /* find an empty slot in the task table */
    volatile int i;

    elevated_priority_lock(&task_table_lock);

    for(i = 0; i < NR_TASKS; i++)
    {
        /* account for reused pids */
        if(task_table[i] && task_table[i]->pid == next_pid)
        {
            elevated_priority_unlock(&task_table_lock);
            goto retry;
        }
    }

    for(i = 1; i < NR_TASKS; i++)
    {
        if(task_table[i] == NULL)
        {
            break;
        }
    }
    
    if(i == NR_TASKS)
    {
        elevated_priority_unlock(&task_table_lock);
        return NULL;
    }

    // mark as used so we can unlock the table
    task_table[i] = &placeholder_task;
    elevated_priority_unlock(&task_table_lock);
        
    /* try to find a previously allocated task struct in the cache */
    struct task_t *new_task;

    if(!(new_task = task_alloc_internal(flags)))
    {
        task_table[i] = NULL;
        return NULL;
    }

    task_table[i] = new_task;
    __atomic_fetch_add(&total_tasks, 1, __ATOMIC_SEQ_CST);

    new_task->pid = next_pid;

    return new_task;
}


/*
 * Free task struct.
 */
void task_free(volatile struct task_t *task)
{
    volatile int i;

    // do not free the struct if someone is accessing it via /proc
    while(get_task_properties(task) & PROPERTY_STRUCT_BUSY)
    {
        scheduler();
    }

    elevated_priority_lock(&task_table_lock);

    for(i = 0; i < NR_TASKS; i++)
    {
        if(task_table[i] == task)
        {
            task_table[i] = NULL;
            __atomic_fetch_sub(&total_tasks, 1, __ATOMIC_SEQ_CST);
            break;
        }
    }

    elevated_priority_unlock(&task_table_lock);

    if(task->ofiles)
    {
        kfree(task->ofiles);
    }

    if(task->fs)
    {
        kfree(task->fs);
    }

    if(task->sig)
    {
        kfree(task->sig);
    }

    if(task->threads)
    {
        kfree(task->threads);
    }

    if(task->mem)
    {
        kfree(task->mem);
    }

    if(task->common)
    {
        kfree(task->common);
    }

    kfree((void *)task);
}


/*
 * Unblock tasks.
 */
void unblock_tasks(void *wait_channel)
{
    volatile struct task_t *t, *next;
    uintptr_t s = lock_scheduler();

    t = blocked_queue.head.next;

    while(t != &blocked_queue.head)
    {
        next = t->next;

        if(get_task_waitchan(t) == wait_channel)
        {
            unblock_task_no_preempt(t);
        }

        t = next;
    }

    unlock_scheduler(s);
}


/*
STATIC_INLINE int task_in_queue(volatile struct task_t *which, struct task_queue_t *queue)
{
    volatile struct task_t *task;

    for(task = queue->head.next; task != &queue->head; task = task->next)
    {
        if(task == which)
        {
            return 1;
        }
    }

    return 0;
}
*/


/*
 * Unblock task but don't preempt.
 */
void unblock_task_no_preempt(volatile struct task_t *task)
{
    if(task == NULL)
    {
        return;
    }

    int state = get_task_state(task);

    if(state == TASK_WAITING || 
       state == TASK_SLEEPING /* ||
       state == TASK_STOPPED */)
    {
        set_task_state(task, TASK_READY);
        set_task_waitchan(task, NULL);

        /*
        if(task_in_queue(task, &blocked_queue))
        {
            remove_from_queue(task);
            append_to_ready_queue(task);
        }
        */
    }
}


/*
 * Unblock task.
 */
void unblock_task(volatile struct task_t *task)
{
    unblock_task_no_preempt(task);

    /*
     * The sched (7) manpage says:
     *    A running SCHED_FIFO thread that has been preempted by another
     *    thread of higher priority will stay at the head of the list
     *    for its priority and will resume execution as soon as all
     *    threads of higher priority are blocked again.
     */
    if(task->priority > this_core->cur_task->priority)
    {
        scheduler();
    }
}


void append_to_ready_queue_locked(volatile struct task_t *task)
{
    uintptr_t s = lock_scheduler();

    append_to_ready_queue(task);

    unlock_scheduler(s);
}


void task_change_priority(volatile struct task_t *t, int new_prio, int new_policy)
{
    int old_prio = t->priority;
    int state = get_task_state(t);

    uintptr_t s = lock_scheduler();

    t->sched_policy = new_policy;
    
    /*
     * The sched(7) manpage says:
     *    If a call to sched_setscheduler(2), sched_setparam(2),
     *    sched_setattr(2), pthread_setschedparam(3), or 
     *    pthread_setschedprio(3) changes the priority of the running or
     *    runnable SCHED_FIFO thread identified by pid the effect on the
     *    thread's position in the list depends on the direction of the
     *    change to threads priority:
     *     •  If the thread's priority is raised, it is placed at the end
     *        of the list for its new priority.  As a consequence, it may
     *        preempt a currently running thread with the same priority.
     *     •  If the thread's priority is unchanged, its position in the
     *        run list is unchanged.
     *     •  If the thread's priority is lowered, it is placed at the
     *        front of the list for its new priority.
     */

    if(old_prio != new_prio &&
       (new_policy == SCHED_FIFO || new_policy == SCHED_RR) &&
       (state == TASK_READY || state == TASK_RUNNING))
    {
        KDEBUG("%s: pid %d\n", __func__, t->pid);
        remove_from_ready_queue(t);
        t->priority = new_prio;
        
        if(new_prio > old_prio)
        {
            append_to_ready_queue(t);
        }
        else //if(new_prio < old_prio)
        {
            prepend_to_ready_queue(t);
        }
    }
    else
    {
        t->priority = new_prio;
    }

    unlock_scheduler(s);
}


void ktask_elevate_priority(void)
{
    uintptr_t s = lock_scheduler();

    KDEBUG("%s: pid %d\n", __func__, this_core->cur_task->pid);

    remove_from_ready_queue(this_core->cur_task);
    this_core->cur_task->priority = MAX_FIFO_PRIO;
    this_core->cur_task->sched_policy = SCHED_FIFO;
    this_core->cur_task->user = 0;
    this_core->cur_task->nice = 0;
    append_to_ready_queue(this_core->cur_task);

    unlock_scheduler(s);
}


void schedule_and_block(volatile struct task_t *tracer, volatile struct task_t *tracee)
{
    set_task_state(tracee, TASK_WAITING);
    unblock_task_no_preempt(tracer);
    scheduler();
}


STATIC_INLINE void cleanup_blocked_queue(void)
{
    volatile struct task_t *task, *next;

    for(task = blocked_queue.head.next; task != &blocked_queue.head; )
    {
        next = task->next;

        if(task->state == TASK_READY)
        {
            remove_from_queue(task);
            append_to_ready_queue(task);
        }

        task = next;
    }
}


#if 0
STATIC_INLINE void cleanup_sleeping_queue(void)
{
    volatile struct task_t *task, *next;

    for(task = sleeping_queue.head.next; task != &sleeping_queue.head; )
    {
        next = task->next;

        if(task->state == TASK_READY)
        {
            remove_from_queue(task);
            append_to_ready_queue(task);
        }

        task = next;
    }
}
#endif


/*
STATIC_INLINE int used_by_any(volatile struct task_t *task)
{
    volatile int i;

    for(i = 0; i < processor_count; i++)
    {
        if(processor_local_data[i].cur_task == task)
        {
            return 1;
        }
    }

    return 0;
}
*/


STATIC_INLINE volatile struct task_t *next_queue_runnable(struct task_queue_t *queue)
{
    volatile struct task_t *task, *cur = this_core->cur_task;
    int32_t this_cpuid = this_core->cpuid;
    uint64_t cpu_mask = (1 << this_core->cpuid);

    // first look for a task that is pinned to this cpu
    for(task = queue->head.next; task != &queue->head; task = task->next)
    {
        if(task->properties & PROPERTY_PIN_TO_CPU)
        {
            if(task != cur && task->state == TASK_READY &&
               __atomic_load_n(&(task->pinned_cpuid), __ATOMIC_SEQ_CST) == this_cpuid)
            {
                return task;
            }
        }
    }

    // next look for a task that is not pinned to any cpu
    // pinned tasks are filtered in the loop above
    for(task = queue->head.next; task != &queue->head; task = task->next)
    {
        int32_t cpuid = __atomic_load_n(&(task->cpuid), __ATOMIC_SEQ_CST);

        if(task != cur && task->state == TASK_READY && cpuid == -1 &&
           (task->cpu_affinity & cpu_mask))
        {
            /*
            if(!used_by_any(task))
            {
                return task;
            }
            */

            if(!(task->properties & PROPERTY_PIN_TO_CPU))
            {
                return task;
            }
        }
    }

    return NULL;
}


STATIC_INLINE volatile struct task_t *get_next_runnable(void)
{
    /* search queues, in turn, for a ready-to-run task */
    struct task_queue_t *queue;
    volatile struct task_t *task;

    if(rr_has_ready_tasks)
    {
        for(queue = &ready_queue[MAX_RR_PRIO];
            queue >= &ready_queue[MIN_RR_PRIO]; queue--)
        {
            if((task = next_queue_runnable(queue)) != NULL)
            {
                return task;
            }
        }
    }

    if(fifo_has_ready_tasks)
    {
        for(queue = &ready_queue[MAX_FIFO_PRIO];
            queue >= &ready_queue[MIN_FIFO_PRIO]; queue--)
        {
            if((task = next_queue_runnable(queue)) != NULL)
            {
                return task;
            }
        }
    }

    if((task = next_queue_runnable(&ready_queue[0])) != NULL)
    {
        return task;
    }

    int state = get_task_state(this_core->cur_task);

    /* current task is the only runnable task? */
    if(state == TASK_RUNNING || state == TASK_READY)
    {
        return this_core->cur_task;
    }

    /* Running queues are empty? run idle task */
    return this_core->idle_task;
}


/*
 * Add child task to parent.
 */
void task_add_child(struct task_t *parent, struct task_t *child)
{
    if(!parent || !child)
    {
        return;
    }
    
    kernel_mutex_lock(&parent->task_mutex);
    
    child->first_sibling = NULL;
    child->parent = parent;

    if(parent->first_child == 0)
    {
        parent->first_child = child;
    }
    else
    {
        volatile struct task_t *sibling = parent->first_child;
    
        while(sibling->first_sibling)
        {
            sibling = sibling->first_sibling;
        }
        
        sibling->first_sibling = child;
    }

    parent->children++;
    kernel_mutex_unlock(&parent->task_mutex);
}


/*
 * Remove child task from parent.
 */
void task_remove_child(struct task_t *parent, volatile struct task_t *child)
{
    if(!parent || !child)
    {
        return;
    }

    kernel_mutex_lock(&parent->task_mutex);
    volatile struct task_t *sibling = child->first_sibling;

    if(parent->first_child == child)
    {
        parent->first_child = sibling;
        parent->children--;
    }
    else if(parent->first_child)
    {
        volatile struct task_t *tmp = parent->first_child;

        while(tmp && tmp->first_sibling != child)
        {
            tmp = tmp->first_sibling;
        }
        
        if(tmp)
        {
            tmp->first_sibling = sibling;
            parent->children--;
        }
    }
    else if(parent->children != 0)
    {
        printk("kernel: possible corrupt child pointer for pid %d\n", parent->pid);
    }

    kernel_mutex_unlock(&parent->task_mutex);
}


/*
 * Reap a zombie task.
 */
void reap_zombie(volatile struct task_t *task)
{
    task_remove_child(task->parent, task);
    ptrace_clear_state(task);
    
    uintptr_t s = lock_scheduler();
    remove_from_queue(task);
    unlock_scheduler(s);

    /* free task kernel-stack memory */
    free_kstack(task);

    if(task->mem && !(task->properties & PROPERTY_VFORK))
    {
        /* free task page directory */
        free_pd(task->pd_virt);
        task->pd_virt = 0;
        task->pd_phys = 0;
    }

    KDEBUG("Done with Zombie task (%d)\n", task->pid);

    task_free(task);
}


static void notify_tracer(struct task_t *t)
{
    /*
     * The ptrace manpage says:
     *    When the tracee calls _exit(2), it reports its death to its tracer.
     *    Other threads are not affected.
     *
     *    When any thread executes exit_group(2), every tracee in its thread
     *    group reports its death to its tracer.
     */
    if((t->properties & PROPERTY_TRACE_SIGNALS) && t->tracer_pid)
    {
        volatile struct task_t *tracer = get_task_by_tid(t->tracer_pid);
        
        if(tracer)
        {
            int code = WCOREDUMP(t->exit_status) ? CLD_DUMPED :
                       (WIFSIGNALED(t->exit_status) ? CLD_KILLED : CLD_EXITED);

            siginfo_nopad_t siginfo = {
                .sinp_code = code,
                .sinp_pid = t->pid,
                .sinp_uid = t->uid,
                .sinp_status = t->exit_status,
                .sinp_utime = t->user_time,
                .sinp_stime = t->sys_time,
            };

            add_task_signal((struct task_t *)tracer, SIGCHLD, &siginfo, 1);
            //unblock_task_no_preempt(tracer);
        }
    }
}


static void notify_parent(struct task_t *t)
{
    if(t->parent)
    {
        /*
         * unblock our parent if we vforked (the call to add_task_signal() will
         * actually unblock the parent)
         *
         * we do this because after a vfork, the parent is blocked until 
         * the child:
         *   1. exits by calling _exit() or after receiving a signal
         *   2. calls execve()
         *
         * for more details, see: 
         *      https://man7.org/linux/man-pages/man2/vfork.2.html
         */
        if((t->properties & PROPERTY_VFORK) && 
           (get_task_state(t->parent) == TASK_WAITING))
        {
            set_task_state(t->parent, TASK_SLEEPING);
        }

        if(t->parent != get_task_by_tid(t->tracer_pid))
        {
        	KDEBUG("terminate_task: pid %d, notifying parent\n", t->pid);

            int code = WCOREDUMP(t->exit_status) ? CLD_DUMPED :
                       (WIFSIGNALED(t->exit_status) ? CLD_KILLED : CLD_EXITED);
            add_task_child_signal(t, code, t->exit_status);
        }
    }
}


static void zombify(struct task_t *t)
{
    uintptr_t s = lock_scheduler();

    __sync_or_and_fetch(&t->properties, PROPERTY_FINISHING);
    set_task_state(t, TASK_ZOMBIE);
    t->time_left = 0;

    remove_from_ready_queue(t);
    append_to_queue(t, &zombie_queue);

    unlock_scheduler(s);
}


static void zombie_loop(struct task_t *t)
{
    __sync_and_and_fetch(&t->properties, ~PROPERTY_FINISHING);

    for(;;)
    {
        KDEBUG("zombie_loop:\n");
        scheduler();
    }
}


/*
 * Terminate task.
 */
void terminate_task(int code)
{
	struct task_t *t = (struct task_t *)this_core->cur_task;
	
    //__asm__ __volatile__("xchg %%bx, %%bx"::);
	//printk("terminate_task: pid %d, code %d, comm %s\n", t->pid, code, t->command);

    if(t == init_task)
    {
    	//printk("terminate_task: pid %d, code %d, comm %s\n", t->pid, code, t->command);
        //kpanic("kernel: init dead\n\n");
        system_state = SYSTEM_STATE_SHUTDOWN;
        handle_init_exit(code);
    }

    kernel_mutex_release_task_locks(t);

    /*
     * If exiting and PTRACE_O_TRACEEXIT is set, the ptrace manpage says:
     *    Stop the tracee at exit. A waitpid by the tracer will return a 
     *    status value such that
     *
     *       status>>8 == (SIGTRAP | (PTRACE_EVENT_EXIT<<8))
     *
     *    The tracee's exit status can be retrieved with PTRACE_GETEVENTMSG.
     *
     *    The tracee is stopped early during process exit, when registers
     *    are still available, allowing the tracer to see where the exit
     *    occurred, whereas the normal exit notification is done after the
     *    process is finished exiting. Even though context is available, the
     *    tracer cannot prevent the exit from happening at this point.
     */
    if((t->properties & PROPERTY_TRACE_SIGNALS) &&
       (t->ptrace_options & PTRACE_O_TRACEEXIT))
    {
        t->ptrace_eventmsg = code;
        ptrace_signal(SIGTRAP, PTRACE_EVENT_EXIT);
    }

    t->exit_status = code;
    
    t->ldt.base = 0;
    t->ldt.limit = 0xFFFFFFFF;
    
    /*
     * Send SIGKILL to all tracees who have the PTRACE_O_EXITKILL option set.
     * Untrace the rest of tracees.
     */
    if(t->tracees)
    {
        ptrace_kill_tracees(t);
        list_free(t->tracees);
    }
    
    /* Cancel pending select() operations */
    task_cancel_select(t);

    if(t->exe_path)
    {
        kfree(t->exe_path);
        t->exe_path = NULL;
    }

    pid_hash_remove(t);

    /* 
     * if there are other threads and some of them are alive, just die.
     * the last thread to exit will orphanise our children, close open files,
     * signal our parent, and release filesystem nodes.
     */
    if(t->threads)
    {
        kernel_mutex_lock(&(t->threads->mutex));

        struct task_t *tmp;

        if(t->threads->thread_group_leader == t)
        {
            t->threads->thread_group_leader = t->thread_group_next;
        }
        else
        {
            for(tmp = t->threads->thread_group_leader;
                tmp != NULL;
                tmp = tmp->thread_group_next)
            {
                if(tmp->thread_group_next == t)
                {
                    tmp->thread_group_next = t->thread_group_next;
                    break;
                }
            }
        }
        
        t->thread_group_next = NULL;
        t->threads->group_user_time += (t->user_time + t->children_user_time);
        t->threads->group_sys_time += (t->sys_time + t->children_sys_time);

        if(t->threads->thread_group_leader)
        {
            if(t->threads->thread_count == 1)
            {
                kpanic("Invalid thread count == 1\n");
            }

            t->threads->thread_count--;

            kernel_mutex_unlock(&(t->threads->mutex));

            // as we share some common structs with the other threads, remove
            // our references to them so they don't get overwritten when our
            // task struct is freed
            t->ofiles = NULL;
            t->fs = NULL;
            t->sig = NULL;
            t->threads = NULL;
            t->common = NULL;
            t->mem = NULL;

            zombify(t);
            notify_tracer(t);
            notify_parent(t);
            zombie_loop(t);
        }

        t->threads->thread_group_leader = t;

        kernel_mutex_unlock(&(t->threads->mutex));
    }

    /* set thread group's exit status */
    if(t->threads)
    {
        t->threads->thread_group_leader->exit_status = code;
    }
    
    /* process accounting */
    task_account(t);

    /* release tty */
    set_controlling_tty(t->ctty, get_struct_tty(t->ctty), 0);

    /* undo unfinished semaphore operations */
    do_sem_undo(t);

    /* remove msg queues, semaphores & shmems */
    ipc_killall(t);
    
    /* disarm POSIX timers */
    disarm_timers(tgid(t));
    //disarm_timers(t);

    /*
     * free task memory pages, but keep the kernel stack and the page 
     * directory for now, as we'll need them to finish terminating the stack.
     * our parent will free them when it reaps the zombie task.
     * don't free pages when calling memregion_detach_user(), as
     * free_user_pages() will do it below.
     *
     * NOTE: we don't free pages if cur_task was created by calling vfork,
     *       as the parent and child process share the same memory space
     *       but not the memory region structs.
     *
     * if this task died while handling a pagefault, its memory mutex might
     * be locked and we will loop forever. try to lock first, and if this does
     * not work, check whether the lock is held by us (and proceed), or wait
     * for the lock to be released if it is held by someone else.
     */
    if(kernel_mutex_trylock(&(t->mem->mutex)))
    {
        if(t->mem->mutex.holder != t)
        {
            kernel_mutex_lock(&(t->mem->mutex));
        }
    }

    memregion_detach_user(t, 0);

    if(!(t->properties & PROPERTY_VFORK))
    {
        free_user_pages(t->pd_virt);
    }

    kernel_mutex_unlock(&(t->mem->mutex));

    /* orphanize our poor children :( */
    struct task_t *child = (struct task_t *)t->first_child;

    while(child)
    {
        struct task_t *next = (struct task_t *)child->first_sibling;

        if(get_task_state(child) == TASK_ZOMBIE)
        {
            reap_zombie(child);
        }
        else
        {
            if(child->properties & PROPERTY_VFORK)
            {
                kpanic("kernel: parent terminated with vforked child\n");
            }

            if(t->parent && get_task_state(t->parent) != TASK_ZOMBIE)
            {
                task_add_child(t->parent, child);
            }
            else
            {
                task_add_child(init_task, child);
            }
        }
        
        child = next;
    }
    
    t->first_child = NULL;
    
    /* close open files */
    int i;
    for(i = 0; i < NR_TASK_OPEN_FILES; i++)
    {
        /* NOTE: this call takes care of releasing file locks */
        if(t->ofiles->ofile[i])
        {
            syscall_close(i);
        }
    }

    if(t->fs)
    {
        release_node(t->fs->cwd);
        t->fs->cwd = NULL;
    
        release_node(t->fs->root);
        t->fs->root = NULL;
    }
    
    zombify(t);
    notify_tracer(t);
    notify_parent(t);
    zombie_loop(t);
}

