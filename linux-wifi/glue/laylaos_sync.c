#include <linux/types.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <laylaos_mutex_struct.h>

extern void laylaos_bh_lock(const char *caller, int line);
extern void laylaos_bh_unlock(void);
extern int32_t get_cpuid(void);

#define MAX_CORES           32

static unsigned long per_cpu_irq_flags[MAX_CORES] = { 0 };
struct native_mutex_dbg_entry_t nm_dbg_table[NATIVE_MUTEX_DBG_SLOTS] = { { 0 } };


static inline unsigned long int_off(void)
{
    unsigned long flags;
    __asm__ __volatile__("pushfq\npopq %0\ncli":"=a"(flags));
    return flags;
}

static inline void int_on(unsigned long flags)
{
    __asm__ __volatile__("pushq %0\npopfq"::"a"(flags));
}


/* ==========================================================================
 * MUTEXES
 * ========================================================================== */

void mutex_init_with_key(struct mutex *lock, const char *name, 
                         struct lock_class_key *key)
{
    if(lock)
    {
        init_native_mutex(&lock->native_mutex);
    }
}

void _mutex_lock(struct mutex *lock, const char *caller, int line)
{
    if(!lock)
    {
        return;
    }

    _native_mutex_lock(&lock->native_mutex, caller, line);
}

void mutex_unlock(struct mutex *lock)
{
    if(!lock)
    {
        return;
    }

    native_mutex_unlock(&lock->native_mutex);
}

int mutex_lock_interruptible(struct mutex *lock)
{
    mutex_lock(lock);

    return 0;
}

int mutex_trylock(struct mutex *lock)
{
    if(!lock)
    {
        return 0;
    }

    return native_mutex_trylock(&lock->native_mutex) == 0 ? 1 : 0;
}


/* ==========================================================================
 * SPINLOCKS
 * ========================================================================== */

void _raw_spin_lock(spinlock_t *lock, const char *caller, int line)
{
    if(lock)
    {
        _native_mutex_lock(&lock->raw_lock, caller, line);
    }
}

bool _raw_spin_trylock(spinlock_t *lock)
{
    if(!lock)
    {
        return false;
    }

    return native_mutex_trylock(&lock->raw_lock) == 0 ? true : false;
}

void _raw_spin_unlock(spinlock_t *lock)
{
    if(lock)
    {
        native_mutex_unlock(&lock->raw_lock);
    }
}

void _raw_spin_lock_bh(spinlock_t *lock, const char *caller, int line)
{
    if (!lock)
    {
        return;
    }

    laylaos_bh_lock(caller, line);
    _raw_spin_lock(lock, caller, line);
}

void _raw_spin_unlock_bh(spinlock_t *lock)
{
    if (!lock)
    {
        return;
    }

    _raw_spin_unlock(lock);
    laylaos_bh_unlock();
}

void _raw_spin_lock_irq(spinlock_t *lock, const char *caller, int line)
{
    int32_t cpu = get_cpuid();
    unsigned long flags = int_off();

    if (cpu >= 0 && cpu < MAX_CORES)
    {
        per_cpu_irq_flags[cpu] = flags;
    }

    _raw_spin_lock(lock, caller, line);
}

void _raw_spin_unlock_irq(spinlock_t *lock)
{
    int32_t cpu = get_cpuid();
    unsigned long flags = 0;

    if (cpu >= 0 && cpu < MAX_CORES)
    {
        flags = per_cpu_irq_flags[cpu];
    }

    _raw_spin_unlock(lock);

    if (flags != 0)
    {
        int_on(flags);
    }
}

unsigned long _raw_spin_lock_irqsave(spinlock_t *lock, const char *caller, int line)
{
    unsigned long flags = int_off();
    _raw_spin_lock(lock, caller, line);
    return flags;
}

void _raw_spin_unlock_irqrestore(spinlock_t *lock, unsigned long flags)
{
    _raw_spin_unlock(lock);
    int_on(flags);
}

bool in_lock_functions(unsigned long addr)
{
    return false;
}

