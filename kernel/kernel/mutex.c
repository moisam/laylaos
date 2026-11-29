/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2021, 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: mutex.c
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
 *  \file mutex.c
 *
 *  Kernel mutex implementation.
 */


//#define __DEBUG

#include <kernel/mutex.h>
#include <kernel/task.h>
#include <kernel/tty.h>
#include <kernel/asm.h>
#include <gui/vbe.h>

#include "task_funcs.c"


/*
 * Initialise a kernel mutex.
 */
void init_kernel_mutex(volatile struct kernel_mutex_t *mutex)
{
    mutex->lock = 0;
    mutex->recursive_count = 0;
    mutex->holder = NULL;
    mutex->sig1[0] = 'I';
    mutex->sig1[1] = 'N';
}


static int record_held_lock(struct task_t *task, struct kernel_mutex_t *mutex)
{
    if(!task || !mutex)
    {
        return 0;
    }

    for(int i = 0; i < TASK_MAX_HELD_LOCKS; i++)
    {
        if(task->lock_held[i] == mutex)
        {
            return 1; // already tracked
        }
    }

    for(int i = 0; i < TASK_MAX_HELD_LOCKS; i++)
    {
        if(task->lock_held[i] == NULL)
        {
            __atomic_store_n(&task->lock_held[i], mutex, __ATOMIC_RELEASE);
            return 1;
        }
    }

    return 0;
}


static int forget_held_lock(struct task_t *task, struct kernel_mutex_t *mutex)
{
    if(!task || !mutex)
    {
        return 0;
    }

    for(int i = 0; i < TASK_MAX_HELD_LOCKS; i++)
    {
        if(__atomic_load_n(&task->lock_held[i], __ATOMIC_ACQUIRE) == mutex)
        {
            __atomic_store_n(&task->lock_held[i], NULL, __ATOMIC_RELEASE);
            return 1;
        }
    }

    return 0;
}


static void on_lock_acquired(volatile struct kernel_mutex_t *mutex, const char *func, int line)
{
    struct kernel_mutex_t *m = (struct kernel_mutex_t *)mutex;
    struct task_t *cur = (struct task_t *)this_core->cur_task;

    __atomic_store_n(&m->holder, cur, __ATOMIC_RELEASE);
    __atomic_store_n(&m->from_func, func, __ATOMIC_RELEASE);
    __atomic_store_n(&m->from_line, line, __ATOMIC_RELEASE);

    m->sig1[0] = 'L';
    m->sig1[1] = 'K';

    if(cur && !record_held_lock(cur, m))
    {
        switch_tty(1);
        printk("mutex: pid %d exceeded TASK_MAX_HELD_LOCKS (%d)\n", cur->pid, TASK_MAX_HELD_LOCKS);
        kpanic("mutex: task is holding too many locks!\n");
    }
}


/*
 * Try to lock a kernel mutex.
 */
uint32_t __kernel_mutex_trylock(volatile struct kernel_mutex_t *mutex, const char *func, int line)
{
    (void)func;
    (void)line;

    if (__atomic_load_n(&mutex->lock, __ATOMIC_RELAXED) == 0 &&
        __atomic_exchange_n(&mutex->lock, 1, __ATOMIC_ACQUIRE) == 0)
    {
        on_lock_acquired(mutex, func, line);
        return 0;
    }

    return 1;
}


/*
 * Lock a kernel mutex.
 */
