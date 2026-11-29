#include <stdarg.h>
#include <linux/skbuff.h>
#include <linux/netdevice.h>
#include <linux/types.h>
#include <linux/bitmap.h>
#include <linux/idr.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/cpumask.h>
#include <linux/mm.h>
#include <linux/dma-mapping.h>
#include <linux/rbtree.h>
#include <linux/uts_namespace.h>
#include <linux/device/faux.h>
#include <linux/netlink.h>
#include <net/netlink.h>
#include "laylaos_glue.h"

#undef MODULE_INFO
#undef MODULE_DESCRIPTION
#undef MODULE_AUTHOR

/*
 * Module information. We cannot include kernel/module as it pulls musl's
 * header files, and many defs and declarations clash with Linux's.
 */
#define MODULE_INFO(tag, val)           \
    __attribute__((section(".modinfo"))) char *module_ ## tag = val;
    
#define MODULE_NAME(str)            MODULE_INFO(name, str)
#define MODULE_DESCRIPTION(str)     MODULE_INFO(description, str)
#define MODULE_AUTHOR(str)          MODULE_INFO(author, str)
#define MODULE_NEEDED(str)          MODULE_INFO(dependencies, str)

MODULE_NAME("ATH9K")
MODULE_DESCRIPTION("Linux ath9k module")
MODULE_AUTHOR("Mohammed Isam <mohammed_isam1984@yahoo.com>")

#define KERNEL_TASK_ELEVATED_PRIORITY       0x01    /**< create kernel task
                                                           with elevated 
                                                           priority */

// helper macros
#define skb_tail_pointer(skb)   ((skb)->head + (skb)->tail)
#define skb_end_pointer(skb)    ((skb)->head + (skb)->end)
#define netdev_priv(dev)        ((void *)&((dev)->priv))

#ifndef ARPHRD_ETHER
#define ARPHRD_ETHER            1
#endif

#undef printk
extern int printk(const char *fmt, ...);
extern uintptr_t get_phys_addr(uintptr_t virt);


static volatile int last_wlan_dev = 0;

extern struct sk_buff_head eapol_rx_queue;
extern struct native_mutex_t rx_queue_lock; 

extern int ath9k_use_msi;
extern int ath_pci_init(void);

unsigned long phys_base = 0;
unsigned long page_offset_base = 0;

unsigned long __per_cpu_offset[NR_CPUS] = { 0 };
struct cpumask __cpu_possible_mask = { .bits = { 1UL } };
unsigned int __num_possible_cpus = 1; 

struct task_struct *laylaos_current_task_ptr = NULL;

const struct kernel_param_ops param_ops_bool  = { 0 };
const struct kernel_param_ops param_ops_charp = { 0 };
const struct kernel_param_ops param_ops_int   = { 0 };
const struct kernel_param_ops param_ops_uint  = { 0 };

extern unsigned long volatile *ticks_for_modules_ptr;
unsigned long volatile __cacheline_aligned_in_smp jiffies = 0;

struct uts_namespace init_uts_ns;
struct net init_net;
struct kmem_cache *kmalloc_caches[NR_KMALLOC_TYPES][KMALLOC_SHIFT_HIGH + 1] = { { NULL } };

const struct kobj_ns_type_operations net_ns_type_operations = { 0 };
struct list_head net_namespace_list;
struct rw_semaphore net_rwsem;

struct page *mem_map = (struct page *)0xDEADBEEF;

int laylaos_driver_tx_entry(struct netif_t *ifp, struct packet_t *pkt);


/* ==========================================================================
 * Module init & cleanup
 * ========================================================================== */

int init_module(void)
{
    printk("Loading wlan module..\n");

    ath9k_use_msi = 1;

    jiffies = *ticks_for_modules_ptr;
    ticks_for_modules_ptr = &jiffies;

    skb_queue_head_init(&eapol_rx_queue);
    init_native_mutex(&rx_queue_lock);
    wlan_init_queues();

    rc80211_minstrel_init();
	ieee80211_iface_init();
	regulatory_init();
	cfg80211_init();

    /*
     * kernel modules are loaded early during boot, so we cannot spawn
     * worker threads yet until the tasking subsystem is fullly functional.
     */

    return 0;
}

void cleanup_module(void)
{
    printk("Unloading wlan module..\n");
}

void wlan_start_tasks(void)
{
    // this will register Linux pci driver for ath9k
    ath_pci_init();

    (void)start_kernel_task("wlan-wq", wq_worker_func, NULL, &wq_task, KERNEL_TASK_ELEVATED_PRIORITY);
    (void)start_kernel_task("wlan-dwq", dwq_worker_func, NULL, &dwq_task, KERNEL_TASK_ELEVATED_PRIORITY);
    (void)start_kernel_task("wlan-tk", tasklet_worker_func, NULL, &tasklet_task, KERNEL_TASK_ELEVATED_PRIORITY);
    (void)start_kernel_task("wlan-tm", timer_worker_func, NULL, &timer_task, KERNEL_TASK_ELEVATED_PRIORITY);
}


/* ==========================================================================
 * Time management
 * ========================================================================== */

static inline void tick_delay(int howmany)
{
    volatile unsigned long long last_ticks = ticks;

    while(howmany)
    {
        if(ticks != last_ticks)
        {
            howmany--;
            last_ticks = ticks;
        }

        __asm__ __volatile__("nop" ::: "memory");
    }
}

void __udelay(unsigned long usecs)
{
    tick_delay(usecs / 10000);      // running at 100 Hz
}

void __const_udelay(unsigned long xloops)
{
    // Linux scales loops based on internal calibration loops (BogoMips)
    __udelay(xloops >> 10);
}

unsigned long __msecs_to_jiffies(const unsigned int m)
{
    // Hz=100, 1 tick = 10ms. (milliseconds / 10) gives ticks
    return m / 10;
}

unsigned long __usecs_to_jiffies(const unsigned int u)
{
    return u / 10000;
}


/* ==========================================================================
 * Bit searching & bitmaps
 * ========================================================================== */

unsigned long _find_first_bit(const unsigned long *addr, unsigned long size)
{
    for(unsigned long i = 0; i < (size + 63) / 64; i++)
    {
        if(addr[i] != 0)
        {
            return (i * 64) + __builtin_ctzll(addr[i]);
        }
    }

    return size;
}

