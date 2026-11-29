
HOSTARCH         := $(if $(HOST) == "x86_64",x86_64,i386)

KERNEL_CC        ?= gcc

# optimisation and general flags
KERNEL_CFLAGS    := -Wall -Wextra -O2 -fPIC -DPIC -nostdinc -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -fms-extensions -std=gnu11 -mno-mmx -mno-sse -mno-sse2 -fno-omit-frame-pointer

# host arch flag
KERNEL_CFLAGS    := $(KERNEL_CFLAGS) -D__$(HOSTARCH)__

# warning flags
KERNEL_CFLAGS    := $(KERNEL_CFLAGS) -Wno-unused-parameter -Wno-sign-compare -Wno-type-limits -Wno-pointer-sign -Wno-unused-variable -Wno-comment

# LaylaOS and related flags
KERNEL_CFLAGS    := $(KERNEL_CFLAGS) -D__laylaos__ -D_BSD_SOURCE -D_GNU_SOURCE  -D__GLIBC__ -D__USE_MISC -Dmemcpy=A_memcpy -Dmemset=A_memset

# arch-specific flags
KERNEL_CFLAGS    := $(KERNEL_CFLAGS) $(if $(HOST) == "x86_64",-z max-page-size=0x1000 -mcmodel=large -mno-red-zone -DCONFIG_64BIT -DCONFIG_X86_64 -DCONFIG_PHYS_ADDR_T_64BIT -DCONFIG_ARCH_DMA_ADDR_T_64BIT -DCONFIG_PGTABLE_LEVELS=5 -DCONFIG_ARCH_HAS_MEM_ENCRYPT -DCONFIG_HAVE_ARCH_WITHIN_STACK_FRAMES -DCONFIG_THREAD_INFO_IN_TASK -DCONFIG_HAVE_MOD_ARCH_SPECIFIC -DCONFIG_ARCH_HAS_PTE_SPECIAL -DCONFIG_HAVE_ARCH_THREAD_STRUCT_WHITELIST -DCONFIG_ARCH_WANT_BATCHED_UNMAP_TLB_FLUSH -DCONFIG_X86_L1_CACHE_SHIFT=6 -DCONFIG_X86_INTERNODE_CACHE_SHIFT=6 -DCONFIG_ARCH_HAS_CACHE_LINE_SIZE,)

# Linux kernel flags
KERNEL_CFLAGS    := $(KERNEL_CFLAGS) -D__KERNEL__ -D__GNUC__ -DCOMPILE_OFFSETS -DCONFIG_SMP -DCONFIG_NR_CPUS=4 -DCONFIG_PAGE_SHIFT=12 -D'IS_ENABLED(x)'='0' -DCONFIG_HZ=100 -DCONFIG_TINY_RCU -DCONFIG_TINY_SRCU -DCONFIG_MMU -DCONFIG_FLATMEM -DCONFIG_HAS_DMA -DCONFIG_DMA_NEED_SYNC -D__DISABLE_EXPORTS -DCONFIG_HAS_IOPORT_MAP -DCONFIG_PRINTK -DCONFIG_CRYPTO_LIB_AES_CBC_MACS=1

# atheros module flags
KERNEL_CFLAGS    := $(KERNEL_CFLAGS) -DCONFIG_PCI=1 -DCONFIG_PCI_MSI=1 -DCONFIG_WIRELESS -DCONFIG_ATH9K_PCI -DCONFIG_ATH_DEBUG -DCONFIG_OF -DCONFIG_CFG80211_WEXT -DCONFIG_WEXT_CORE -DCONFIG_WEXT_PROC -DCONFIG_WEXT_PRIV -DCONFIG_WIRELESS_EXT -DCONFIG_ATH9K_BTCOEX_SUPPORT -DCONFIG_ATH9K_PCOEM -DCONFIG_ATH9K_WOW -DCONFIG_ATH9K_DYNACK -DCONFIG_PM -DCONFIG_ATH9K_HWRNG
KERNEL_CFLAGS    := $(KERNEL_CFLAGS) -DKBUILD_MODNAME='"ath9k"' -DKBUILD_MODFILE='"ath9k"'

ATH_SRCDIR   = ./linux-$(LINUX_VERSION)/drivers/net/wireless/ath
MAC_SRCDIR   = ./linux-$(LINUX_VERSION)/net/mac80211
CFG_SRCDIR   = ./linux-$(LINUX_VERSION)/net/wireless
LIB_SRCDIR   = ./linux-$(LINUX_VERSION)/lib