void __kernel_mutex_lock(volatile struct kernel_mutex_t *mutex, const char *func, int line)
{
    unsigned long long tries = 0;
    struct task_t *cur = (struct task_t *)this_core->cur_task;
    struct task_t *holder = cur ? __atomic_load_n(&mutex->holder, __ATOMIC_ACQUIRE) : NULL;

    if(cur && holder == cur)
    {
        switch_tty(1);
        printk("\nmutex: mutex " _XPTR_ ", holder " _XPTR_ " (pid %d - %s), this pid %d\n",
               mutex, holder, holder->pid, holder->command, cur->pid);
        printk("mutex: func %s, line %d\n", func, line);
        kpanic("mutex: self lock\n");
    }

    while(1)
    {
        while(__atomic_load_n(&mutex->lock, __ATOMIC_RELAXED) != 0)
        {
            if(++tries >= 0x7FFFFFFFFFFFFFFF)
            {
                holder = __atomic_load_n(&mutex->holder, __ATOMIC_ACQUIRE);
                switch_tty(1);
                printk("\nmutex: mutex " _XPTR_ ", holder " _XPTR_ " (pid %d - %s), this pid %d - %s\n",
                       mutex, holder, holder ? holder->pid : 0,
                       holder ? holder->command : "null",
                       cur ? cur->pid : 0, cur ? cur->command : "null");
                printk("mutex: func %s:%d (holder func %s:%d)\n",
                       func, line,
                       mutex->from_func, mutex->from_line);
                kpanic("mutex: waiting forever\n");
            }

            __asm__ __volatile__("pause" ::: "memory");
        }

        if(__atomic_exchange_n(&mutex->lock, 1, __ATOMIC_ACQUIRE) == 0)
        {
            break;
        }
    }

    on_lock_acquired(mutex, func, line);
}


void __kernel_mutex_lock_infinite_wait(volatile struct kernel_mutex_t *mutex, const char *func, int line)
{
    unsigned int spin_count = 0;
    unsigned int wait_ticks = 1;
    struct task_t *cur = (struct task_t *)this_core->cur_task;

    while(1)
    {
        while(__atomic_load_n(&mutex->lock, __ATOMIC_RELAXED) != 0)
        {
            spin_count++;

            if(spin_count > 50 && cur)
            {
                set_task_waitchan(cur, (void *)mutex);
                block_task_timeout(cur, wait_ticks);
                spin_count = 0;
                wait_ticks = (wait_ticks >= 10) ? 1 : (wait_ticks + 1);
            }
            else
            {
                __asm__ __volatile__("pause" ::: "memory");
            }
        }

        if(__atomic_exchange_n(&mutex->lock, 1, __ATOMIC_ACQUIRE) == 0)
        {
            break;
        }
    }

    on_lock_acquired(mutex, func, line);
}


/*
 * Unlock a kernel mutex.
 */
void kernel_mutex_unlock(volatile struct kernel_mutex_t *mutex)
{
    struct kernel_mutex_t *m = (struct kernel_mutex_t *)mutex;
    struct task_t *cur = (struct task_t *)this_core->cur_task;

    if(cur && !forget_held_lock(cur, m))
    {
        kpanic("mutex: task is releasing a lock it does not hold!\n");
    }

    m->recursive_count = 0;
    m->sig1[0] = 'U';
    m->sig1[1] = 'N';

    __atomic_store_n(&m->holder, NULL, __ATOMIC_RELAXED);
    __atomic_store_n(&m->from_func, NULL, __ATOMIC_RELAXED);
    __atomic_store_n(&m->from_line, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&m->lock, 0, __ATOMIC_RELEASE);
}


void kernel_mutex_release_task_locks(struct task_t *task)
{
    if(!task)
    {
        return;
    }

    for(int i = 0; i < TASK_MAX_HELD_LOCKS; i++)
    {
        struct kernel_mutex_t *m = __atomic_exchange_n(&task->lock_held[i], NULL, __ATOMIC_ACQ_REL);

        if(!m)
        {
            continue;
        }

        if(__atomic_load_n(&m->holder, __ATOMIC_ACQUIRE) == task)
        {
            m->recursive_count = 0;
            m->sig1[0] = 'U';
            m->sig1[1] = 'N';

            __atomic_store_n(&m->holder, NULL, __ATOMIC_RELAXED);
            __atomic_store_n(&m->from_func, NULL, __ATOMIC_RELAXED);
            __atomic_store_n(&m->from_line, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&m->lock, 0, __ATOMIC_RELEASE);
        }
    }
}