unsigned long _find_next_bit(const unsigned long *addr, unsigned long size, unsigned long offset)
{
    if(offset >= size)
    {
        return size;
    }

    unsigned long idx = offset / 64;
    unsigned long bit = offset % 64;

    unsigned long mask = addr[idx] & (~0UL << bit);

    if(mask != 0)
    {
        return (idx * 64) + __builtin_ctzll(mask);
    }

    for(unsigned long i = idx + 1; i < (size + 63) / 64; i++)
    {
        if(addr[i] != 0)
        {
            return (i * 64) + __builtin_ctzll(addr[i]);
        }
    }

    return size;
}

unsigned long _find_first_zero_bit(const unsigned long *addr, unsigned long size)
{
    for(unsigned long i = 0; i < (size + 63) / 64; i++)
    {
        if(addr[i] != ~0UL)
        {
            return (i * 64) + __builtin_ctzll(~addr[i]);
        }
    }

    return size;
}

unsigned long *bitmap_zalloc(unsigned int nbits, gfp_t gfp)
{
    size_t size = ((nbits + 64 - 1) / 64) * sizeof(unsigned long);
    unsigned long *bmp = mod_kmalloc(size < 4096 ? 4096 : size);

    if(bmp)
    {
        A_memset(bmp, 0, size);
    }

    return bmp;
}

void bitmap_free(const unsigned long *bitmap)
{
    if(bitmap)
    {
        mod_kfree((void *)bitmap);
    }
}

bool __bitmap_subset(const unsigned long *bitmap1, const unsigned long *bitmap2, unsigned int nbits)
{
    unsigned int k, lim = nbits / 64;

    for(k = 0; k < lim; k++)
    {
        if((bitmap1[k] & ~bitmap2[k]) != 0)
        {
            return false;
        }
    }

    if(nbits % 64)
    {
        unsigned long mask = (1UL << (nbits % 64)) - 1;

        if((bitmap1[k] & ~bitmap2[k] & mask) != 0)
        {
            return false;
        }
    }

    return true;
}


/* ==========================================================================
 * Randomization
 * ========================================================================== */

void get_random_bytes(void *buf, size_t nbytes)
{
    if(!buf || nbytes == 0)
    {
        return;
    }

    //A_memset(buf, 0, nbytes);
    randdev_read(0, (unsigned char *)buf, nbytes);
}

u32 get_random_u32(void)
{
    u32 val = 0;
    get_random_bytes(&val, sizeof(val));
    return val;
}

u16 get_random_u16(void)
{
    u16 val = 0;
    get_random_bytes(&val, sizeof(val));
    return val;
}


/* ==========================================================================
 * Scatter-gather
 * ========================================================================== */

void sg_init_one(struct scatterlist *sg, const void *buf, unsigned int buflen)
{
    A_memset(sg, 0, sizeof(*sg));
    sg->page_link = (unsigned long)buf;
    sg->length = buflen;
    sg->offset = 0;
}

void sg_init_table(struct scatterlist *sgl, unsigned int nents)
{
    A_memset(sgl, 0, sizeof(*sgl) * nents);
}

void sock_release(struct socket *sock)
{
    return;
}


/* ==========================================================================
 * Memory management
 * ========================================================================== */

void *__kmalloc_noprof(size_t size, gfp_t flags)
{
    void *res = mod_kmalloc(size < 4096 ? 4096 : size);

    if(res)
    {
        A_memset(res, 0, size);
    }

    return res;
}

void *__kmalloc(size_t size, gfp_t flags)
{
    return __kmalloc_noprof(size, flags);
}

void *__kmalloc_large_noprof(size_t size, gfp_t flags)
{
    return __kmalloc_noprof(size, flags);
}

void *__kmalloc_cache_noprof(struct kmem_cache *s, gfp_t flags, size_t size)
{
    return __kmalloc_noprof(size, flags);
}

struct kmem_cache *__kmem_cache_create_args(const char *name, unsigned int object_size,
                                            struct kmem_cache_args *args, slab_flags_t flags)
{
    // Return a dummy token
    return (struct kmem_cache *)0xABC;
}

void kmem_cache_destroy(struct kmem_cache *s)
{
    return;
}

void *kmem_cache_alloc_noprof(struct kmem_cache *s, gfp_t flags)
{
    // fall back to a safe sizing block structure (e.g. 4096 bytes)
    return __kmalloc_noprof(4096, flags);
}

void kmem_cache_free(struct kmem_cache *s, void *objp)
{
    if(objp)
    {
        mod_kfree(objp);
    }
}

void *kmemdup_noprof(const void *src, size_t len, gfp_t gfp)
{
    if(!src)
    {
        return NULL;
    }

    void *res = mod_kmalloc(len < 4096 ? 4096 : len);

    if(res)
    {
        A_memcpy(res, src, len);
    }

    return res;
}

void *kmemdup_array(const void *src, size_t element_size, size_t count, gfp_t gfp)
{
    return kmemdup_noprof(src, element_size * count, gfp);
}

void *kmalloc_array(size_t n, size_t size, gfp_t flags)
{
    return mod_kcalloc(n, size);
}

void *kvmalloc_node(size_t size, gfp_t flags, int node)
{
    return __kmalloc_noprof(size, flags);
}

void *wlan_kcalloc(size_t m, size_t n, gfp_t flags)
{
    return mod_kcalloc(m, n);
}

void *wlan_kmalloc(size_t size, gfp_t flags)
{
    return __kmalloc_noprof(size, flags);
}

void *wlan_kzalloc(size_t size, gfp_t flags)
{
    return __kmalloc_noprof(size, flags);
}

void *__kvmalloc_node_noprof(size_t size, unsigned long align, gfp_t flags, int node)
{
    return __kmalloc_noprof(size, flags);
}

void kvfree(const void *addr)
{
    if(addr)
    {
        mod_kfree((void *)addr);
    }
}

void kvfree_atomic(const void *addr)
{
    if(addr)
    {
        mod_kfree((void *)addr);
    }
}

void kfree_sensitive(const void *objp)
{
    // Clear sensitive security crypt data vectors before releasing memory to heap
    // XXX: we do not know the object size!
    if(objp)
    {
        mod_kfree((void *)objp);
    }
}

void kvfree_call_rcu(struct kvfree_rcu_head *head, void *ptr)
{
    if(ptr)
    {
        mod_kfree(ptr);
    }
}

