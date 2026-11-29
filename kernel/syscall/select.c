/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2021, 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: select.c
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
 *  \file select.c
 *
 *  The kernel's I/O selection waiting implementation.
 *
 *  See: https://man7.org/linux/man-pages/man2/select.2.html
 */

//#define __DEBUG

#define __USE_XOPEN_EXTENDED
#include <errno.h>
#include <string.h>
#include <fcntl.h>
#include <sys/param.h>
#include <kernel/laylaos.h>
#include <kernel/syscall.h>
#include <kernel/net.h>
#include <kernel/select.h>
#include <kernel/user.h>
#include <kernel/task.h>
#include <kernel/asm.h>
#include <kernel/ksignal.h>
#include <kernel/fcntl.h>
#include <mm/kheap.h>

#include "../kernel/task_funcs.c"

#define SELTAB_SIZE             (PAGE_SIZE * 4)
#define SELTAB_ITEMS            ((SELTAB_SIZE) / sizeof(struct wait_queue_entry_t))


static int selwait;

static struct wait_queue_entry_t *seltab = NULL;
static volatile uint64_t seltab_map[SELTAB_ITEMS / 64] = { 0, };
static volatile int lowest_available_item = 0;
static volatile int selmap_item_count = SELTAB_ITEMS / 64;
static volatile struct kernel_mutex_t seltab_map_mutex = { 0, };

static long selscan(fd_set *, fd_set *, int, int);


/*
 * Initialise the select table.
 */
void init_seltab(void)
{
    void *tmpphys;

    if(!(tmpphys = pmmngr_alloc_blocks(SELTAB_SIZE / PAGE_SIZE)))
    {
        kpanic("Failed to initialise kernel select table\n");
    }

    seltab = (struct wait_queue_entry_t *)PHYS_TO_HIMEM(tmpphys);
}


static struct wait_queue_entry_t *select_alloc(void)
{
    int i;

    kernel_mutex_lock(&seltab_map_mutex);

    for(i = lowest_available_item; i < selmap_item_count; i++)
    {
        uint64_t qword = seltab_map[i];

        if(qword != 0xFFFFFFFFFFFFFFFF)
        {
            uint64_t free_bits = ~qword;

            // __builtin_ctz calculates the index of the first '1' bit
            int j = __builtin_ctzll(free_bits);

            lowest_available_item = i;
            seltab_map[i] |= ((uint64_t)1 << j);
            __asm__ __volatile__("":::"memory");

            kernel_mutex_unlock(&seltab_map_mutex);

            return &seltab[(i << 6) + j];
        }
    }

    kernel_mutex_unlock(&seltab_map_mutex);

	return NULL;
}


static void select_free(struct wait_queue_entry_t *sel)
{
    int bit = sel - seltab;
    int i = bit / 64;
    uint64_t j = ((uint64_t)1 << (bit % 64));

    seltab_map[i] &= ~j;

    __asm__ __volatile__("":::"memory");

    if(i < lowest_available_item)
    {
        lowest_available_item = i;
    }
}


/*
 * Cancel all select() requests by the given task.
 * Called on task termination.
 */
void task_cancel_select(struct task_t *task)
{
    struct wait_queue_entry_t *sel;

    if(!task)
    {
        return;
    }

    kernel_mutex_lock(&seltab_map_mutex);

    for(sel = seltab; sel < &seltab[SELTAB_ITEMS]; sel++)
    {
        if(sel->task == task)
        {
            select_free(sel);
        }
    }

    kernel_mutex_unlock(&seltab_map_mutex);
}


#if FD_SETSIZE > NR_TASK_OPEN_FILES
#define FDS_BITS_ELEMENTS       _howmany(FD_SETSIZE, _NFDBITS)
#else
#define FDS_BITS_ELEMENTS       _howmany(NR_TASK_OPEN_FILES, _NFDBITS)
#endif


static long select_internal(u_int nd, fd_set *in, fd_set *ou, fd_set *ex,
                            struct timespec *ts)
{
    fd_set ibits[3], obits[3];
    long error = 0;
    unsigned long timo;
    unsigned long long oticks;

    for(int j = 0; j < FDS_BITS_ELEMENTS; j++)
    {
        obits[0].__fds_bits[j] = 0;
        obits[1].__fds_bits[j] = 0;
        obits[2].__fds_bits[j] = 0;
    }

    if(nd > FD_SETSIZE /* || exceeds_rlimit(cur_task, RLIMIT_NOFILE, nd) */)
    {
        return -EINVAL;
    }
    
    if(nd > NR_TASK_OPEN_FILES)
    {
        nd = NR_TASK_OPEN_FILES;
    }

