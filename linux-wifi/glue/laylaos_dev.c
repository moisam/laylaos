#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <net/mac80211.h>
#include <net/cfg80211.h>
#include <kernel/net/wlan/wlan.h>
#include "ieee80211_i.h"
#include "src/wireless/core.h"
#include "laylaos_glue.h"

/*
#undef kfree
#undef kmalloc
#define wlan_kfree              kfree
#define wlan_kmalloc            kmalloc
void kfree(const void *p);
void *kmalloc(size_t sz);
*/

#undef printk
extern int printk(const char *fmt, ...);
extern void *route_for_ifp(struct netif_t *ifp);
extern void *dhcp_start(struct netif_t *ifp);

int wlan_trigger_hw_scan(struct net_device *dev);


/*
 * Definitions from kernel/dev.h, included here as we cannot include our
 * header file directly due to clashes with Linux headers.
 */
struct cdev_ops_t
{
    ssize_t (*read)(struct file_t *, off_t *, unsigned char *, size_t, int);
                                        /**< device read() function */
    ssize_t (*write)(struct file_t *, off_t *, unsigned char *, size_t, int);
                                        /**< device write() function */

    long (*ioctl)(dev_t dev, unsigned int cmd, char *arg, int kernel);
                        /**< device ioctl() function */
    long (*select)(struct file_t *f, int which, int record);/**< device select()
                                                          function */
    long (*poll)(struct file_t *, struct pollfd *);  /**< device poll()
                                                          function */
};

extern struct cdev_ops_t cdev_tab[];
int add_dev_node(char *name, dev_t dev, mode_t mode);

/*
 * Definitions from kernel/vfs.h, included here as we cannot include our
 * header file directly due to clashes with Linux headers.
 */
#define TO_DEVID(maj, min)      ((((maj) & 0x0fff) << 8) | ((min) & 0xff) | (((min) & 0xff00) << 12))
#define WLAN_DEV_MAJ            240                 // char (NOTE: this only stores MAJOR(devid))

/*
 * Definitions from kernel/irq.h, included here as we cannot include our
 * header file directly due to clashes with Linux headers.
 */
struct regs;

struct handler_t
{
    int (*handler)(struct regs *r, void *arg);/**< handler function */
    void *handler_arg;                        /**< handler function argument */
    char short_name[16];           /**< what this IRQ is used for */
    struct handler_t *next;        /**< next handler (for shared IRQs) */
};

void register_interrupt_handler(int n, struct handler_t *handler);

/*
 * Definitions from kernel/pci.h, included here as we cannot include our
 * header file directly due to clashes with Linux headers.
 */
struct pci_dev_t
{
    uint8_t base_class;     /**< device base class */
    uint8_t sub_class;      /**< device subclass */
    uint16_t segment;       /**< segment number (for PCIe) */
    uint16_t bus;           /**< bus number */
    uint8_t dev;            /**< device number */
    uint8_t function;       /**< function number */
    uint16_t vendor;        /**< device vendor id */
    uint16_t dev_id;        /**< device id */
    uint8_t irq[2];         /**< IRQ numbers */
    uint8_t msi_count;      /**< Count of MSI vectors allocated */
    uint8_t prog_if;        /**< programming interface */
    uint8_t rev;            /**< revision number */
    unsigned int bar[6];    /**< Base Address Registers (BARs) */
    volatile uintptr_t config_space; /**< device config space (for PCIe) */
    struct pci_dev_t *next; /**< next PCI device on kernel list */
    
    struct handler_t irq_handler;   /**< IRQ handler */
    int unit;               /**< unit number (used by device drivers to
                                 identify different devices) */

#define PCIDEV_FLAG_MSI_ENABLED         0x01    /**< MSI enabled */
#define PCIDEV_FLAG_MSIX_ENABLED        0x02    /**< MSI-X enabled */
#define PCIDEV_FLAG_MMIO                0x04    /**< device uses memory-mapped I/O (MMIO) */
    int flags;              /**< flags */
};

void pci_enable_busmastering(struct pci_dev_t *pci);
void pci_enable_interrupts(struct pci_dev_t *pci);
void pci_enable_memoryspace(struct pci_dev_t *pci);
void pci_enable_iospace(struct pci_dev_t *pci);
uintptr_t pci_get_io_size(struct pci_dev_t *pci, unsigned int barindex);
uintptr_t pci_get_bar_addr(struct pci_dev_t *pci, unsigned int barindex);

void pci_register_irq_handler(struct pci_dev_t *pci, 
                              int (*handler)(struct regs *, void *),
                              char *name);

int enable_msi(struct pci_dev_t *pci);

/*
 * Definitions from mm/mmngr_virtual.h, included here as we cannot include our
 * header file directly due to clashes with Linux headers.
 */
uintptr_t mmio_map(uintptr_t pstart, uintptr_t pend);


/* ==========================================================================
 * Definitions for the code below
 * ========================================================================== */

static int wlan_count = 0;

/* Global queue tracking pointer for EAPOL packets headed to userspace */
struct sk_buff_head eapol_rx_queue;
struct native_mutex_t rx_queue_lock; 

struct net_device *global_wlan_dev = NULL;
struct pci_driver *ath_pci_driver = NULL;

static volatile int scan_in_progress = 0;
static volatile int scan_completed = 0;
static volatile unsigned long last_scan_jiffies = 0;

#define PCI_VENDOR_ID_ATHEROS       0x168c