void *pcpu_alloc_noprof(size_t size, size_t align, bool reserved, gfp_t gfp)
{
    return __kmalloc_noprof(size, gfp);
}

bool is_vmalloc_addr(const void *x)
{
    return false;
}

unsigned long _copy_from_user(void *to, const void __user *from, unsigned long n)
{
    if(!to || !from || n == 0)
    {
        return n;
    }

    A_memcpy(to, (const void *)from, n);

    return 0;
}

unsigned long _copy_to_user(void __user *to, const void *from, unsigned long n)
{
    if(!to || !from || n == 0)
    {
        return n;
    }

    A_memcpy((void *)to, from, n);

    return 0;
}


/* ==========================================================================
 * DMA
 * ========================================================================== */

int dma_set_mask(struct device *dev, u64 mask)
{
    return 0;
}

int dma_set_coherent_mask(struct device *dev, u64 mask)
{
    return 0;
}

void *dmam_alloc_attrs(struct device *dev, size_t size, dma_addr_t *dma_handle,
                       gfp_t gfp, unsigned long attrs)
{
    size_t num_pages = (size + 4095) / 4096;
    size_t allocation_bytes = num_pages * 4096;

    void *phys_addr = pmmngr_alloc_blocks(num_pages);
    void *virt_addr;

    if(!phys_addr)
    {
        return NULL;
    }

    virt_addr = (void *)mmio_map((uintptr_t)phys_addr, (uintptr_t)phys_addr + allocation_bytes);
    //virt_addr = (void *)((uintptr_t)phys_addr | HIMEM_START);
    A_memset(virt_addr, 0, allocation_bytes);
    //printk("dmam_alloc_attrs: phys %lx, virt %lx\n", phys_addr, virt_addr);

    if(dma_handle)
    {
        *dma_handle = (dma_addr_t)((uintptr_t)phys_addr);
    }

    return virt_addr;
}

dma_addr_t dma_map_page_attrs(struct device *dev, struct page *page,
                              size_t offset, size_t size,
                              enum dma_data_direction dir, unsigned long attrs)
{
    uintptr_t phys = (uintptr_t)page & 0x00000FFFFFFFFFFFULL;
    //printk("dma_map_page_attrs: phys %lx, virt %lx, off %ld\n", phys, page, offset);

    return (dma_addr_t)(phys + offset);
}

void dma_unmap_page_attrs(struct device *dev, dma_addr_t dma_handle,
                          size_t size, enum dma_data_direction dir,
                          unsigned long attrs)
{
    return;
}

static inline void laylaos_flush_cache_range(uintptr_t virt_start, size_t size)
{
    if(!virt_start || size == 0)
    {
        return;
    }

    // x86_64 standard cache line size is 64 bytes
    uintptr_t start = virt_start & ~63ULL;
    uintptr_t end   = (virt_start + size + 63ULL) & ~63ULL;

    // ensure all prior memory stores complete before flushing
    __asm__ volatile("mfence" ::: "memory");

    for(uintptr_t addr = start; addr < end; addr += 64)
    {
        __asm__ volatile("clflush (%0)" :: "r"(addr) : "memory");
    }

    // ensure all cache line flushes complete
    __asm__ volatile("mfence" ::: "memory");
}

void __dma_sync_single_for_cpu(struct device *dev, dma_addr_t addr, size_t size,
                               enum dma_data_direction dir)
{
    /* 
     * Card just finished writing data to physical RAM via DMA.
     */
    uintptr_t virt = (uintptr_t)addr | HIMEM_START;
    laylaos_flush_cache_range(virt, size);
}

void __dma_sync_single_for_device(struct device *dev, dma_addr_t addr, size_t size,
                                  enum dma_data_direction dir)
{
    /* 
     * CPU just wrote data (e.g., TX frame or blank RX descriptor) into memory.
     */
    uintptr_t virt = (uintptr_t)addr | HIMEM_START;
    laylaos_flush_cache_range(virt, size);
}


/* ==========================================================================
 * Packet management
 * ========================================================================== */

void put_device(struct device *dev)
{
    return;
}

void *devm_kmalloc(struct device *dev, size_t size, gfp_t gfp)
{
    return __kmalloc_noprof(size, gfp);
}

void *devm_kmemdup(struct device *dev, const void *src, size_t len, gfp_t gfp)
{
    if(!src)
    {
        return NULL;
    }

    void *dest = mod_kmalloc(len < 4096 ? 4096 : len);

    if(dest)
    {
        A_memcpy(dest, src, len);
    }

    return dest;
}

struct sk_buff *__alloc_skb(unsigned int size, gfp_t gfp_mask, int flags, int node)
{
    struct sk_buff *skb = mod_kmalloc(sizeof(struct sk_buff) < 4096 ? 4096 : sizeof(struct sk_buff));

    if(!skb)
    {
        return NULL;
    }

    A_memset(skb, 0, sizeof(struct sk_buff));

    if(size > 4096)
    {
        switch_tty(1);
        printk("__alloc_skb: pkt too big!\n");
        screen_refresh(NULL);
        for(;;);
        mod_kfree(skb);
        return NULL;
    }

    void *phys_addr = pmmngr_alloc_block();
    unsigned char *raw_buf;

    if(!phys_addr)
    {
        mod_kfree(skb);
        return NULL;
    }

    raw_buf = (void *)mmio_map((uintptr_t)phys_addr, (uintptr_t)phys_addr + 4096);
    A_memset(raw_buf, 0, 4096);

    skb->head = raw_buf;
    skb->data = raw_buf;
	skb_reset_tail_pointer(skb);
	skb_set_end_offset(skb, size);
	skb->mac_header = (typeof(skb->mac_header))~0U;
	skb->transport_header = (typeof(skb->transport_header))~0U;

    return skb;
}

struct sk_buff *__netdev_alloc_skb(struct net_device *dev, unsigned int length, gfp_t gfp)
{
    return __alloc_skb(length, gfp, 0, 0);
}

int ___pskb_trim(struct sk_buff *skb, unsigned int len)
{
    skb->len  = len;
    skb->tail = (skb->data - skb->head) + len; // recompute tail offset

    return 0;
}