INCLUDES = -I./include \
           -I./linux-$(LINUX_VERSION)/include \
           -I./linux-$(LINUX_VERSION)/arch/x86/include \
           -I./linux-$(LINUX_VERSION)/arch/x86/include/uapi \
           -I./linux-$(LINUX_VERSION)/include/uapi \
           -I./linux-$(LINUX_VERSION)/lib/crypto \
           -I$(ATH_SRCDIR) \
           -I$(ATH_SRCDIR)/ath9k \
           -I$(MAC_SRCDIR) \
           -I$(CFG_SRCDIR) \
           -I$(SYSROOT)/usr/include

SRCS_ATH     = $(filter-out $(ATH_SRCDIR)/trace.c, $(wildcard $(ATH_SRCDIR)/*.c))

SRCS_ATH9K   = $(filter-out $(ATH_SRCDIR)/ath9k/trace.c \
                            $(ATH_SRCDIR)/ath9k/led.c \
                            $(ATH_SRCDIR)/ath9k/dfs.c \
                            $(ATH_SRCDIR)/ath9k/dfs_debug.c \
                            $(ATH_SRCDIR)/ath9k/debug.c \
                            $(ATH_SRCDIR)/ath9k/debug_sta.c \
                            $(ATH_SRCDIR)/ath9k/common-debug.c \
                            $(ATH_SRCDIR)/ath9k/common-spectral.c \
                            $(ATH_SRCDIR)/ath9k/htc_drv_debug.c \
                            $(ATH_SRCDIR)/ath9k/tx99.c \
                            $(ATH_SRCDIR)/ath9k/ahb.c \
                            $(ATH_SRCDIR)/ath9k/hif_usb.c \
                            $(ATH_SRCDIR)/ath9k/htc_%.c \
                            $(ATH_SRCDIR)/ath9k/wmi.c \
                            , $(wildcard $(ATH_SRCDIR)/ath9k/*.c))

SRCS_MAC     = $(filter-out $(MAC_SRCDIR)/debugfs.c \
                            $(MAC_SRCDIR)/debugfs_key.c \
                            $(MAC_SRCDIR)/debugfs_netdev.c \
                            $(MAC_SRCDIR)/debugfs_sta.c \
                            $(MAC_SRCDIR)/led.c \
                            , $(wildcard $(MAC_SRCDIR)/*.c))

SRCS_CFG     = $(filter-out $(CFG_SRCDIR)/debugfs.c, $(wildcard $(CFG_SRCDIR)/*.c))

SRCS_GLUE    = laylaos_glue.c laylaos_async.c laylaos_sync.c \
               laylaos_print.c laylaos_dev.c \
               laylaos_crypto.c laylaos_mbedtls_backend.c

SRCS_LINUX   = $(LIB_SRCDIR)/rhashtable.c \
               $(LIB_SRCDIR)/rbtree.c \
               $(LIB_SRCDIR)/crypto/aes.c

ALL_SRCS     = $(SRCS_MAC) $(SRCS_CFG) $(SRCS_ATH) $(SRCS_ATH9K) $(SRCS_GLUE) $(SRCS_LINUX)

# MBed TLS src
CRYPTO_SRCDIR  = ./mbedtls/tf-psa-crypto/drivers/builtin/src
CRYPTO_ROOTDIR = ./mbedtls/

SRCS_CRYPTO = $(CRYPTO_SRCDIR)/aes.c \
              $(CRYPTO_SRCDIR)/cipher.c \
              $(CRYPTO_SRCDIR)/cipher_wrap.c \
              $(CRYPTO_SRCDIR)/cmac.c \
              $(CRYPTO_SRCDIR)/ccm.c \
              $(CRYPTO_SRCDIR)/sha256.c \
              $(CRYPTO_SRCDIR)/sha512.c \
              $(CRYPTO_SRCDIR)/../../../extras/md.c

ALL_SRCS   += $(SRCS_CRYPTO)

INCLUDES   += -I./mbedtls/tf-psa-crypto/core \
              -I./mbedtls/tf-psa-crypto/include \
              -I./mbedtls/tf-psa-crypto/drivers/builtin/include \
              -I./mbedtls/tf-psa-crypto/utilities \
              -I./mbedtls/tf-psa-crypto/drivers/builtin/src \
              -I.

# Linker flags
KERNEL_LDFLAGS  =

# Collect all obj filenames
OBJS            = $(ALL_SRCS:.c=.o)

TARGET          = ath9k.o

all: $(TARGET)

$(TARGET): $(OBJS)
	@echo "[AR] Linking Wi-Fi Library: $@"
	$(KERNEL_CC) -shared -Wl,-z,text -Wl,-z,now -nostartfiles -o $@ $(KERNEL_CFLAGS) $(KERNEL_LDFLAGS) $(OBJS) -lgcc

%.o: %.c
	@echo "[CC] $<"
	$(KERNEL_CC) $(KERNEL_CFLAGS) $(INCLUDES) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean

