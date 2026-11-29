#ifndef _LINUX_MUTEX_H
#define _LINUX_MUTEX_H

#include <laylaos_mutex_struct.h>

struct mutex
{
    struct native_mutex_t native_mutex;
};

void _mutex_lock(struct mutex *lock, const char *caller, int line);
void mutex_unlock(struct mutex *lock);
int mutex_lock_interruptible(struct mutex *lock);
int mutex_trylock(struct mutex *lock);

#define mutex_init(lock)        init_native_mutex(&((lock)->native_mutex))
#define mutex_destroy(lock)     do { (void)(lock); } while(0)
#define mutex_lock(lock)        _mutex_lock(lock, __func__, __LINE__)

#define DEFINE_MUTEX(mutexname) \
    struct mutex mutexname = { .native_mutex = { 0 } } 


typedef int class_mutex_t;

static inline void class_mutex_destructor(class_mutex_t *var) { (void)var; }
static inline class_mutex_t class_mutex_constructor(struct mutex *lock) { (void)lock; return 0; }

#endif