void kfree_skb_list_reason(struct sk_buff *segs, enum skb_drop_reason reason)
{
    return;

    struct sk_buff *next;

    while(segs)
    {
        next = segs->next;

        //printk("kfree_skb_list_reason: segs %lx, next %lx, head %lx\n", segs, next, segs->head);

        if(segs->head)
        {
            pmmngr_free_block((void *)get_phys_addr((uintptr_t)segs->head));
            segs->head = NULL;
        }

        mod_kfree(segs);
        segs = next;
    }
}

void dev_kfree_skb_any_reason(struct sk_buff *skb, enum skb_drop_reason reason)
{
    if(skb)
    {
        skb->next = NULL;
        kfree_skb_list_reason(skb, reason);
    }
}

void *skb_put(struct sk_buff *skb, unsigned int len)
{
    unsigned char *tmp = skb_tail_pointer(skb);

    skb->tail += len;
    skb->len  += len;

    return tmp;
}

void *skb_push(struct sk_buff *skb, unsigned int len)
{
    skb->data -= len;
    skb->len  += len;

    return skb->data;
}

void *skb_pull(struct sk_buff *skb, unsigned int len)
{
    skb->data += len;
    skb->len  -= len;

    return skb->data;
}

int pskb_expand_head(struct sk_buff *skb, int nhead, int ntail, gfp_t gfp_mask)
{
    // return success; internal buffer margins already include header padding
    return 0;
}

void *__pskb_pull_tail(struct sk_buff *skb, int delta)
{
    return skb->data;
}

struct sk_buff *skb_clone(struct sk_buff *skb, gfp_t gfp_mask)
{
    if(!skb)
    {
        return NULL;
    }

    struct sk_buff *nskb = mod_kmalloc(sizeof(struct sk_buff) < 4096 ? 4096 : sizeof(struct sk_buff));

    if(!nskb)
    {
        return NULL;
    }

    A_memcpy(nskb, skb, sizeof(struct sk_buff));

    return nskb;
}

struct sk_buff *skb_copy(const struct sk_buff *skb, gfp_t gfp_mask)
{
    if(!skb)
    {
        return NULL;
    }

    struct sk_buff *nskb = __alloc_skb(skb->end, gfp_mask, 0, 0);

    if(!nskb)
    {
        return NULL;
    }

    unsigned int headroom = skb->data - skb->head;
    nskb->data = nskb->head + headroom;
    nskb->tail = skb->tail;
    nskb->len  = skb->len;
    nskb->end  = skb->end;

    A_memcpy(nskb->head, skb->head, skb->end);

    return nskb;
}

struct sk_buff *skb_copy_expand(const struct sk_buff *skb, int newheadroom, 
                                 int newtailroom, gfp_t gfp_mask)
{
    if(skb->end + newheadroom + newtailroom > 4096)
    {
        switch_tty(1);
        printk("skb_copy_expand: pkt too big!\n");
        screen_refresh(NULL);
        for(;;);
    }

    return skb_copy(skb, gfp_mask);
}

struct sk_buff *skb_clone_sk(struct sk_buff *skb)
{
    if(!skb)
    {
        return NULL;
    }

    return skb_clone(skb, 0);
}

int skb_ensure_writable(struct sk_buff *skb, unsigned int write_len)
{
    return 0;
}

void skb_trim(struct sk_buff *skb, unsigned int len)
{
    ___pskb_trim(skb, len);
}

void skb_queue_tail(struct sk_buff_head *list, struct sk_buff *newsk)
{
    if(!list || !newsk)
    {
        return;
    }

    if(!list->next || !list->prev)
    {
        skb_queue_head_init(list);
    }

    struct sk_buff *prev = list->prev;
    newsk->next = (struct sk_buff *)list;
    newsk->prev = prev;
    prev->next  = newsk;
    list->prev  = newsk;
    list->qlen++;
}

void skb_queue_head(struct sk_buff_head *list, struct sk_buff *newsk)
{
    if(!list || !newsk)
    {
        return;
    }

    if(!list->next || !list->prev)
    {
        skb_queue_head_init(list);
    }

    struct sk_buff *next = list->next;
    newsk->next = next;
    newsk->prev = (struct sk_buff *)list;
    next->prev  = newsk;
    list->next  = newsk;
    list->qlen++;
}

struct sk_buff *skb_dequeue(struct sk_buff_head *list)
{
    if(!list || !list->next || list->next == (struct sk_buff *)list || list->qlen == 0)
    {
        return NULL;
    }

    struct sk_buff *skb  = list->next;
    struct sk_buff *next = skb->next;

    if(next)
    {
        next->prev = (struct sk_buff *)list;
    }

    list->next = next;

    if(list->qlen > 0)
    {
        list->qlen--;
    }

    skb->next = NULL;
    skb->prev = NULL;
    return skb;
}

void skb_queue_purge_reason(struct sk_buff_head *list, enum skb_drop_reason reason)
{
    if(!list)
    {
        return;
    }

    struct sk_buff *skb;

    while((skb = skb_dequeue(list)) != NULL)
    {
        dev_kfree_skb_any_reason(skb, reason);
    }
}

int skb_checksum_help(struct sk_buff *skb)
{
    return 0;
}

int skb_csum_hwoffload_help(struct sk_buff *skb, const netdev_features_t features)
{
    return 0;
}

struct sk_buff *__skb_gso_segment(struct sk_buff *skb, netdev_features_t features, bool tx_path)
{
    return NULL;
}

void __skb_get_hash_net(const struct net *net, struct sk_buff *skb)
{
    if(skb)
    {
        skb->l4_hash = 0;
        skb->hash = 0;
    }
}

void skb_complete_wifi_ack(struct sk_buff *skb, bool acked)
{
    dev_kfree_skb_any_reason(skb, SKB_DROP_REASON_NOT_SPECIFIED);
}

void sk_skb_reason_drop(const struct sock *sk, struct sk_buff *skb, enum skb_drop_reason reason)
{
    dev_kfree_skb_any_reason(skb, reason);
}

int skb_copy_bits(const struct sk_buff *skb, int offset, void *to, int len)
{
    if(!skb || !to)
    {
        return -EINVAL;
    }

    A_memcpy(to, skb->data + offset, len);
    return 0;
}


/* ==========================================================================
 * Network interface management
 * ========================================================================== */

