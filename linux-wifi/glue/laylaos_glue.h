#ifndef LAYLAOS_GLUE_H
#define LAYLAOS_GLUE_H

#include <linux/etherdevice.h>
#include <linux/ethtool.h>
#include <kernel/net/stats.h>
#include <laylaos_mutex_struct.h>

// prototypes for optimized memory functions from asmlib.a
// Library source can be downloaded from:
//     https://www.agner.org/optimize/#asmlib
void * A_memcpy(void * dest, const void * src, size_t count);
void * A_memset(void * dest, int c, size_t count);

// forward declarations
struct packet_t;
struct netif_t;
struct task_t;
struct file_t;

int vprintk(const char *fmt, va_list args);
int ksprintf(char *buf, size_t sz, const char *fmt, ...);
void ethernet_receive(struct netif_t *ifp, struct packet_t *p);
ssize_t randdev_read(dev_t dev, unsigned char *buf, size_t count);
pid_t start_kernel_task(char *name, void (*func)(void *), void *func_arg,
                        volatile struct task_t **t, int flags);
void unblock_task_no_preempt(volatile struct task_t *task);

void mod_task_sleep(void *wchan);
void mod_task_timeout(void *wchan, unsigned long long ticks);
void mod_kfree(const void *p);
void *mod_kmalloc(size_t sz);
void *mod_kcalloc(size_t m, size_t n);
void mod_set_task_property(int property);
void mod_unset_task_property(int property);

/*
 * This is taken as-is from kernel/net/netif.h.
 * We cannot include the file here as it pulls musl's socket.h, which
 * redefines struct sockaddr and this conflicts with Linux's sock.h.
 */
struct netif_t
{
    char name[IFNAMSIZ];                /**< interface name */
    int unit;                           /**< unit number for internal device 
                                             driver use */
    int flags;                          /**< IFF_* flags (defined in 
                                                          net/if.h) */
    int index;                          /**< index in interface list */
    int mtu;                            /**< Maximum Transfer Unit for 
                                             the device */
    volatile int sending;               /**< non-zero if currently sending */
    uint8_t hwaddr[6];                  /**< Ethernet hardware address */
    //struct netifaddr_t *addr;           /**< interface addresses */
    struct stats_nic stats;             /**< interface stats */

    unsigned long long last_arp_request_time;   /**< last ARP request time */
    void *priv;                         /**< driver private data */

    struct netif_t *next;               /**< next interface in list */

    int (*transmit)(struct netif_t *, 
                    struct packet_t *); /**< transmit function */
    long (*ioctl)(struct file_t *f, 
                 unsigned int, char *); /**< ioctl function */
};

int netif_attach(struct netif_t *ifp);
struct netif_t *netif_by_index(int i);
struct netif_t *netif_by_name(char *name);

/*
 * This is taken as-is from kernel/net/packet.h.
 * We cannot include the file here as it pulls kheap.h and vfs.h, which
 * redefines some functions and structs and this conflicts with Linux's 
 * internal ones.
 */
struct packet_t
{
    uint8_t *data;              /**< data buffer */
    uint8_t *head;              /**< data head */
    uint8_t *end;               /**< data end */
    size_t count;               /**< bytes in buffer */
    int flags;                  /**< flags */
    int refs;                   /**< reference count */
    uint32_t seq, end_seq;      /**< Starting and ending sequence numbers */
    struct netif_t *ifp;        /**< network interface */
    void (*free_packet)(struct packet_t *p);    /**< free function */
    struct packet_t *next;      /**< next packet buffer */
};

/*
 * This is taken as-is from mm/mmngr_phys.h.
 * Same issue as above.
 */
void *pmmngr_alloc_blocks(size_t size);
void *pmmngr_alloc_block(void);
void pmmngr_free_block(void *p);

#define HIMEM_START             0xFFFFC00000000000  /**< himem start */

/*
 * This is taken as-is from mm/mmngr_virtual.h.
 * Same issue as above.
 */
uintptr_t mmio_map(uintptr_t pstart, uintptr_t pend);

#define PROPERTY_PIN_TO_CPU         (1 << 17)   /**< task pinned to current cpu */


extern unsigned long long ticks;

extern volatile struct task_t *wq_task;
extern volatile struct task_t *dwq_task;
extern volatile struct task_t *tasklet_task;
extern volatile struct task_t *timer_task;

void wq_worker_func(void *arg);
void dwq_worker_func(void *arg);
void tasklet_worker_func(void *arg);
void timer_worker_func(void *arg);
void wlan_init_queues(void);

#endif      /* LAYLAOS_GLUE_H */