static const struct pci_device_id layla_ath9k_pci_table[] =
{
    { PCI_VDEVICE(ATHEROS, 0x002a) },
    { PCI_VDEVICE(ATHEROS, 0x002b) },
    { PCI_VDEVICE(ATHEROS, 0x002c) },
    { PCI_VDEVICE(ATHEROS, 0x0030) },
    { PCI_VDEVICE(ATHEROS, 0x0034) },
    { 0, }
};

#define PCI_CACHE_SIZE          8

struct
{
    struct pci_dev_t *pci;
    void *barvirt[6];
} pci_cache[PCI_CACHE_SIZE] = { 0, };

struct
{
    irq_handler_t linux_handler;
    struct handler_t handler;
    void *dev_id;
    unsigned int irq;
} pci_irq_cache[PCI_CACHE_SIZE] = { 0, };

struct
{
    unsigned int first_irq;
    unsigned int msi_count;
} pci_msi_cache[PCI_CACHE_SIZE] = { 0, };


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
 * PCI CONFIG SPACE
 * ========================================================================== */

uint32_t pci_config_read_long(struct pci_dev_t *pci, uint8_t offset);
uint16_t pci_config_read(struct pci_dev_t *pci, uint8_t offset);
uint8_t pci_config_read_byte(struct pci_dev_t *pci, uint8_t offset);
void pci_config_write_long(struct pci_dev_t *pci, uint8_t offset, uint32_t val);
void pci_config_write(struct pci_dev_t *pci, uint8_t offset, uint16_t val);
void pci_config_write_byte(struct pci_dev_t *pci, uint8_t offset, uint8_t val);


int pci_read_config_byte(const struct pci_dev *pdev, int where, u8 *val)
{
    if(!pdev || !pdev->laylaos_pci_device_ptr || !val)
    {
        return -EINVAL;
    }

    *val = pci_config_read_byte((struct pci_dev_t *)pdev->laylaos_pci_device_ptr, where);

    return 0;
}

int pci_read_config_dword(const struct pci_dev *pdev, int where, u32 *val)
{
    if(!pdev || !pdev->laylaos_pci_device_ptr || !val)
    {
        return -EINVAL;
    }

    *val = pci_config_read_long((struct pci_dev_t *)pdev->laylaos_pci_device_ptr, where);

    return 0;
}

int pci_write_config_byte(const struct pci_dev *pdev, int where, u8 val)
{
    if(!pdev || !pdev->laylaos_pci_device_ptr)
    {
        return -EINVAL;
    }

    pci_config_write_byte((struct pci_dev_t *)pdev->laylaos_pci_device_ptr, where, val);

    return 0;
}

int pci_write_config_dword(const struct pci_dev *pdev, int where, u32 val)
{
    if(!pdev || !pdev->laylaos_pci_device_ptr)
    {
        return -EINVAL;
    }

    pci_config_write_long((struct pci_dev_t *)pdev->laylaos_pci_device_ptr, where, val);

    return 0;
}


/* ==========================================================================
 * PCI FUNCTIONS
 * ========================================================================== */

int pcim_enable_device(struct pci_dev *pdev)
{
    return 0;
}

int pci_enable_device(struct pci_dev *pdev)
{
    return 0;
}

void pci_set_master(struct pci_dev *pdev)
{
    pci_enable_busmastering((struct pci_dev_t *)pdev->laylaos_pci_device_ptr);
}

int pcim_iomap_regions(struct pci_dev *pdev, int mask, const char *name)
{
    struct pci_dev_t *native = (struct pci_dev_t *)pdev->laylaos_pci_device_ptr;
    int i, j;

    printk("wlan: mapping io regions\n");

    if(!native)
    {
        return -EINVAL;
    }

    for(i = 0; i < PCI_CACHE_SIZE; i++)
    {
        if(pci_cache[i].pci == NULL)
        {
            pci_cache[i].pci = native;

            // check whether I/O is memory-mapped or normal I/O
            if((native->bar[0] & 0x1))
            {
                // I/O
                pci_cache[i].barvirt[0] = (void *)((uintptr_t)(native->bar[0] & ~0x3) | IOADDR_MASK);
            }
            else
            {
                // MMIO
                uintptr_t iosize = pci_get_io_size(native, 0);
                uintptr_t bar0 = pci_get_bar_addr(native, 0);

                if(iosize && bar0)
                {
                    bar0 &= ~0xf;
                    pci_cache[i].barvirt[0] = (void *)mmio_map(bar0, bar0 + iosize);
                }
                else
                {
                    pci_cache[i].barvirt[0] = 0;
                }
            }

            for(j = 1; j < 6; j++)
            {
                pci_cache[i].barvirt[j] = 0;
            }

            return 0;
        }
    }

    return -ENOMEM;
}

void __iomem * const *pcim_iomap_table(struct pci_dev *pdev)
{
    struct pci_dev_t *native = (struct pci_dev_t *)pdev->laylaos_pci_device_ptr;
    int i;

    if(!native)
    {
        printk("wlan: invalid pci for iomap\n");
        return NULL;
    }

    for(i = 0; i < PCI_CACHE_SIZE; i++)
    {
        if(pci_cache[i].pci == native)
        {
            printk("wlan: pci iomap @ 0x%lx (bar0 0x%x)\n", &pci_cache[i].barvirt[0], pci_cache[i].barvirt[0]);
            return (void __iomem * const *)&pci_cache[i].barvirt[0];
        }
    }

    printk("wlan: cannot find pci iomap\n");
    return NULL;
}

