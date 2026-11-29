#ifndef LAYLAOS_MUTEX_DEF_H
#define LAYLAOS_MUTEX_DEF_H

/*
 * This is taken as-is from kernel/mutex.h.
 * Same problem as above.
 */
struct native_mutex_t
{
    volatile uint32_t lock;
    //const char *holder;
};

extern void kpanic(const char *msg);
extern void *get_cur_task(void);
extern int printk(const char *fmt, ...);

#define NATIVE_MUTEX_DBG_SLOTS          64

struct native_mutex_dbg_entry_t
{
    uintptr_t addr;
    const char *caller;
    int line;
    uintptr_t task;
};

extern struct native_mutex_dbg_entry_t nm_dbg_table[NATIVE_MUTEX_DBG_SLOTS];


static inline void nm_dbg_record(volatile struct native_mutex_t *mutex, const char *caller, int line)
{
    uintptr_t key = (uintptr_t)mutex;
    uintptr_t cur_task = (uintptr_t)get_cur_task();
    int free_idx = -1;

    for(int i = 0; i < NATIVE_MUTEX_DBG_SLOTS; i++)
    {
        uintptr_t entry_addr = __atomic_load_n(&nm_dbg_table[i].addr, __ATOMIC_ACQUIRE);

        if(entry_addr == key)
        {
            __atomic_store_n(&nm_dbg_table[i].caller, caller, __ATOMIC_RELEASE);
            __atomic_store_n(&nm_dbg_table[i].line, line, __ATOMIC_RELEASE);
            __atomic_store_n(&nm_dbg_table[i].task, cur_task, __ATOMIC_RELEASE);
            return;
        }

        if(entry_addr == 0 && free_idx < 0)
        {
            free_idx = i;
        }
    }

    if(free_idx >= 0)
    {
        __atomic_store_n(&nm_dbg_table[free_idx].caller, caller, __ATOMIC_RELEASE);
        __atomic_store_n(&nm_dbg_table[free_idx].line, line, __ATOMIC_RELEASE);
        __atomic_store_n(&nm_dbg_table[free_idx].task, cur_task, __ATOMIC_RELEASE);
        __atomic_store_n(&nm_dbg_table[free_idx].addr, key, __ATOMIC_RELEASE);
    }
}

static inline void nm_dbg_clear(volatile struct native_mutex_t *mutex)
{
    uintptr_t key = (uintptr_t)mutex;

    for(int i = 0; i < NATIVE_MUTEX_DBG_SLOTS; i++)
    {
        if(__atomic_load_n(&nm_dbg_table[i].addr, __ATOMIC_ACQUIRE) == key)
        {
            __atomic_store_n(&nm_dbg_table[i].caller, NULL, __ATOMIC_RELEASE);
            __atomic_store_n(&nm_dbg_table[i].line, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&nm_dbg_table[i].task, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&nm_dbg_table[i].addr, 0, __ATOMIC_RELEASE);
            return;
        }
    }
}

static inline void nm_dbg_lookup(volatile struct native_mutex_t *mutex,
                                 const char **caller_out, int *line_out, uintptr_t *task_out)
{
    uintptr_t key = (uintptr_t)mutex;

    if(caller_out) *caller_out = "unknown";
    if(task_out)   *task_out = 0;

    for(int i = 0; i < NATIVE_MUTEX_DBG_SLOTS; i++)
    {
        if(__atomic_load_n(&nm_dbg_table[i].addr, __ATOMIC_ACQUIRE) == key)
        {
            if(caller_out)
            {
                const char *c = __atomic_load_n(&nm_dbg_table[i].caller, __ATOMIC_ACQUIRE);
                *caller_out = c ? c : "unknown";
            }

            if(line_out)
            {
                *line_out = __atomic_load_n(&nm_dbg_table[i].line, __ATOMIC_ACQUIRE);
            }

            if(task_out)
            {
                *task_out = __atomic_load_n(&nm_dbg_table[i].task, __ATOMIC_ACQUIRE);
            }

            return;
        }
    }
}


#define native_mutex_lock(m)    _native_mutex_lock((m), __func__, __LINE__)
#define native_mutex_trylock(m) _native_mutex_trylock((m), __func__, __LINE__)


static inline void init_native_mutex(volatile struct native_mutex_t *mutex)
{
    mutex->lock = 0;
    nm_dbg_clear(mutex);
}

static inline uint32_t _native_mutex_trylock(volatile struct native_mutex_t *mutex, const char *caller, int line)
{
    if(!__atomic_exchange_n(&mutex->lock, 1, __ATOMIC_ACQUIRE))
    {
        nm_dbg_record(mutex, caller, line);
        return 0;
    }

    return 1;
}

extern int32_t get_cpuid(void);
extern volatile void *bh_owner[];
extern int bh_nest_count[];

static inline void _native_mutex_lock(volatile struct native_mutex_t *mutex, const char *caller, int line)
{
    unsigned long long tries = 0;

    while(__atomic_exchange_n(&mutex->lock, 1, __ATOMIC_ACQUIRE) && ++tries < 0x7FFFFFFFFFFFFFFF)
    {
        __asm__ __volatile__("pause":::"memory");
    }

    if(tries >= 0x7FFFFFFFFFFFFFFF)
    {
        const char *holder_caller = NULL;
        int holder_line = 0;
        uintptr_t holder_task = 0;
        int32_t cpu = get_cpuid();

        nm_dbg_lookup(mutex, &holder_caller, &holder_line, &holder_task);

        switch_tty(1);
        printk("lock requested by %s:%d (task %lx), held by %s:%d (task %lx)\n",
               caller, line, (uintptr_t)get_cur_task(), holder_caller, holder_line, holder_task);
        printk("bh_owner[%d] = %lx, bh_nest_count[%d] = %d\n", cpu, bh_owner[cpu], cpu, bh_nest_count[cpu]);
        kpanic("infinite wait in native_mutex_lock()\n");
    }

    nm_dbg_record(mutex, caller, line);
}

static inline void native_mutex_unlock(volatile struct native_mutex_t *mutex)
{
    nm_dbg_clear(mutex);
    __atomic_store_n(&mutex->lock, 0, __ATOMIC_RELEASE);
}

#endif      /* LAYLAOS_MUTEX_DEF_H */
