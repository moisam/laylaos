/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2026 (c)
 * 
 *    file: module_funcs.c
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
 *  \file module_funcs.c
 *
 *  Helper functions for kernel modules.
 */

//#define __DEBUG
#include <kernel/task.h>
#include <mm/kheap.h>

void mod_task_sleep(void *wchan)
{
    set_task_waitchan(this_core->cur_task, wchan);
    set_task_state(this_core->cur_task, TASK_SLEEPING);
    scheduler();
}

void mod_task_timeout(void *wchan, unsigned long long ticks)
{
    set_task_waitchan(this_core->cur_task, wchan);
    block_task_timeout(this_core->cur_task, ticks);
}

void mod_kfree(const void *p)
{
    kfree((void *)p);
}

void *mod_kmalloc(size_t sz)
{
    return kmalloc(sz);
}

void *mod_kcalloc(size_t m, size_t n)
{
    return kcalloc(m, n);
}

void mod_set_task_property(int property)
{
    if(!this_core->cur_task)
    {
        return;
    }

    __sync_or_and_fetch(&this_core->cur_task->properties, property);
    __atomic_store_n(&(this_core->cur_task->pinned_cpuid), this_core->cpuid, __ATOMIC_SEQ_CST);
}

void mod_unset_task_property(int property)
{
    if(!this_core->cur_task)
    {
        return;
    }

    __sync_and_and_fetch(&this_core->cur_task->properties, ~property);
}

void mod_sched_setaffinity(volatile struct task_t *t, uint64_t mask)
{
    if(!t || online_processor_count <= 1)
    {
        return;
    }

    t->cpu_affinity = mask;
}

uint64_t mod_sched_getaffinity(volatile struct task_t *t)
{
    if(!t || online_processor_count <= 1)
    {
        return (uint64_t)-1;
    }

    return t->cpu_affinity;
}