int pcie_capability_read_word(struct pci_dev *pdev, int pos, u16 *val)
{
    struct pci_dev_t *native = (struct pci_dev_t *)pdev->laylaos_pci_device_ptr;

    if(!pdev || !native || !val)
    {
        return -EINVAL;
    }

    // If the card doesn't support PCIe extensions, return error
    if(!pdev->pcie_cap)
    {
        *val = 0;
        return -EINVAL;
    }

    return pci_config_read(native, pdev->pcie_cap + pos);
}

int pcie_capability_clear_and_set_word_locked(struct pci_dev *pdev, int pos, u16 clear, u16 set)
{
    struct pci_dev_t *native = (struct pci_dev_t *)pdev->laylaos_pci_device_ptr;

    if(!pdev || !native)
    {
        return -EINVAL;
    }

    if(!pdev->pcie_cap)
    {
        return -EINVAL;
    }

    int absolute_offset = pdev->pcie_cap + pos;
    u16 current_val = 0;
    int ret;

    unsigned long flags = int_off();

    current_val = pci_config_read(native, absolute_offset);
    current_val &= ~clear;
    current_val |= set;
    pci_config_write(native, absolute_offset, current_val);

    int_on(flags);

    return ret;
}

int pci_enable_msi(struct pci_dev *pdev)
{
    struct pci_dev_t *native = (struct pci_dev_t *)pdev->laylaos_pci_device_ptr;

    printk("wlan: enabling msi\n");

    if(!native)
    {
        return -EINVAL;
    }

    int res = enable_msi(native);

    if(res == 0)
    {
        int i;

        pdev->irq = native->irq[0];

        for(i = 0; i < PCI_CACHE_SIZE; i++)
        {
            if(pci_msi_cache[i].first_irq == 0)
            {
                pci_msi_cache[i].first_irq = native->irq[0];
                pci_msi_cache[i].msi_count = native->msi_count;
                break;
            }
        }
    }

    return res;
}

int __pci_register_driver(struct pci_driver *drv, struct module *owner, const char *mod_name)
{
    if(!drv)
    {
        return -EINVAL;
    }

    if(drv->name[0] == 'a' && drv->name[1] == 't' && drv->name[2] == 'h')
    {
        ath_pci_driver = drv;
    }

    return 0;
}

void pci_unregister_driver(struct pci_driver *drv)
{
    if(drv && drv->name[0] == 'a' && drv->name[1] == 't' && drv->name[2] == 'h')
    {
        ath_pci_driver = NULL;
    }

    return;
}


/* ==========================================================================
 * IRQ
 * ========================================================================== */

int ath9k_intr(struct regs *r, void *arg)
{
    int i;

    for(i = 0; i < PCI_CACHE_SIZE; i++)
    {
        if(pci_irq_cache[i].dev_id == arg && pci_irq_cache[i].linux_handler != NULL)
        {
            /*
            switch_tty(1);
            printk("wlan: IRQ %d fired\n", pci_irq_cache[i].irq);
            screen_refresh(NULL);
            irqreturn_t res = pci_irq_cache[i].linux_handler(pci_irq_cache[i].irq, arg);
            return (res == IRQ_HANDLED);
            */
            pci_irq_cache[i].linux_handler(pci_irq_cache[i].irq, arg);
            return 1;
        }
    }

    return 0;
}

const void *free_irq(unsigned int irq, void *dev_id)
{
    int i;

    for(i = 0; i < PCI_CACHE_SIZE; i++)
    {
        if(pci_irq_cache[i].dev_id == dev_id)
        {
            pci_irq_cache[i].dev_id = NULL;
            pci_irq_cache[i].irq = 0;
            pci_irq_cache[i].linux_handler = NULL;
            break;
        }
    }

    // TODO: should un-register IRQ handler

    return NULL;
}

int request_threaded_irq(unsigned int irq, irq_handler_t handler,
                         irq_handler_t thread_fn, unsigned long irqflags,
                         const char *devname, void *dev_id)
{
    int i, j, k;

    for(i = 0; i < PCI_CACHE_SIZE; i++)
    {
        if(pci_irq_cache[i].linux_handler == NULL)
        {
            pci_irq_cache[i].linux_handler = handler;
            pci_irq_cache[i].irq = irq;
            pci_irq_cache[i].dev_id = dev_id;

            pci_irq_cache[i].handler.handler = ath9k_intr;
            pci_irq_cache[i].handler.handler_arg = dev_id;

            if(devname && *devname)
            {
                strcpy(pci_irq_cache[i].handler.short_name, devname);
            }
            else
            {
                strcpy(pci_irq_cache[i].handler.short_name, "wlan-handler");
            }

            for(j = 0; j < PCI_CACHE_SIZE; j++)
            {
                if(pci_msi_cache[j].first_irq == irq)
                {
                    for(k = 0; k < pci_msi_cache[i].msi_count; k++)
                    {
                        register_interrupt_handler(irq + 32 + k, &pci_irq_cache[i].handler);
                    }

                    break;
                }
            }

            if(j == PCI_CACHE_SIZE)
            {
                register_interrupt_handler(irq + 32, &pci_irq_cache[i].handler);
            }

            //printk("wlan: dev_id %lx, global_wlan_dev %lx\n", dev_id, global_wlan_dev);
            printk("wlan: IRQ handler set for device %s (IRQ %d)\n", devname, irq);
            //pci_register_irq_handler(dev_id, ath9k_intr, "ath9k");
            //for(;;);

            return 0;
        }
    }

    printk("wlan: IRQ cache full\n");

    return -ENOMEM;
}