struct net_device *alloc_netdev_mqs(int sizeof_priv, const char *name,
                                    unsigned char name_assign_type,
                                    void (*setup)(struct net_device *),
                                    unsigned int txqs, unsigned int rxqs)
{
    int alloc_size = sizeof(struct net_device) + sizeof_priv;
    struct net_device *dev = mod_kmalloc(alloc_size < 4096 ? 4096 : alloc_size);
    unsigned char *dev_addr;

    if(!dev)
    {
        return NULL;
    }

    A_memset(dev, 0, alloc_size);

    if(sizeof_priv)
    {
        A_memset(netdev_priv(dev), 0, sizeof_priv);
    }

    if(!(dev->tstats = mod_kmalloc(sizeof(struct pcpu_sw_netstats))))
    {
        mod_kfree(dev);
        return NULL;
    }

    A_memset(dev->tstats, 0, sizeof(struct pcpu_sw_netstats));

    if(!(dev_addr = mod_kmalloc(512)))       // only need 6
    {
        mod_kfree(dev->tstats);
        mod_kfree(dev);
        return NULL;
    }

    A_memset(dev_addr, 0, 32);
    dev->dev_addr = dev_addr;

    if(setup)
    {
        setup(dev);
    }

    struct netif_t *ifp = mod_kmalloc(sizeof(struct netif_t) < 4096 ? 4096 : sizeof(struct netif_t));

    if(!ifp)
    {
        mod_kfree(dev_addr);
        mod_kfree(dev->tstats);
        mod_kfree(dev);
        return NULL;
    }

    A_memset(ifp, 0, sizeof(struct netif_t));

    dev->laylaos_netif_ptr = ifp;

    ifp->priv = dev;
    //ifp->flags |= (IFF_UP | IFF_RUNNING);
	ifp->transmit = laylaos_driver_tx_entry;
	ifp->mtu = 1500;

    return dev;
}

void free_netdev(struct net_device *dev)
{
    if(dev)
    {
        if(dev->laylaos_netif_ptr)
        {
            mod_kfree(dev->laylaos_netif_ptr);
        }

        mod_kfree(dev);
    }
}

int dev_alloc_name(struct net_device *dev, const char *name)
{
    ksprintf(dev->name, sizeof(dev->name), "wlan%d", last_wlan_dev++);
    return 0;
}

void dev_addr_mod(struct net_device *dev, unsigned int offset, const void *addr, size_t len)
{
    // triggered if user space alters the MAC address mapping via config tooling.
    if(dev && addr && (offset + len) <= 6)
    {
        struct netif_t *ifp = (struct netif_t *)dev->laylaos_netif_ptr;
        unsigned char *mac = (unsigned char *)dev->dev_addr;

        A_memcpy(mac + offset, addr, len);

        if(ifp)
        {
            A_memcpy(ifp->hwaddr, dev->dev_addr, 6);
            A_memcpy(ifp->name, dev->name, sizeof(ifp->name) - 1);
        }
    }
}

int __dev_queue_xmit(struct sk_buff *skb, struct net_device *sb_dev)
{
    if(skb && skb->dev && skb->dev->netdev_ops && skb->dev->netdev_ops->ndo_start_xmit)
    {
        return skb->dev->netdev_ops->ndo_start_xmit(skb, skb->dev);
    }

    return NET_XMIT_DROP;
}

void dev_close(struct net_device *dev)
{
    if(dev && dev->netdev_ops && dev->netdev_ops->ndo_stop)
    {
        dev->netdev_ops->ndo_stop(dev);
    }
}

void netif_carrier_on(struct net_device *dev)
{
    if(dev)
    {
        set_bit(__LINK_STATE_NOCARRIER, &dev->state);
    }
}

void netif_carrier_off(struct net_device *dev)
{
    if(dev)
    {
        clear_bit(__LINK_STATE_NOCARRIER, &dev->state);
    }
}

unsigned int netif_get_flags(const struct net_device *dev)
{
    if(dev && dev->laylaos_netif_ptr)
    {
        struct netif_t *ifp = (struct netif_t *)dev->laylaos_netif_ptr;
        return ifp->flags; 
    }

    return 0;
}

void netif_receive_skb_list(struct list_head *head)
{
    if(!head || list_empty(head))
    {
        return;
    }

    struct sk_buff *skb;
    struct list_head *pos, *q;

    list_for_each_safe(pos, q, head)
    {
        skb = list_entry(pos, struct sk_buff, list);

        list_del_init(pos);
        (void)netif_rx(skb);
    }
}

int netlink_broadcast_filtered(struct sock *ssk, struct sk_buff *skb, u32 portid, u32 group, gfp_t allocation, int (*filter)(struct sock *, struct sk_buff *, void *), void *filter_data)
{
    if(skb)
    {
        dev_kfree_skb_any(skb);
    }

    return 0;
}

int netlink_unicast(struct sock *ssk, struct sk_buff *skb, u32 portid, int nonblock)
{
    if(skb)
    {
        dev_kfree_skb_any(skb);
    }

    return 0;
}

int netlink_register_notifier(struct notifier_block *nb)
{
    return 0;
}

int netlink_unregister_notifier(struct notifier_block *nb)
{
    return 0;
}

int net_ratelimit(void)
{
    return 1;
}

int device_add(struct device *dev)
{
    return 0;
}

void device_del(struct device *dev)
{
    return;
}

void device_initialize(struct device *dev)
{
    return;
}

int device_rename(struct device *dev, const char *new_name)
{
    return 0;
}

int dev_set_name(struct device *dev, const char *fmt, ...)
{
    return 0;
}

int dev_change_net_namespace(struct net_device *dev, struct net *net, const char *pat)
{
    return 0;
}

void dev_load(struct net *net, const char *name)
{
    return;
}

struct net_device *__dev_get_by_index(struct net *net, int ifindex)
{
    struct netif_t *ifp = netif_by_index(ifindex);

    if(!ifp)
    {
        return NULL;
    }

    return (struct net_device *)ifp->priv;
}

struct net_device *dev_get_by_index(struct net *net, int ifindex)
{
    return __dev_get_by_index(net, ifindex);
}

struct net_device *__dev_get_by_name(struct net *net, const char *name)
{
    struct netif_t *ifp = netif_by_name((char *)name);

    if(!ifp)
    {
        return NULL;
    }
    
    return (struct net_device *)ifp->priv;
}

int register_netdevice_notifier(struct notifier_block *nb)
{
    return 0;
}

int register_pernet_device(struct pernet_operations *ops)
{
    return 0;
}

int register_pernet_subsys(struct pernet_operations *ops)
{
    return 0;
}

