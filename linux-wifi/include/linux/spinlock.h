#ifndef _LINUX_SPINLOCK_H
#define _LINUX_SPINLOCK_H

#include <laylaos_mutex_struct.h>
#include <linux/lockdep_types.h>

typedef struct
{
    struct native_mutex_t raw_lock; 
} spinlock_t;

typedef spinlock_t raw_spinlock_t;

#define spin_lock_init(lock)                    \
    do { init_native_mutex(&((lock)->raw_lock)); } while(0)

#define raw_spin_lock_init(lock)          spin_lock_init(lock)
#define raw_spin_lock(lock)               _raw_spin_lock(lock, __func__, __LINE__)
#define raw_spin_trylock(lock)            _raw_spin_trylock(lock)
#define raw_spin_unlock(lock)             _raw_spin_unlock(lock)
#define raw_spin_lock_nested(lock, subclass) _raw_spin_lock(lock, __func__, __LINE__)

#define raw_spin_lock_irqsave(lock, flags) \
    do { flags = _raw_spin_lock_irqsave(lock, __func__, __LINE__); } while(0)
#define raw_spin_unlock_irqrestore(lock, flags) \
    _raw_spin_unlock_irqrestore(lock, flags)

#define spin_lock(lock)                  _raw_spin_lock(lock, __func__, __LINE__)
#define spin_trylock(lock)               _raw_spin_trylock(lock)
#define spin_unlock(lock)                _raw_spin_unlock(lock)
#define spin_lock_bh(lock)               _raw_spin_lock_bh(lock, __func__, __LINE__)
#define spin_unlock_bh(lock)             _raw_spin_unlock_bh(lock)
#define spin_lock_irq(lock)              _raw_spin_lock_irq(lock, __func__, __LINE__)
#define spin_unlock_irq(lock)            _raw_spin_unlock_irq(lock)
#define spin_lock_nested(lock, subclass) _raw_spin_lock(lock, __func__, __LINE__)

#define spin_lock_irqsave(lock, flags) \
    do { flags = _raw_spin_lock_irqsave(lock, __func__, __LINE__); } while(0)

#define spin_unlock_irqrestore(lock, flags) \
    _raw_spin_unlock_irqrestore(lock, flags)

void _raw_spin_lock(spinlock_t *lock, const char *caller, int line);
bool _raw_spin_trylock(spinlock_t *lock);
void _raw_spin_unlock(spinlock_t *lock);
void _raw_spin_lock_bh(spinlock_t *lock, const char *caller, int line);
void _raw_spin_unlock_bh(spinlock_t *lock);
void _raw_spin_lock_irq(spinlock_t *lock, const char *caller, int line);
void _raw_spin_unlock_irq(spinlock_t *lock);
unsigned long _raw_spin_lock_irqsave(spinlock_t *lock, const char *caller, int line);
void _raw_spin_unlock_irqrestore(spinlock_t *lock, unsigned long flags);

#define DEFINE_SPINLOCK(lockname) \
    spinlock_t lockname = { .raw_lock = { 0 } }

#undef __ARCH_SPIN_LOCK_UNLOCKED
#undef __RAW_SPIN_LOCK_INITIALIZER
#undef __RAW_SPIN_LOCK_UNLOCKED
#undef ___RAW_SPIN_LOCK_UNLOCKED

#define __ARCH_SPIN_LOCK_UNLOCKED           0
#define __RAW_SPIN_LOCK_INITIALIZER(name) { .raw_lock = { 0 } }
#define __RAW_SPIN_LOCK_UNLOCKED(name)   (raw_spinlock_t) __RAW_SPIN_LOCK_INITIALIZER(name)

typedef spinlock_t rwlock_t;

#define rwlock_init(lock)                spin_lock_init(lock)
#define read_lock(lock)                  spin_lock(lock)
#define read_unlock(lock)                spin_unlock(lock)
#define write_lock(lock)                 spin_lock(lock)
#define write_unlock(lock)               spin_unlock(lock)
#define write_lock_bh(lock)              spin_lock_bh(lock)
#define write_unlock_bh(lock)            spin_unlock_bh(lock)

typedef int class_raw_spinlock_irqsave_t;

static inline void class_raw_spinlock_irqsave_destructor(class_raw_spinlock_irqsave_t *var) { (void)var; }
static inline class_raw_spinlock_irqsave_t class_raw_spinlock_irqsave_constructor(spinlock_t *lock) { (void)lock; return 0; }

typedef int class_spinlock_t;

static inline void class_spinlock_destructor(class_spinlock_t *var) { (void)var; }
static inline class_spinlock_t class_spinlock_constructor(spinlock_t *lock) { (void)lock; return 0; }

#define spin_is_locked(lock)            (false)

#define lockdep_assert_irqs_disabled()  do { } while(0)
#define lockdep_assert_held_once(lock)  do { } while(0)
#define lockdep_assert_held(lock)       do { } while(0)

#endif