/* ==========================================================================
 * /dev/wlan0 et al
 * ========================================================================== */

/* 
 * Dequeue captured EAPOL frames (0x888E) for wlan_daemon.
 */
ssize_t wlan_dev_read(struct file_t *f, off_t *pos,
                      unsigned char *buf, size_t count, int kernel)
{
    //switch_tty(1);
    //printk("wlan_dev_read:\n");

    if(!buf || count == 0)
    {
        return -EINVAL;
    }

    native_mutex_lock(&rx_queue_lock);

    if(skb_queue_empty(&eapol_rx_queue))
    {
        native_mutex_unlock(&rx_queue_lock);
        return -EAGAIN;
    }

    struct sk_buff *skb = skb_dequeue(&eapol_rx_queue);

    native_mutex_unlock(&rx_queue_lock);

    if(!skb)
    {
        return -EAGAIN;
    }

    size_t len = (skb->len > count) ? count : skb->len;

    A_memcpy(buf, skb->data, len);

    dev_kfree_skb_any(skb);

    return (ssize_t)len;
}

/* 
 * Used by wlan_daemon to send EAPOL handshake replies (Msg 2 & Msg 4).
 * EAPOL frames are standard 802.3 Ethernet frames (EtherType 0x888E), so we pass 
 * them directly to ndo_start_xmit() where mac80211 encapsulates them in 802.11!
 */
ssize_t wlan_dev_write(struct file_t *f, off_t *pos,
                      unsigned char *buf, size_t count, int kernel)
{
    //switch_tty(1);
    //printk("wlan_dev_write: 1\n");

    if(!global_wlan_dev || !buf || count < 14)
    {
        return -EINVAL;
    }

    struct sk_buff *skb = __alloc_skb(count + 128, 0, 0, 0);

    if(!skb)
    {
        return -ENOMEM;
    }

    skb_reserve(skb, 64);       /* headroom for 802.11 header conversion */
    A_memcpy(skb_put(skb, count), buf, count);
    skb->dev = global_wlan_dev;
    skb->protocol = htons(ETH_P_PAE); /* 0x888E */
    skb_reset_mac_header(skb);
    skb_set_network_header(skb, 14);

    __asm__ __volatile__("clflush (%0)" : : "r"(skb->data) : "memory");
    __asm__ __volatile__("mfence" : : : "memory");

    printk("wlan_dev_write: 7 - proto (%x, %x, %x)\n", skb->protocol, ETH_P_PAE, htons(ETH_P_PAE));

    if(global_wlan_dev->netdev_ops && global_wlan_dev->netdev_ops->ndo_start_xmit)
    {
        printk("wlan_dev_write: 7a\n");
        local_bh_disable();
        global_wlan_dev->netdev_ops->ndo_start_xmit(skb, global_wlan_dev);
        local_bh_enable();
        return count;
    }

    printk("wlan_dev_write: 7b\n");
    dev_kfree_skb_any(skb);
    return -ENODEV;
}


/* 
 * Callback invoked by cfg80211_bss_iter() for every entry in rdev->bss_list
 */
static void laylaos_bss_iter_cb(struct wiphy *wiphy,
                                struct cfg80211_bss *bss,
                                void *data)
{
    struct wlan_scan_results_t *res = (struct wlan_scan_results_t *)data;

    if(!res || res->count >= MAX_SCAN_RESULTS)
    {
        return;
    }

    struct wlan_bss_info_t *entry = &res->entries[res->count];
    A_memset(entry, 0, sizeof(*entry));

    A_memcpy(entry->bssid, bss->bssid, 6);
    entry->freq = bss->channel ? bss->channel->center_freq : 0;
    entry->signal_dbm = bss->signal / 100; /* mBm -> dBm */
    entry->capability = bss->capability;

    /* extract SSID IE */
    rcu_read_lock();
    const struct cfg80211_bss_ies *ies = rcu_dereference(bss->ies);

    if(ies && ies->data && ies->len > 0)
    {
        const u8 *ssid_ie = cfg80211_find_ie(WLAN_EID_SSID, ies->data, ies->len);
        if(ssid_ie && ssid_ie[1] > 0)
        {
            u8 len = (ssid_ie[1] > 32) ? 32 : ssid_ie[1];
            A_memcpy(entry->ssid, ssid_ie + 2, len);
            entry->ssid[len] = '\0';
        }
    }

    rcu_read_unlock();

    res->count++;
}