int unregister_netdevice_notifier(struct notifier_block *nb)
{
    return 0;
}

void unregister_netdevice_queue(struct net_device *dev, struct list_head *head)
{
    return;
}

void unregister_pernet_device(struct pernet_operations *ops)
{
    return;
}

void unregister_pernet_subsys(struct pernet_operations *ops)
{
    return;
}

int __vlan_get_protocol_offset(const struct sk_buff *skb, __be16 proto, int *hdr_len)
{
    /*
     * Used by mac80211 to extract VLAN tag information from incoming packets.
     * Returning a negative fallback value tells the stack that no VLAN encapsulation
     * layers were discovered, forcing it to fall back to 802.3 Ethernet.
     */
    return -EINVAL;
}


/* ==========================================================================
 * ROUTING NETLINK LOCK (RTNL)
 * ========================================================================== */

void rtnl_lock(void)
{
    //netif_arr_lock();
}

void rtnl_unlock(void)
{
    //netif_arr_unlock();
}

bool rtnl_is_locked(void)
{
    //return netif_arr_is_locked();
    return 1;
}

void rtnl_notify(struct sk_buff *skb, struct net *net, u32 pid, u32 group,
                 struct nlmsghdr *nlh, gfp_t flags)
{
    /* 
     * Linux uses this to broadcast link status routing modifications to userspace.
     */
    if(skb)
    {
        dev_kfree_skb_any_reason(skb, SKB_DROP_REASON_NOT_SPECIFIED);
    }
}


/* ==========================================================================
 * ETHERNET MANAGEMENT
 * ========================================================================== */

void ether_setup(struct net_device *dev)
{
    dev->type         = ARPHRD_ETHER;
    dev->mtu          = 1500;
    dev->addr_len     = ETH_ALEN;
    dev->tx_queue_len = 1000;
}

int eth_mac_addr(struct net_device *dev, void *p)
{
    struct netif_t *ifp = (struct netif_t *)dev->laylaos_netif_ptr;
    struct sockaddr *addr = p;

    if(!dev || !p)
    {
        return -EINVAL;
    }

    A_memcpy((void *)dev->dev_addr, addr->sa_data, 6);
    A_memcpy(&ifp->hwaddr, addr->sa_data, 6);

    return 0;
}

u32 ethtool_op_get_link(struct net_device *dev)
{
    // returns 1 if the network carrier is actively linked (up), or 0 if down
    return 1;
}

__be16 eth_type_trans(struct sk_buff *skb, struct net_device *dev)
{
    /* 
     * In Linux, this looks at the destination MAC address to decide if the packet
     * is PACKET_HOST, PACKET_BROADCAST, or PACKET_MULTICAST, strips the 14-byte 
     * Ethernet header, and returns the inner Protocol Type (like ETH_P_IP / 0x0800).
     * 
     * For us we simply get the Protocol Type from the packet:
     */
    unsigned char *eth_hdr = skb->data;
    skb->dev = dev;

    // record where the 14-byte Ethernet header starts
    skb_reset_mac_header(skb);

    // strip the 14-byte Ethernet header
    skb_pull(skb, 14); 

    // return the big-endian EthType field located at offset 12 of the header
    return *(const __be16 *)(eth_hdr + 12);
}


/* ==========================================================================
 * Packet reception
 * ========================================================================== */

int netif_rx(struct sk_buff *skb)
{
    if(!skb)
    {
        return NET_RX_DROP;
    }

    if(!skb->data)
    {
        //printk("*** netif_rx: skb - no data, dropping\n");
        dev_kfree_skb_any_reason(skb, SKB_DROP_REASON_NOT_SPECIFIED);
        return NET_RX_DROP;
    }

    struct net_device *dev = skb->dev;

    if(!dev)
    {
        //printk("*** netif_rx: skb - no dev, dropping\n");
        dev_kfree_skb_any_reason(skb, SKB_DROP_REASON_NOT_SPECIFIED);
        return NET_RX_DROP;
    }

    struct netif_t *ifp = (struct netif_t *)dev->laylaos_netif_ptr;

    // eth_type_trans() in mac80211 already pulled the Ethernet header 
    unsigned short proto = ntohs(skb->protocol);

    //printk("*** netif_rx: 1 skb - proto %x\n", proto);

    // if skb->protocol wasn't set, check skb->data
    if(proto == 0 && skb->data >= skb->head + 14)
    {
        unsigned char *mac = skb->data - 14;
        proto = (mac[12] << 8) | mac[13];
    }

    if(proto < 0x600)
    {
        dev_kfree_skb_any_reason(skb, SKB_DROP_REASON_NOT_SPECIFIED);
        ifp->stats.rx_over_errors++;
        ifp->stats.rx_dropped++;
        return NET_RX_DROP;
    }

    // restore the 14-byte Ethernet header so wlan-ctrl reads a complete eapol_key_frame,
    // and ethernet_receive() gets a proper packet
    if(skb_mac_header_was_set(skb) && skb->data > skb_mac_header(skb))
    {
        //printk("*** netif_rx: skb - pulling hdr up\n");
        skb_push(skb, skb->data - skb_mac_header(skb));
    }

    //printk("*** netif_rx: 2 skb - proto %x\n", proto);

    if(proto == 0x888E)
    {
        //printk("*** netif_rx: CAUGHT EAPOL (0x888E) frame! len=%u\n", skb->len);

        native_mutex_lock(&rx_queue_lock);
        skb_queue_tail(&eapol_rx_queue, skb);
        native_mutex_unlock(&rx_queue_lock);

        return NET_RX_SUCCESS;
    }

    struct packet_t *pkt = mod_kmalloc(sizeof(struct packet_t) + skb->len);

    if(pkt && ifp)
    {
        //printk("*** netif_rx: skb - normal data, queueing\n");

        A_memset(pkt, 0, sizeof(struct packet_t) + skb->len);
        pkt->data = ((uint8_t *)pkt + sizeof(struct packet_t));
        pkt->head = pkt->data;
        pkt->end = pkt->data + skb->len;
        pkt->refs = 1;
        pkt->count = skb->len;
        A_memcpy(pkt->data, skb->data, skb->len);

        // we don't need this anymore
        dev_kfree_skb_any_reason(skb, SKB_DROP_REASON_NOT_SPECIFIED);

        // update RX counts and the tail pointer
        ifp->stats.rx_packets++;
        ifp->stats.rx_bytes += skb->len;

        ethernet_receive(ifp, pkt);

        return NET_RX_SUCCESS;
    }

    ifp->stats.rx_over_errors++;
    ifp->stats.rx_dropped++;

    dev_kfree_skb_any_reason(skb, SKB_DROP_REASON_NOT_SPECIFIED);

    return NET_RX_DROP;
}