    /*
     * Try to make the select() syscall a bit quicker by copying the file
     * descriptors manually, instead of calling copy_from_user(), which is
     * easier but takes a hell of a lot longer, as it needs to call
     * valid_addr() in the process.
     */

#define getbits(name, x)    \
    if(name)    \
    {   \
        for(int j = 0; j < FDS_BITS_ELEMENTS; j++)  \
          COPY_VAL_FROM_USER(&ibits[x].__fds_bits[j], &name->__fds_bits[j]); \
    }   \
    else    \
    {   \
        for(int j = 0; j < FDS_BITS_ELEMENTS; j++)  \
            ibits[x].__fds_bits[j] = 0; \
    }

    getbits(ex, 0);
    getbits(in, 1);
    getbits(ou, 2);

#undef getbits
    
    oticks = ticks;

    if(ts)
    {
        timo = timespec_to_ticks(ts);
        //__asm__ __volatile__("xchg %%bx, %%bx"::);

        /*
         * if the timeout is less than 1 ticks (because the caller specified
         * timeout in usecs that are less than the clock resolution), sleep
         * for 1 tick.
         */
        if(timo == 0 && ts->tv_nsec)
        {
            timo = 1;
        }
    }
    else
    {
        timo = 0;
    }

retry:

    set_task_waking_signal(this_core->cur_task, 0);
    __sync_and_and_fetch(&this_core->cur_task->properties, ~PROPERTY_SELECT_EVENT);

    error = selscan(ibits, obits, nd, !(ts && ts->tv_sec == 0 && ts->tv_nsec == 0));

    /*
     * Negative result is error, positive result is fd count.
     * Either way, wrap up and return.
     */
    if(error)
    {
        goto done;
    }

    /*
     * select manpage says:
     *     If both fields of the timeval structure are zero, then select()
     *     returns immediately. (This is useful for polling.) If timeout is
     *     NULL (no timeout), select() can block indefinitely.
     */
    if(ts)
    {
        if(ts->tv_sec == 0 && ts->tv_nsec == 0)
        {
            goto done;
        }
        
        if(ticks >= (oticks + timo))
        {
            return 0;
        }

        timo -= (ticks - oticks);
        oticks = ticks;
    }

    if(timo)
    {
        block_task_timeout(this_core->cur_task, timo);
    }
    else
    {
        set_task_waitchan(this_core->cur_task, &selwait);

        if(get_task_properties(this_core->cur_task) & PROPERTY_SELECT_EVENT)
        {
            __sync_and_and_fetch(&this_core->cur_task->properties, ~PROPERTY_SELECT_EVENT);
            goto retry;
        }

        set_task_state(this_core->cur_task, TASK_SLEEPING);
        scheduler();
    }

    if(get_task_waking_signal(this_core->cur_task))
    {
        return -EINTR;
    }

    goto retry;

done:

    /* select is not restarted after signals... */
    if(error == -EWOULDBLOCK)
    {
        error = 0;
    }
    else if(error >= 0)
    {

#define putbits(name, x)    \
    if(name)    \
    {   \
        for(int j = 0; j < FDS_BITS_ELEMENTS; j++)  \
            /* we know these are kosher as we checked them on entry */ \
            name->__fds_bits[j] = obits[x].__fds_bits[j]; \
    }

        putbits(ex, 0);
        putbits(in, 1);
        putbits(ou, 2);

#undef putbits

    }

    //printk("select_internal: result %d\n", error);
    //task_cancel_select((struct task_t *)this_core->cur_task);

    return error;
}


/*
 * Handler for syscall select().
 */
long syscall_select(u_int nd, fd_set *in, fd_set *ou,
                    fd_set *ex, struct timeval *tv)
{
    struct timeval atv;
    struct timespec tmp, *ts = NULL;
    
    // convert struct timeval (secs & microsecs) to struct timespec (secs &
    // nanosecs).
    if(tv)
    {
        //COPY_FROM_USER(&atv, tv, sizeof(struct timeval));
        COPY_VAL_FROM_USER(&atv.tv_sec, &tv->tv_sec);
        COPY_VAL_FROM_USER(&atv.tv_usec, &tv->tv_usec);

        tmp.tv_sec = atv.tv_sec;
        tmp.tv_nsec = atv.tv_usec * NSEC_PER_USEC;
        ts = &tmp;
    }

    return select_internal(nd, in, ou, ex, ts);
}


/*
 * Handler for syscall pselect().
 */