int wlan_handle_connect_ioctl(struct net_device *dev, struct wlan_connect_param_t *cparam)
{
    static const u8 wpa2_rsn_ie[] =
    {
        0x30, 0x14,                         /* Tag: RSN Information (48), Length: 20 */
        0x01, 0x00,                         /* Version: 1 */
        0x00, 0x0f, 0xac, 0x04,             /* Group Cipher: AES-CCMP */
        0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, /* Pairwise Cipher: AES-CCMP */
        0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, /* AKM Suite: PSK */
        0x00, 0x00                          /* RSN Capabilities: 0x0000 */
    };

    struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(dev);
    struct wiphy *wiphy = sdata->local->hw.wiphy;
    struct cfg80211_registered_device *rdev = wiphy_to_rdev(wiphy);

    if(dev->ieee80211_ptr && !dev->ieee80211_ptr->netdev)
    {
        dev->ieee80211_ptr->netdev = dev;
    }

    if(cparam->ssid_len > 32)
    {
        return -EINVAL;
    }

    struct cfg80211_connect_params sme;
    A_memset(&sme, 0, sizeof(sme));

    sme.bssid = cparam->bssid;
    sme.ssid = (const u8 *)cparam->ssid;
    sme.ssid_len = cparam->ssid_len;
    sme.channel = ieee80211_get_channel(wiphy, cparam->freq);
    sme.auth_type = NL80211_AUTHTYPE_OPEN_SYSTEM;

    if(cparam->encrypted)
    {
        sme.privacy = true;
        sme.crypto.wpa_versions = NL80211_WPA_VERSION_2;
        sme.crypto.cipher_group = WLAN_CIPHER_SUITE_CCMP;
        sme.crypto.n_ciphers_pairwise = 1;
        sme.crypto.ciphers_pairwise[0] = WLAN_CIPHER_SUITE_CCMP;
        sme.crypto.n_akm_suites = 1;
        sme.crypto.akm_suites[0] = WLAN_AKM_SUITE_PSK;
        sme.crypto.control_port = true;
        sme.crypto.control_port_ethertype = cpu_to_be16(ETH_P_PAE);

        sme.ie = wpa2_rsn_ie;
        sme.ie_len = sizeof(wpa2_rsn_ie);
    }

    //wiphy_lock(wiphy);
    int ret = cfg80211_connect(rdev, dev, &sme, NULL, 0);
    //wiphy_unlock(wiphy);

    printk("wlan: cfg80211_connect('%s', %u MHz) -> %d\n",
           cparam->ssid, cparam->freq, ret);

    return ret;
}


int wlan_handle_set_key_ioctl(struct net_device *dev, struct wlan_key_param_t *kparam)
{
    struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(dev);
    struct wiphy *wiphy = sdata->local->hw.wiphy;
    struct cfg80211_registered_device *rdev = wiphy_to_rdev(wiphy);

    struct key_params params;
    A_memset(&params, 0, sizeof(params));
    params.key = kparam->key_bytes;
    params.key_len = kparam->key_len;
    params.cipher = WLAN_CIPHER_SUITE_CCMP;

    const u8 *mac_addr = kparam->pairwise ? kparam->bssid : NULL;
    int ret = -EOPNOTSUPP;

    //wiphy_lock(wiphy);
    local_bh_disable();

    if(rdev->ops && rdev->ops->add_key)
    {
        ret = rdev->ops->add_key(wiphy, &sdata->wdev, -1, kparam->key_idx,
                                 kparam->pairwise, mac_addr, &params);

        /* 
         * only call set_default_key() for GROUP keys (pairwise == 0),
         * and pass unicast = FALSE, multicast = TRUE so we never overwrite the PTK
         */
        if(ret == 0 && !kparam->pairwise && rdev->ops->set_default_key)
        {
            rdev->ops->set_default_key(wiphy, dev, -1, kparam->key_idx,
                                       false, true);
        }
    }

    // we need this to allow DHCP traffic through
    if(ret == 0 && kparam->pairwise)
    {
        struct station_parameters sparams;

        A_memset(&sparams, 0, sizeof(sparams));

        sparams.listen_interval = -1;
        sparams.support_p2p_ps  = -1;
        sparams.link_sta_params.link_id = -1;
        sparams.sta_flags_mask = BIT(NL80211_STA_FLAG_AUTHORIZED);
        sparams.sta_flags_set  = BIT(NL80211_STA_FLAG_AUTHORIZED);

        if(rdev->ops->change_station)
        {
            int st_ret = rdev->ops->change_station(wiphy, &sdata->wdev, kparam->bssid, &sparams);

            if(st_ret == 0)
            {
                printk("wlan: change_station(AUTHORIZED) -> %d\n", st_ret);
            }
            else
            {
                printk("wlan: failed to change_station(AUTHORIZED) -> err %d\n", st_ret);
                ret = -EINVAL;
            }
        }
    }

    //wiphy_unlock(wiphy);
    local_bh_enable();

    if(ret == 0)
    {
        printk("wlan: installed %s key (idx=%d, len=%u) -> %d\n",
               kparam->pairwise ? "PTK" : "GTK", kparam->key_idx, kparam->key_len, ret);
    }

    return ret;
}


