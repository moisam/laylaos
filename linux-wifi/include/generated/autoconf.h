#ifndef __GENERATED_AUTOCONF_H__
#define __GENERATED_AUTOCONF_H__

/* Core OS Architecture Configs */
#define CONFIG_SMP 1
#define CONFIG_NR_CPUS 4
#define CONFIG_X86_64 1
#define CONFIG_64BIT 1

/* Basic Kernel Execution Feature Toggles */
#define CONFIG_TINY_RCU 1                /* Forcing simple RCU tracking despite SMP */
#define CONFIG_MMU 1
#define CONFIG_PRINTK 1

/* Wireless Core Toggles (mac80211 & cfg80211 configurations) */
#define CONFIG_WIRELESS 1
#define CONFIG_CFG80211 1
#define CONFIG_MAC80211 1
#define CONFIG_MAC80211_HAS_RC 1         /* Enables rate control engines */
#define CONFIG_MAC80211_RC_MINSTREL 1    /* Enables the default Minstrel algorithm */
#define CONFIG_MAC80211_RC_MINSTREL_HT 1 /* High-Throughput additions for 802.11n */
#define CONFIG_MAC80211_RC_DEFAULT "minstrel_ht"
#define CONFIG_MAC80211_STA_HASH_MAX_SIZE 1024

/* ath9k Specific Silicon Configuration Switches */
#define CONFIG_ATH9K 1
#define CONFIG_ATH9K_PCI 1               /* Enables regular PCI/PCIe bus attachment */
#define CONFIG_ATH9K_HW 1
#define CONFIG_ATH_COMMON 1
#define CONFIG_ATH9K_CORE 1
#define CONFIG_MAC80211_MESH 1

/* Disable features requiring heavy Linux kernel subsystems */
#undef CONFIG_ATH9K_DEBUGFS
#undef CONFIG_MAC80211_DEBUGFS
#undef CONFIG_MAC80211_LEDS

struct task_struct;
extern struct task_struct *laylaos_current_task_ptr;

#ifdef current
#undef current
#endif
#define current ((struct task_struct *)laylaos_current_task_ptr)

#ifdef get_current
#undef get_current
#endif
#define get_current() current

#endif /* __GENERATED_AUTOCONF_H__ */