int netif_receive_skb(struct sk_buff *skb)
{
    return netif_rx(skb);
}

int laylaos_driver_tx_entry(struct netif_t *ifp, struct packet_t *pkt)
{
    int res = -EINVAL;

    if(!ifp || !pkt)
    {
        return -EINVAL;
    }

    if(!pkt->data || pkt->count < 14)
    {
        goto out;
    }

    struct net_device *dev = (struct net_device *)ifp->priv;

    if(!dev || !dev->netdev_ops || !dev->netdev_ops->ndo_start_xmit)
    {
        goto out;
    }

    struct sk_buff *skb = __alloc_skb(pkt->count + 128, 0, 0, 0);

    if(!skb)
    {
        res = -ENOMEM;
        goto out;
    }

    skb_reserve(skb, 64);       // headroom for 802.11 header conversion
    A_memcpy(skb_put(skb, pkt->count), pkt->data, pkt->count);
    skb->dev = dev;
    // copy EtherType (e.g. 0x0800 IPv4) in network byte order
    skb->protocol = *(const __be16 *)(skb->data + 12);
    skb_reset_mac_header(skb);
    skb_set_network_header(skb, 14);

    __asm__ __volatile__("clflush (%0)" : : "r"(skb->data) : "memory");
    __asm__ __volatile__("mfence" : : : "memory");

    printk("laylaos_driver_tx_entry: 1 - proto %x\n", skb->protocol);

    local_bh_disable();
    dev->netdev_ops->ndo_start_xmit(skb, dev);
    local_bh_enable();

    res = 0;

out:

    if(pkt->free_packet)
    {
        pkt->free_packet(pkt);
    }
    else
    {
        mod_kfree(pkt);
    }

    return res;
}


/* ==========================================================================
 * ID RADIXES
 * ========================================================================== */

#define LAYLAOS_IDR_MAX         64

static void *laylaos_idr_table[LAYLAOS_IDR_MAX] = { NULL };

int idr_alloc(struct idr *idp, void *ptr, int start, int end, gfp_t gfp)
{
    int max_limit = (end <= 0 || end > LAYLAOS_IDR_MAX) ? LAYLAOS_IDR_MAX : end;

    for(int i = start; i < max_limit; i++)
    {
        if(laylaos_idr_table[i] == NULL)
        {
            laylaos_idr_table[i] = ptr;
            return i; // Return the assigned ID slot index
        }
    }

    return -ENOMEM;
}

void *idr_find(const struct idr *idp, unsigned long id)
{
    if(id < 0 || id >= LAYLAOS_IDR_MAX)
    {
        return NULL;
    }

    return laylaos_idr_table[id];
}

void *idr_remove(struct idr *idp, unsigned long id)
{
    if(id < 0 || id >= LAYLAOS_IDR_MAX)
    {
        return NULL;
    }

    void *ptr = laylaos_idr_table[id];
    laylaos_idr_table[id] = NULL;

    return ptr;
}

void idr_destroy(struct idr *idp)
{
    A_memset(laylaos_idr_table, 0, sizeof(laylaos_idr_table));
}

int idr_for_each(const struct idr *idp, int (*fn)(int id, void *p, void *data), void *data)
{
    for(int i = 0; i < LAYLAOS_IDR_MAX; i++)
    {
        if(laylaos_idr_table[i] != NULL)
        {
            int ret = fn(i, laylaos_idr_table[i], data);

            if(ret != 0)
            {
                return ret;
            }
        }
    }

    return 0;
}

void *idr_get_next(struct idr *idp, int *nextid)
{
    for(int i = *nextid; i < LAYLAOS_IDR_MAX; i++)
    {
        if(laylaos_idr_table[i] != NULL)
        {
            *nextid = i;
            return laylaos_idr_table[i];
        }
    }

    return NULL;
}


/* ==========================================================================
 * MISC
 * ========================================================================== */

ssize_t sized_strscpy(char *dest, const char *src, size_t count)
{
    if(count == 0)
    {
        return -E2BIG;
    }

    size_t i;

    for(i = 0; i < count - 1; i++)
    {
        if(*src == '\0')
        {
            break;
        }

        dest[i] = *src++;
    }

    dest[i] = '\0';
    
    if(*src != '\0')
    {
        return -E2BIG;
    }

    return i;
}

/* Standard ctype character property bitmask array table */
const unsigned char _ctype[] =
{
    _C,_C,_C,_C,_C,_C,_C,_C,                        /* 0-7 */
    _C,_C|_S,_C|_S,_C|_S,_C|_S,_C|_S,_C,_C,         /* 8-15 */
    _C,_C,_C,_C,_C,_C,_C,_C,                        /* 16-23 */
    _C,_C,_C,_C,_C,_C,_C,_C,                        /* 24-31 */
    _S|_SP,_P,_P,_P,_P,_P,_P,_P,                    /* 32-39 */
    _P,_P,_P,_P,_P,_P,_P,_P,                        /* 40-47 */
    _D,_D,_D,_D,_D,_D,_D,_D,                        /* 48-55 */
    _D,_D,_P,_P,_P,_P,_P,_P,                        /* 56-63 */
    _P,_U|_X,_U|_X,_U|_X,_U|_X,_U|_X,_U|_X,_U,      /* 64-71 */
    _U,_U,_U,_U,_U,_U,_U,_U,                        /* 72-79 */
    _U,_U,_U,_U,_U,_U,_U,_U,                        /* 80-87 */
    _U,_U,_U,_P,_P,_P,_P,_P,                        /* 88-95 */
    _P,_L|_X,_L|_X,_L|_X,_L|_X,_L|_X,_L|_X,_L,      /* 96-103 */
    _L,_L,_L,_L,_L,_L,_L,_L,                        /* 104-111 */
    _L,_L,_L,_L,_L,_L,_L,_L,                        /* 112-119 */
    _L,_L,_L,_P,_P,_P,_P,_C                         /* 120-127 */
};