// User-space passes the calculated WPA keys back down to the kernel
ssize_t wlan_ioctl(dev_t dev, unsigned int cmd, char *arg, int kernel)
{
    //switch_tty(1);
    //printk("wlan_ioctl:\n");

    if(!global_wlan_dev)
    {
        return -ENODEV;
    }

    switch(cmd)
    {
        case WLAN_IOCTL_GET_MAC:
        {
            struct wlan_mac_param_t *user_mac = (struct wlan_mac_param_t *)arg;

            if(!user_mac)
            {
                return -EINVAL;
            }

            A_memcpy(user_mac->mac_bytes, global_wlan_dev->dev_addr, 6);
            return 0;
        }

        case WLAN_IOCTL_SCAN:
        {
            // check another scan is not underway
            if(scan_in_progress)
            {
                return -EAGAIN;
            }

            return wlan_trigger_hw_scan(global_wlan_dev);
        }

        case WLAN_IOCTL_GET_SCAN_RESULTS:
        {
            struct wlan_scan_results_t *out = (struct wlan_scan_results_t *)arg;

            if(!out || !global_wlan_dev)
            {
                return -EINVAL;
            }

            struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(global_wlan_dev);

            if (!sdata || !sdata->local || !sdata->local->hw.wiphy)
            {
                return -EINVAL;
            }

            struct wiphy *wiphy = sdata->local->hw.wiphy;

            out->count = 0;
            out->scan_done = scan_completed;

            cfg80211_bss_iter(wiphy, NULL, laylaos_bss_iter_cb, out);

            // if no scan has ever completed and no BSS entries exist yet,
            // tell the user program
            if(!scan_completed && out->count == 0)
            {
                return -EAGAIN;
            }

            return 0;
        }

        case WLAN_IOCTL_CONNECT:
        {
            struct wlan_connect_param_t *cparam = (struct wlan_connect_param_t *)arg;

            if(!cparam)
            {
                return -EINVAL;
            }

            return wlan_handle_connect_ioctl(global_wlan_dev, cparam);
        }

        case WLAN_IOCTL_SET_KEY:
        {
            struct wlan_key_param_t *kparam = (struct wlan_key_param_t *)arg;

            if(!kparam)
            {
                return -EINVAL;
            }

            return wlan_handle_set_key_ioctl(global_wlan_dev, kparam);
        }

        case WLAN_IOCTL_GET_STATUS:
        {
            struct wlan_status_t *st = (struct wlan_status_t *)arg;

            if(!st)
            {
                return -EINVAL;
            }

            A_memset(st, 0, sizeof(*st));

            if(!global_wlan_dev)
            {
                return 0;
            }

            struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(global_wlan_dev);

            if(!sdata || !sdata->local || !sdata->local->hw.wiphy)
            {
                return 0;
            }

            struct ieee80211_local *local = sdata->local;
            struct cfg80211_registered_device *rdev = wiphy_to_rdev(local->hw.wiphy);

            st->netif_up      = !!netif_running(global_wlan_dev);
            st->sdata_running = !!ieee80211_sdata_running(sdata);
            st->local_started = !!local->started;
            st->scanning      = !!(local->scanning || (rdev && (rdev->scan_req || rdev->scan_msg)));

            // device is ready once interface is up, hardware is started,
            // and no scan/reconfig is active
            if(st->netif_up && st->sdata_running && st->local_started &&
               !st->scanning && !local->in_reconfig && !local->quiescing)
            {
                st->ready = 1;
            }

            return 0;
        }

        case WLAN_IOCTL_DHCP_REQUEST:
        {
            // Obtain network parameters using DHCP
            struct netif_t *ifp = (struct netif_t *)global_wlan_dev->laylaos_netif_ptr;

            if(!ifp)
            {
                return -ENXIO;
            }

            if(!route_for_ifp(ifp))
            {
            	printk("%s: starting DHCP discovery\n", ifp->name);

                dhcp_start(ifp);
            }

            return 0;
        }

        case WLAN_IOCTL_GET_LINK_INFO:
        {
            struct wlan_link_info_t *info = (struct wlan_link_info_t *)arg;

            if(!info)
            {
                return -EINVAL;
            }

            A_memset(info, 0, sizeof(*info));

            struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(global_wlan_dev);

            if(sdata && sdata->u.mgd.associated)
            {
                info->connected = 1;
                A_memcpy(info->bssid, sdata->vif.cfg.ap_addr, 6);

                size_t slen = sdata->vif.cfg.ssid_len > 32 ? 32 : sdata->vif.cfg.ssid_len;

                A_memcpy(info->ssid, sdata->vif.cfg.ssid, slen);
                info->ssid[slen] = '\0';

                if(sdata->deflink.conf && sdata->deflink.conf->chanreq.oper.chan)
                {
                    info->freq = sdata->deflink.conf->chanreq.oper.chan->center_freq;
                }

                info->signal_dbm = sdata->deflink.u.mgd.last_ave_beacon_signal;
            }

            return 0;
        }

        case WLAN_IOCTL_DISCONNECT:
        {
            struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(global_wlan_dev);

            if(!sdata || !sdata->local || !sdata->local->hw.wiphy)
            {
                return -EINVAL;
            }

            struct wiphy *wiphy = sdata->local->hw.wiphy;
            struct cfg80211_registered_device *rdev = wiphy_to_rdev(wiphy);

            int ret = cfg80211_disconnect(rdev, global_wlan_dev, WLAN_REASON_DEAUTH_LEAVING, true);

            /* Flush any stale EAPOL frames from eapol_rx_queue */
            native_mutex_lock(&rx_queue_lock);
            skb_queue_purge(&eapol_rx_queue);
            native_mutex_unlock(&rx_queue_lock);

            printk("wlan: disconnected from AP -> %d\n", ret);

            return ret;
        }

        default:
            return -EINVAL;
    }
}