long syscall_pselect(struct syscall_args *__args)
{
    struct syscall_args a;
    long res;

    // syscall args
    int nd;
    fd_set *in;
    fd_set *ou;
    fd_set *ex;
    struct timespec tmp, *ts = NULL, *user_ts;
    sigset_t *sigmask;
    sigset_t newsigmask, origmask;

    // get the args
    COPY_SYSCALL6_ARGS(a, __args);
    nd = (int)(a.args[0]);
    in = (fd_set *)(a.args[1]);
    ou = (fd_set *)(a.args[2]);
    ex = (fd_set *)(a.args[3]);
    user_ts = (struct timespec *)(a.args[4]);
    sigmask = (sigset_t *)(a.args[5]);

    if(sigmask)
    {
        COPY_FROM_USER(&newsigmask, sigmask, sizeof(sigset_t));
        syscall_sigprocmask_internal((struct task_t *)this_core->cur_task, 
                                     SIG_SETMASK, &newsigmask, &origmask, 1);
    }

    if(user_ts)
    {
        COPY_VAL_FROM_USER(&tmp.tv_sec, &user_ts->tv_sec);
        COPY_VAL_FROM_USER(&tmp.tv_nsec, &user_ts->tv_nsec);
        ts = &tmp;
    }

    res = select_internal(nd, in, ou, ex, ts);

    if(sigmask)
    {
        syscall_sigprocmask_internal((struct task_t *)this_core->cur_task, 
                                     SIG_SETMASK, &origmask, NULL, 1);
    }

    return res;
}


/*
 * Scan for select events.
 */
static long selscan(fd_set *ibits, fd_set *obits, int nfd, int record)
{
    KDEBUG("selscan:\n");

    struct file_t *f;
    long n = 0;
    int i, j, fd, stop = 0;
    unsigned long *in, *ou, *ex, k, all;

    ex = ibits[0].fds_bits;
    in = ibits[1].fds_bits;
    ou = ibits[2].fds_bits;

    for(i = 0; i < FDS_BITS_ELEMENTS; i++, ex++, in++, ou++)
    {
        all = (*in | *ou | *ex);

        if(all == 0)
        {
            continue;
        }

        k = 1;

        for(j = 0; j < NFDBITS; j++, k <<= 1)
        {
            /*
             * This assumes little endian arch. We need to make k = (1 << NFDBITS)
             * and shift to the right if we port to big endian archs (as well as
             * counting i down instead of up).
             */
            if(all & k)
            {
                fd = (i * NFDBITS) + j;

                if(fd >= nfd /* || fd >= NR_TASK_OPEN_FILES */)
                {
                    stop = 1;
                    break;
                }

                f = this_core->cur_task->ofiles->ofile[fd];

                if(f == NULL)
                {
                    KDEBUG("selscan: error\n");
                    return -EBADF;
                }

                if(!f->node || !f->node->select)
                {
                    continue;
                }

                if((*ex & k) && f->node->select(f, 0, record))
                {
                    FD_SET(fd, &obits[0]);
                    n++;
                }

                if((*in & k) && f->node->select(f, FREAD, record))
                {
                    FD_SET(fd, &obits[1]);
                    n++;
                }

                if((*ou & k) && f->node->select(f, FWRITE, record))
                {
                    FD_SET(fd, &obits[2]);
                    n++;
                }
            }
        }

        if(stop)
        {
            break;
        }
    }

    return n;
}


/*
 * Record a select request.
 */
void selrecord(struct selinfo *sip)
{
	struct task_t *ct = (struct task_t *)this_core->cur_task;
	struct wait_queue_head_t *wq;
	struct wait_queue_entry_t *cur, *entry;

    if(!sip)
    {
        return;
    }

    wq = &sip->wait_queue;

    kernel_mutex_lock(&wq->lock);

    // verify if this task is already registered on this channel
    cur = wq->head;

    while(cur != NULL)
    {
        if(cur->task == ct)
        {
            kernel_mutex_unlock(&wq->lock);
            return;     // already registered
        }

        cur = cur->next;
    }

    // allocate the channel entry node
    if(!(entry = select_alloc()))
    {
        kernel_mutex_unlock(&wq->lock);
        return;
    }

    entry->task = ct;

    // append entry to the channel wait-queue
    entry->next = wq->head;
    entry->prev = NULL;

    if(wq->head)
    {
        wq->head->prev = entry;
    }

    wq->head = entry;

    kernel_mutex_unlock(&wq->lock);
}


/*
 * Do a wakeup when a selectable event occurs.
 */
void selwakeup(struct selinfo *sip)
{
	struct task_t *ct = (struct task_t *)this_core->cur_task;
	struct wait_queue_head_t *wq;
	struct wait_queue_entry_t *cur, *next_entry;

    if(!sip)
    {
        return;
    }

    wq = &sip->wait_queue;

    kernel_mutex_lock(&wq->lock);

    cur = wq->head;
    next_entry = NULL;

    while(cur != NULL)
    {
        struct task_t *t = cur->task;

        next_entry = cur->next;

        if(t && t != ct)
        {
            if(t->state == TASK_SLEEPING)
            {
                __sync_or_and_fetch(&t->properties, PROPERTY_SELECT_EVENT);
                unblock_task_no_preempt(t);
            }
        }

        if(cur->prev)
        {
            cur->prev->next = cur->next;
        }
        else
        {
            wq->head = cur->next;
        }
        
        if(cur->next)
        {
            cur->next->prev = cur->prev;
        }

        select_free(cur);

        cur = next_entry;
    }

    kernel_mutex_unlock(&wq->lock);
}