/* Greatest Common Divisor calculation */
unsigned long gcd(unsigned long a, unsigned long b)
{
    unsigned long r;

    while(b)
    {
        r = a % b;
        a = b;
        b = r;
    }

    return a;
}

__wsum csum_partial(const void *buff, int len, __wsum wsum)
{
    const unsigned short *ptr = buff;
    unsigned int sum = (__force unsigned int)wsum;

    while(len > 1)
    {
        sum += *ptr++;
        len -= 2;
    }

    if(len)
    {
        sum += *(const unsigned char *)ptr;
    }

    // fold 32-bit sum to 16 bits
    while (sum >> 16)
    {
        sum = (sum & 0xffff) + (sum >> 16);
    }

    return (__force __wsum)sum;
}

u32 crc32_le(u32 crc, const void *p, size_t len)
{
    const unsigned char *src = (const unsigned char *)p;

    crc = ~crc;

    while(len--)
    {
        crc ^= *src++;

        for(int i = 0; i < 8; i++)
        {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320 : 0);
        }
    }

    return ~crc;
}

u32 crc32_be(u32 crc, const void *p, size_t len)
{
    const unsigned char *src = (const unsigned char *)p;

    crc = ~crc;

    while(len--)
    {
        crc ^= (u32)*src++ << 24;

        for(int i = 0; i < 8; i++)
        {
            crc = (crc << 1) ^ ((crc & 0x80000000) ? 0x04C11DB7 : 0);
        }
    }

    return ~crc;
}


/* ==========================================================================
 * STUBS
 * ========================================================================== */

struct nlattr *nla_find(const struct nlattr *head, int len, int atype)
{
    return NULL;
}

int nla_memcpy(void *dest, const struct nlattr *src, int count)
{
    return 0;
}

int __nla_parse(struct nlattr **tb, int maxtype, const struct nlattr *head, 
                int len, const struct nla_policy *policy, unsigned int flags,
                struct netlink_ext_ack *extack)
{
    return 0;
}

int __nla_validate(const struct nlattr *head, int len, int maxtype,
                   const struct nla_policy *policy, unsigned int flags,
                   struct netlink_ext_ack *extack)
{
    return 0;
}

int nla_put(struct sk_buff *skb, int attrtype, int attrlen, const void *data)
{
    return 0;
}

int nla_put_64bit(struct sk_buff *skb, int attrtype, int attrlen, 
                  const void *data, int padattr)
{
    return 0;
}

struct nlattr *nla_reserve(struct sk_buff *skb, int attrtype, int attrlen)
{
    return NULL;
}

struct nlmsghdr *__nlmsg_put(struct sk_buff *skb, u32 portid, u32 seq, int type, 
                             int len, int flags)
{
    return NULL;
}

bool of_device_is_available(const void *device_node)
{
    return false;
}

void *of_find_property(const void *np, const char *name, int *lenp)
{
    return NULL;
}

bool of_property_read_bool(const void *np, const char *propname)
{
    return false;
}

void *of_prop_next_u32(const void *np, const char *propname, u32 *out_value)
{
    return NULL;
}

int drop_reasons_register_subsys(int subsys, const char **reasons)
{
    return 0;
}

void drop_reasons_unregister_subsys(int subsys)
{
    return;
}

struct faux_device *faux_device_create(const char *name, struct device *parent,
                                       const struct faux_device_ops *faux_ops)
{
    struct faux_device *fdev = mod_kmalloc(sizeof(struct faux_device) < 4096 ? 4096 : sizeof(struct faux_device));

    if(!fdev)
    {
        return NULL;
    }

    A_memset(fdev, 0, sizeof(struct faux_device));

    device_initialize(&fdev->dev);
    fdev->dev.parent = parent;

    if(name)
    {
        dev_set_name(&fdev->dev, "%s", name);
    }

    return fdev;
}

void faux_device_destroy(struct faux_device *fdev)
{
    if(fdev)
    {
        mod_kfree(fdev);
    }
}

void disable_irq(unsigned int irq)
{
    return;
}

void enable_irq(unsigned int irq)
{
    return;
}

/* Hardware Random Number Generator Stubs */
int devm_hwrng_register(struct device *dev, void *rng)
{
    return 0;
}

void devm_hwrng_unregister(struct device *dev, void *rng)
{
    return;
}

void __hw_addr_init(struct netdev_hw_addr_list *list)
{
    return;
}

int __hw_addr_sync(struct netdev_hw_addr_list *to_list, struct netdev_hw_addr_list *from_list, int alpha)
{
    return 0;
}

void __hw_addr_unsync(struct netdev_hw_addr_list *to_list, struct netdev_hw_addr_list *from_list, int alpha)
{
    return;
}

void netdev_set_default_ethtool_ops(struct net_device *dev, const struct ethtool_ops *ops)
{
    return;
}

int class_register(const struct class *class)
{
    return 0;
}

void class_unregister(const struct class *class)
{
    return;
}

int genl_register_family(void *family)
{
    return 0;
}

int genl_unregister_family(void *family)
{
    return 0;
}

void *genlmsg_put(struct sk_buff *skb, u32 portid, u32 seq, void *family, int flags, u8 cmd)
{
    return NULL;
}

int genlmsg_multicast_allns(void *family, struct sk_buff *skb, u32 portid, unsigned int group, gfp_t flags)
{
    return 0;
}

struct net *get_net_ns_by_pid(pid_t pid)
{
    extern struct net init_net;
    return &init_net;
}

void do_trace_netlink_extack(const char *msg)
{
    return;
}

void down_read(struct rw_semaphore *sem)
{
    return;
}

void up_read(struct rw_semaphore *sem)
{
    return;
}

int __cond_resched(void)
{
    scheduler();
    return 0;
}

void irq_work_sync(struct irq_work *work)
{
    return;
}

void rcu_barrier(void)
{
    // XXX: should block execution until all pending RCU callbacks complete
    return; 
}

void refcount_warn_saturate(refcount_t *r, enum refcount_saturation_type t)
{
    // XXX: should emit a warnings if a structure's reference tracking overflows
    return;
}

/* 
 * GRO (Generic Receive Offload) Receive Packet.
 */
gro_result_t gro_receive_skb(struct gro_node *gro, struct sk_buff *skb)
{
    (void)netif_rx(skb);
    return GRO_CONSUMED;
}

void call_rcu(struct rcu_head *head, rcu_callback_t func)
{
    if(head && func)
    {
        func(head);
    }
}