int register_netdevice(struct net_device *dev)
{
    if(!dev || !dev->laylaos_netif_ptr)
    {
        return -EINVAL;
    }

    struct netif_t *ifp = (struct netif_t *)dev->laylaos_netif_ptr;

    A_memcpy(ifp->name, dev->name, sizeof(ifp->name) - 1);
    A_memcpy(ifp->hwaddr, dev->dev_addr, 6);

    int result = netif_attach(ifp);

    if(result != 0)
    {
        return result;
    }

    /*
    char buf[16];

    ksprintf(buf, 16, "wlan%d", wlan_count);
    add_dev_node(buf, TO_DEVID(WLAN_DEV_MAJ, wlan_count), (S_IFCHR | 0666)); // crw-rw-rw-

    ksprintf(ifp->name, sizeof(ifp->name), "wlan%d", wlan_count++);
    */
    add_dev_node(ifp->name, TO_DEVID(WLAN_DEV_MAJ, wlan_count), (S_IFCHR | 0666)); // crw-rw-rw-
    cdev_tab[WLAN_DEV_MAJ].read = wlan_dev_read;
    cdev_tab[WLAN_DEV_MAJ].write = wlan_dev_write;
    cdev_tab[WLAN_DEV_MAJ].ioctl = wlan_ioctl;

    global_wlan_dev = dev;
    skb_queue_head_init(&eapol_rx_queue);
    //ifp->flags |= (IFF_UP | IFF_RUNNING);

    if(dev->ieee80211_ptr)
    {
        struct wireless_dev *wdev = dev->ieee80211_ptr;
        wdev->netdev = dev;
        wdev->registered = true;

        //cfg80211_init_wdev(wdev);
        INIT_LIST_HEAD(&wdev->mgmt_registrations);
        INIT_LIST_HEAD(&wdev->event_list);
        INIT_LIST_HEAD(&wdev->pmsr_list);
        spin_lock_init(&wdev->event_lock);
        spin_lock_init(&wdev->pmsr_lock);

        if(wdev->wiphy && list_empty(&wdev->list))
        {
            list_add_tail(&wdev->list, &wdev->wiphy->wdev_list);
        }
    }

    printk("wlan: interface %s attached successfully\n", ifp->name);

    return 0;
}


#define req_size        (sizeof(struct cfg80211_scan_request) +              \
                               (32 * sizeof(struct ieee80211_channel *)))
#define req_total_size  (req_size + sizeof(struct cfg80211_ssid))

// static scan request buffer (reused across all scans)
static u8 persistent_scan_buf[req_total_size];


int wlan_trigger_hw_scan(struct net_device *dev)
{
    struct ieee80211_sub_if_data *sdata = IEEE80211_DEV_TO_SUB_IF(dev);

    if(!sdata || !sdata->local)
    {
        return -EINVAL;
    }

    struct wiphy *wiphy = sdata->local->hw.wiphy;
    struct ieee80211_supported_band *sband = wiphy->bands[NL80211_BAND_2GHZ];

    if(!sband || sband->n_channels == 0)
    {
        return -ENOENT;
    }

    // check another scan is not underway
    if(scan_in_progress)
    {
        return -EBUSY;
    }

    scan_completed = 0;
    scan_in_progress = 1;

    struct cfg80211_scan_request *req = (struct cfg80211_scan_request *)&persistent_scan_buf;
    A_memset(req, 0, req_total_size);

    req->ssids = (struct cfg80211_ssid *)((char *)req + req_size);
    req->n_ssids = 1;

    // Populate the channel pointers to scan
    for(int i = 0; i < sband->n_channels; i++)
    {
        req->channels[i] = &sband->channels[i];
    }

    req->n_channels = sband->n_channels;
    req->wiphy = wiphy;
    req->wdev = &sdata->wdev;
    A_memset(req->bssid, 0xFF, ETH_ALEN);   // Broadcast BSSID

    // Launch mac80211's native software scan worker
    //wiphy_lock(wiphy);
    int ret = ieee80211_request_scan(sdata, req);
    //wiphy_unlock(wiphy);

    if(ret != 0)
    {
        printk("wlan: ieee80211_request_scan() failed: %d\n", ret);
        scan_in_progress = 0;
        return ret;
    }

    printk("wlan: hardware scan started across %d channels\n", req->n_channels);
    return 0;
}

#undef req_total_size
#undef req_size


void laylaos_notify_scan_done(struct cfg80211_scan_request *request, bool aborted)
{
    if(!request)
    {
        return;
    }

    printk("wlan: channel scan complete (aborted=%d)\n", aborted);

    scan_in_progress = 0;

    if(!aborted)
    {
        last_scan_jiffies = jiffies;
        scan_completed = 1;
    }
}


static int laylaos_wifi_interface_up(void)
{
    if(!global_wlan_dev)
    {
        printk("wlan: global device handle not set\n");
        return -ENODEV;
    }

    const struct net_device_ops *ops = global_wlan_dev->netdev_ops;

    if(ops && ops->ndo_open)
    {
        printk("wlan: bringing device up\n");

        set_bit(__LINK_STATE_START, &global_wlan_dev->state);
        global_wlan_dev->flags |= IFF_UP | IFF_RUNNING;

        // run ath9k_pci_open
        int ret = ops->ndo_open(global_wlan_dev);

        if(ret != 0)
        {
            printk("wlan: ndo_open failed with error %d\n", ret);
            clear_bit(__LINK_STATE_START, &global_wlan_dev->state);
            global_wlan_dev->flags &= ~(IFF_UP | IFF_RUNNING);
            return ret;
        }

        struct netif_t *ifp = (struct netif_t *)global_wlan_dev->laylaos_netif_ptr;

        if(ifp)
        {
            ifp->flags |= (IFF_UP | IFF_RUNNING);
        }

        printk("wlan: hardware interrupts are now live\n");
        return 0;
    }

    printk("wlan: ndo_open vector missing\n");
    return -EINVAL;
}


/* 
 * Locate the upstream parent bridge device.
 * In a standard PCI Express layout, the parent bridge is a Type 1 Header 
 * PCI device whose Secondary Bus Number matches our current card's bus.
 */
static struct pci_dev *laylaos_find_parent_bridge(struct pci_dev *pdev)
{
    struct pci_dev_t *native_card = (struct pci_dev_t *)pdev->laylaos_pci_device_ptr;

    if(!native_card || native_card->bus == 0)
    {
        return NULL; // Root bus devices have no upstream parent bridges
    }

    extern struct pci_dev_t *first_pci;
    struct pci_dev_t *current_native;

    for(current_native = first_pci; current_native != NULL; current_native = current_native->next)
    {
        /* 
         * Search Criteria:
         * 1. Must be a Bridge Controller (Base Class == 0x06)
         * 2. Must be a PCI-to-PCI Bridge (Sub Class == 0x04)
         */
        if(current_native->base_class == 0x06 && current_native->sub_class == 0x04)
        {
            /* 
             * Read the Bridge's Configuration space at byte offset 0x18.
             * In a Type 1 Header layout:
             *   - Bits 7:0   = Primary Bus Number
             *   - Bits 15:8  = Secondary Bus Number (The bus created behind the bridge)
             */
            uint32_t bus_reg = pci_config_read_long(current_native, 0x18);
            uint8_t secondary_bus = (bus_reg >> 8) & 0xFF;

            // If this bridge generated our card's bus, we found the parent
            if(secondary_bus == native_card->bus)
            {
                printk("wlan: Found parent bridge for card at %u:%u.%u\n", 
                        current_native->bus, current_native->dev, current_native->function);

                struct pci_dev *parent_dev = mod_kmalloc(sizeof(struct pci_dev));

                if(!parent_dev)
                {
                    return NULL;
                }

                //printk("wlan: parent_dev %lx\n", parent_dev);
                A_memset(parent_dev, 0, sizeof(struct pci_dev));

                parent_dev->laylaos_pci_device_ptr = (void *)current_native;
                parent_dev->vendor = current_native->vendor;
                parent_dev->device = current_native->dev_id;
                
                /* 
                 * Parse the PCIe Capability Pointer chain for the parent bridge
                 * so that pcie_capability_read_word() can execute register edits on it
                 */
                uint32_t stat = pci_config_read_long(current_native, 0x04) >> 16;

                if(stat & (1 << 4))
                {
                    uint32_t capptr = pci_config_read_long(current_native, 0x34) & 0xFF;

                    while(capptr)
                    {
                        uint32_t capreg = pci_config_read_long(current_native, capptr);

                        if((capreg & 0xFF) == 0x10)     // PCI Express Capability ID
                        {
                            parent_dev->pcie_cap = capptr;
                            break;
                        }

                        capptr = (capreg >> 8) & 0xFF;
                    }
                }

                return parent_dev;
            }
        }
    }

    return NULL;
}


int ath9k_pci_dev_init(struct pci_dev_t *native_pci)
{
    struct pci_dev *pdev;
    struct pci_bus *bus;
    int i;

    if(!(pdev = mod_kmalloc(sizeof(struct pci_dev))))
    {
        return -ENOMEM;
    }

    if(!(bus = mod_kmalloc(sizeof(struct pci_bus))))
    {
        mod_kfree(pdev);
        return -ENOMEM;
    }

    A_memset(pdev, 0, sizeof(struct pci_dev));
    A_memset(bus, 0, sizeof(struct pci_bus));

    pdev->laylaos_pci_device_ptr = (void *)native_pci;
    pdev->vendor = native_pci->vendor;
    pdev->device = native_pci->dev_id;
    pdev->irq    = native_pci->irq[0];
    pdev->bus    = bus;

    bus->number  = native_pci->bus;
    bus->self    = laylaos_find_parent_bridge(pdev);

    for(i = 0; i < 6; i++)
    {
        pdev->resource[i].flags = (native_pci->bar[i] & 0x1) ? IORESOURCE_IO :
                                    native_pci->bar[i] ? IORESOURCE_MEM : 0;
        pdev->resource[i].start = pci_get_bar_addr(native_pci, i) & ~0xf;
        pdev->resource[i].end = pdev->resource[i].start + pci_get_io_size(native_pci, i);
    }

    /* Populate the card's local pcie_cap pointer structure */
    uint32_t stat = pci_config_read_long(native_pci, 0x04) >> 16;

    if(stat & (1 << 4))
    {
        uint32_t capptr = pci_config_read_long(native_pci, 0x34) & 0xFF;

        while(capptr)
        {
            uint32_t capreg = pci_config_read_long(native_pci, capptr);

            if((capreg & 0xFF) == 0x10)
            {
                pdev->pcie_cap = capptr;
                break;
            }

            capptr = (capreg >> 8) & 0xFF;
        }
    }

    pci_enable_busmastering(native_pci);
    pci_enable_interrupts(native_pci);
    pci_enable_memoryspace(native_pci);

    if(ath_pci_driver != NULL)
    {
        // This executes ath_pci_probe() inside ath9k, initializing registers
        int result = ath_pci_driver->probe(pdev, &layla_ath9k_pci_table[0]);

        if(result != 0)
        {
            printk("wlan: device probe failed: %d\n", result);
            screen_refresh(NULL);

            mod_kfree(pdev);
            mod_kfree(bus);

            return result;
        }

        printk("wlan: device initialized\n");

        laylaos_wifi_interface_up();
    }
    else
    {
        printk("wlan: no driver found\n");
    }

    return 0;
}

