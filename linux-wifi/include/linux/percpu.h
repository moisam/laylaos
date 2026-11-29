#ifndef __LINUX_PERCPU_H
#define __LINUX_PERCPU_H

#undef this_cpu_ptr
#undef per_cpu_ptr
#undef raw_cpu_ptr
#undef __this_cpu_ptr

#define this_cpu_ptr(ptr)       (ptr)
#define per_cpu_ptr(ptr, cpu)   (ptr)
#define raw_cpu_ptr(ptr)        (ptr)
#define __this_cpu_ptr(ptr)     (ptr)

#undef __this_cpu_read
#undef __this_cpu_write
#undef __this_cpu_add
#undef this_cpu_read
#undef this_cpu_write
#undef this_cpu_add

#define __this_cpu_read(pcp)        (pcp)
#define __this_cpu_write(pcp, val)  do { (pcp) = (val); } while (0)
#define __this_cpu_add(pcp, val)    do { (pcp) += (val); } while (0)
#define this_cpu_read(pcp)          (pcp)
#define this_cpu_write(pcp, val)    do { (pcp) = (val); } while (0)
#define this_cpu_add(pcp, val)      do { (pcp) += (val); } while (0)

#ifndef alloc_percpu_gfp
#define alloc_percpu_gfp(type, gfp) \
    ((type __percpu *)kzalloc(sizeof(type), (gfp)))
#endif

#ifndef alloc_percpu
#define alloc_percpu(type) \
    alloc_percpu_gfp(type, GFP_KERNEL)
#endif

#ifndef free_percpu
#define free_percpu(ptr) \
    do { kfree((void __force *)(ptr)); } while (0)
#endif

#endif /* __LINUX_PERCPU_H */
