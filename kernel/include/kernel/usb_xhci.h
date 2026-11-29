/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2026 (c)
 * 
 *    file: usb_xhci.h
 *    This file is part of LaylaOS.
 *
 *    LaylaOS is free software: you can redistribute it and/or modify
 *    it under the terms of the GNU General Public License as published by
 *    the Free Software Foundation, either version 3 of the License, or
 *    (at your option) any later version.
 *
 *    LaylaOS is distributed in the hope that it will be useful,
 *    but WITHOUT ANY WARRANTY; without even the implied warranty of
 *    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *    GNU General Public License for more details.
 *
 *    You should have received a copy of the GNU General Public License
 *    along with LaylaOS.  If not, see <http://www.gnu.org/licenses/>.
 */    

/**
 *  \file usb_xhci.h
 *
 *  eXtensible Host Controller Interface (xHCI) driver definitions.
 */

#ifndef KERNEL_USB_XHCI_H
#define KERNEL_USB_XHCI_H

#include <sys/types.h>
#include <kernel/mutex.h>

#define XHCI_MAX_TDBUF          32
#define XHCI_TDBUF_POOL_SIZE    ((512  * XHCI_MAX_TDBUF) + \
                                 (1024 * XHCI_MAX_TDBUF) + \
                                 (2048 * XHCI_MAX_TDBUF) + \
                                 (4096 * XHCI_MAX_TDBUF))

#define XHCI_MAX_SLOTS          255
#define XHCI_MAX_PORTS          256
#define XHCI_MAX_ENDPOINTS      32

#define XHCI_EVENT_SEGSZ        256
#define XHCI_EVENT_SEGCNT       1

#define XHCI_CMDRING_LAST       255
#define XHCI_TRANSRING_LAST     127

#define XHCI_HCCPARAMS1_CSZ(val)  (((val) >> 2) & 1)

// xHCI register offsets
#define XHCI_REG_HCCAP          0x00            /**< Host Controller Capabilities Registers */
#define XHCI_REG_HCOP           (xhci->caplen)  /**< Host Controller Operational Registers */
#define XHCI_REG_RUNTIME        (xhci->rtoff)   /**< Runtime Registers */

#define XHCI_REG_DOORBELL(i)    (xhci->dboff + (i * 4))   /**< Doorbell Registers */

// Capabilities Register offsets
#define xHCCAP_CAPLENGTH             0x00            /**< Capability Register length (RO) */
#define xHCCAP_HCIVERSION            0x02            /**< Interface version number (RO) */
#define xHCCAP_HCSPARAMS1            0x04            /**< Structural parameters 1 (RO) */
#define xHCCAP_HCSPARAMS2            0x08            /**< Structural parameters 2 (RO) */
#define xHCCAP_HCSPARAMS3            0x0C            /**< Structural parameters 3 (RO) */
#define xHCCAP_HCCPARAMS1            0x10            /**< Capability parameters 1 (RO) */
#define xHCCAP_DBOFF                 0x14            /**< Doorbell offset */
#define xHCCAP_RTSOFF                0x18            /**< Runtime register space offset */
#define xHCCAP_HCCPARAMS2            0x1C            /**< Capability parameters 2 */

// Operational Register offsets
#define xHCOP_USBCMD                 0x00            /**< USB command */
#define xHCOP_USBSTS                 0x04            /**< USB status */
#define xHCOP_PAGESIZE               0x08            /**< Page size */
#define xHCOP_DNCTRL                 0x14            /**< Device notification control */
#define xHCOP_CRCR                   0x18            /**< Command ring control */
#define xHCOP_DCBAAP                 0x30            /**< Device context base address array pointer */
#define xHCOP_CONFIG                 0x38            /**< Configure */

// Runtime Register offsets
// See Section 5.5, page 422
#define XHCI_REG_MFINDEX             (XHCI_REG_RUNTIME)
                                                     /**< Microframe index (RO) - 14 bits */
#define XHCI_REG_IMAN(i)             (XHCI_REG_RUNTIME + 0x20 + (32 * i))
                                                     /**< Interrupt management */
#define XHCI_REG_IMOD(i)             (XHCI_REG_RUNTIME + 0x24 + (32 * i))
                                                     /**< Interrupt moderation */
#define XHCI_REG_ERSTSZ(i)           (XHCI_REG_RUNTIME + 0x28 + (32 * i))
                                                     /**< Event ring segment table size */
#define XHCI_REG_ERSTBA_LO(i)        (XHCI_REG_RUNTIME + 0x30 + (32 * i))
                                                     /**< Event ring segment table base addr */
#define XHCI_REG_ERSTBA_HI(i)        (XHCI_REG_RUNTIME + 0x34 + (32 * i))
                                                     /**< Event ring segment table base addr */
#define XHCI_REG_ERDP_LO(i)          (XHCI_REG_RUNTIME + 0x38 + (32 * i))
                                                     /**< Event ring dequeue pointer */
#define XHCI_REG_ERDP_HI(i)          (XHCI_REG_RUNTIME + 0x3C + (32 * i))
                                                     /**< Event ring dequeue pointer */

// Port Status and Control (PORTSC) register offsets
// See Section 5.4.8, page 405
#define XHCOP_PORTSC(i)              (XHCI_REG_HCOP + 0x400 + (0x10 * (i)))
                                                    /**< Port status/control */

// PORTSC register bits
#define XHCI_PORTSC_CCS             (1 << 0)        /**< Current Connect Status (RO) */
#define XHCI_PORTSC_PED             (1 << 1)        /**< Port Enabled/Disabled (R/WC) */
#define XHCI_PORTSC_OCA             (1 << 3)        /**< Over-current Active (RO) */
#define XHCI_PORTSC_PR              (1 << 4)        /**< Port Reset (R/W) */
#define XHCI_PORTSC_PLS             (1 << 5)        /**< Port Link State (R/W) -- bits 8:5 */
#define XHCI_PORTSC_PP              (1 << 9)        /**< Port Power (R/W) */
#define XHCI_PORTSC_PSPEED          (1 << 10)       /**< Port Speed (RO) -- bits 13:10 */
#define XHCI_PORTSC_PIC             (1 << 14)       /**< Port Indicator Control (R/W) -- bits 15:14 */
#define XHCI_PORTSC_LWS             (1 << 16)       /**< Port Link State Write strobe (R/W) */
#define XHCI_PORTSC_CSC             (1 << 17)       /**< Connect Status Change (R/WC) */
#define XHCI_PORTSC_PEC             (1 << 18)       /**< Port Enabled/Disabled Change (R/WC) */
#define XHCI_PORTSC_WRC             (1 << 19)       /**< Warm Port Reset Change (R/WC) */
#define XHCI_PORTSC_OCC             (1 << 20)       /**< Over-current Change (R/WC) */
#define XHCI_PORTSC_PRC             (1 << 21)       /**< Port Reset Change (R/WC) */
#define XHCI_PORTSC_PLC             (1 << 22)       /**< Port Link State Change (R/WC) */
#define XHCI_PORTSC_CEC             (1 << 23)       /**< Port Config Error Change (R/WC) */
#define XHCI_PORTSC_CAS             (1 << 24)       /**< Cold Attach Status (RO) */
#define XHCI_PORTSC_WCE             (1 << 25)       /**< Wake on Connect Enable (R/W) */
#define XHCI_PORTSC_WDE             (1 << 26)       /**< Wake on Disconnect Enable (R/W) */
#define XHCI_PORTSC_WOE             (1 << 27)       /**< Wake on Over-current Enable (R/W) */
#define XHCI_PORTSC_DR              (1 << 30)       /**< Device Removable (RO) */
#define XHCI_PORTSC_WPR             (1 << 31)       /**< Warm Port Reset (R/W) */

// Status register bits
#define XCHI_USBSTS_HCH             (1 << 0)        /**< HC Halted (RO) */
#define XCHI_USBSTS_HSE             (1 << 2)        /**< Host System Error (R/WC) */
#define XCHI_USBSTS_EINT            (1 << 3)        /**< Event Interrupt (R/WC) */
#define XCHI_USBSTS_PCD             (1 << 4)        /**< Port Change Detect (R/WC) */
#define XCHI_USBSTS_SSS             (1 << 8)        /**< Save State Status (RO) */
#define XCHI_USBSTS_RSS             (1 << 9)        /**< Restore State Status (RO) */
#define XCHI_USBSTS_SRE             (1 << 10)       /**< Save/Restore Error (R/WC) */
#define XCHI_USBSTS_CNR             (1 << 11)       /**< Controller Not Ready (RO) */
#define XCHI_USBSTS_HCE             (1 << 12)       /**< Host Controller Error (RO) */
#define XCHI_USBSTS_INTMASK         (0x041C)        /**< Interrupt bit mask */

/*
 * TRB (Transfer Request Block) types.
 * See Table 6-91, page 511.
 */
#define TRB_TYPE_NORMAL             1
#define TRB_TYPE_SETUP              2
#define TRB_TYPE_DATA               3
#define TRB_TYPE_STATUS             4
#define TRB_TYPE_ISOCH              5
#define TRB_TYPE_LINK               6
#define TRB_TYPE_EVENT_DATA         7
#define TRB_TYPE_NOOP               8
#define TRB_TYPE_ENABLE_SLOT        9
#define TRB_TYPE_DISABLE_SLOT       10
#define TRB_TYPE_ADDRESS_DEV        11
#define TRB_TYPE_CONFIG_ENDPOINT    12
#define TRB_TYPE_EVAL_CONTEXT       13
#define TRB_TYPE_RESET_ENDPOINT     14
#define TRB_TYPE_STOP_ENDPOINT      15
#define TRB_TYPE_SET_TR_DQ          16
#define TRB_TYPE_RESET_DEV          17
#define TRB_TYPE_FORCE_EVENT        18
#define TRB_TYPE_NEG_BANDWIDTH      19
#define TRB_TYPE_SET_LATTOL_VAL     20
#define TRB_TYPE_GET_PORT_BANDWIDTH 21
#define TRB_TYPE_FORCE_HDR          22
#define TRB_TYPE_NOOP_CMD           23
#define TRB_TYPE_GET_EXTPROP        24
#define TRB_TYPE_SET_EXTPROP        25
#define TRB_TYPE_TRANSFER           32
#define TRB_TYPE_CMD_COMPLETION     33
#define TRB_TYPE_PORT_STSCHG        34
#define TRB_TYPE_BANDWIDTH_REQ      35
#define TRB_TYPE_DOORBELL           36
#define TRB_TYPE_HOST_CONTROLLER    37
#define TRB_TYPE_DEV_NOTIFICATION   38
#define TRB_TYPE_MFINDEX_WRAP       39


/*
 * Slot Context data struct.
 * Defines info that applies to the whole device (See Section 6.2.2, page 444).
 */
struct xhci_slot_context_t
{
    // DWORD 1
    volatile uint32_t routestr      : 20;
    volatile uint32_t speed         : 4;
    volatile uint32_t res1          : 1;
    volatile uint32_t mtt           : 1;
    volatile uint32_t hub           : 1;
    volatile uint32_t ctxt_entries  : 5;

    // DWORD 2
    volatile uint16_t max_exit_latency;
    volatile uint8_t roothub_port;
    volatile uint8_t ports;

    // DWORD 3
    volatile uint8_t tt_hub_slotid;
    volatile uint8_t tt_port;
    volatile uint16_t ttt           : 2;
    volatile uint16_t res2          : 4;
    volatile uint16_t inttarget     : 10;

    // DWORD 4
    volatile uint32_t devaddr       : 8;
    volatile uint32_t res3          : 19;
    volatile uint32_t state         : 5;

    // DWORD 5-8
    volatile uint32_t res4[4];
} __attribute__((packed));

/*
 * Endpoint Context data struct.
 * Defines info that applies to a specific endpoint (See Section 6.2.3, page 449).
 */
struct xhci_endpoint_context_t
{
    // DWORD 1
    volatile uint32_t state         : 3;
    volatile uint32_t res1          : 5;
    volatile uint32_t mult          : 2;
    volatile uint32_t maxpstreams   : 5;
    volatile uint32_t lsa           : 1;
    volatile uint32_t interval      : 8;
    volatile uint32_t res2          : 8;

    // DWORD 2
    volatile uint32_t res3          : 1;
    volatile uint32_t errcnt        : 2;
    volatile uint32_t type          : 3;
    volatile uint32_t res4          : 1;
    volatile uint32_t hid           : 1;
    volatile uint32_t maxburstsz    : 8;
    volatile uint32_t maxpktsz      : 16;

    // DWORD 3
    /*
    volatile uint32_t dcs           : 1;
    volatile uint32_t res5          : 3;
    volatile uint32_t trdeqlo       : 28;
    */
    volatile uint32_t dword3;

    // DWORD 4
    volatile uint32_t trdeqhi;

    // DWORD 5
    volatile uint32_t avgtrblen     : 16;
    volatile uint32_t maxesit       : 16;

    // DWORD 6-8
    volatile uint32_t res6[3];
} __attribute__((packed));

/*
 * Device Context data struct.
 * Has 1 Slot Context and up to 31 Endpoint Contexts (See Section 6.2.1, page 442).
 */
struct xhci_dev_context_t
{
    struct xhci_slot_context_t slot;
    struct xhci_endpoint_context_t endpoint[XHCI_MAX_ENDPOINTS - 1];
} __attribute__((packed));

/*
 * Input Context data struct.
 * Defines which Device Context structs are affected by a command, and the
 * operations to be performed on those contexts (See Section 6.2.5.1, page 461).
 */
struct xhci_inputctrl_context_t
{
    // DWORD 1
    volatile uint32_t D;        /**< Drop Context flags. D0 and D1 are reserved */

    // DWORD 2
    volatile uint32_t A;        /**< Add Context flags */

    // DWORD 3-7
    volatile uint32_t res1[5];

    // DWORD 8
    volatile uint32_t configval     : 8;
    volatile uint32_t interface     : 8;
    volatile uint32_t altsetting    : 8;
    volatile uint32_t res2          : 8;
} __attribute__((packed));

/*
 * Input Context data struct.
 * Has 1 Input Control Context and 1 Device Context (See Section 6.2.5, page 459).
 */
struct xhci_input_context_t
{
    struct xhci_inputctrl_context_t ctrl;
    struct xhci_dev_context_t dev;
} __attribute__((packed));


/*
 * Generic TRB (Transfer Request Block).
 * See Section 3.2.7, page 64.
 */
struct xhci_trb_t
{
    // DWORD 1
    uint32_t param1;

    // DWORD 2
    uint32_t param2;

    // DWORD 3
    uint32_t status;

    // DWORD 4
    uint32_t ctrl;
} __attribute__((packed));

#if 0
/*
 * Normal TRB (Transfer Request Block).
 * See Section 6.4.1.1, page 465.
 */
struct xhci_trb_normal_t
{
    // DWORD 1
    uint32_t buflo;                         /**< Data buffer pointer lo */

    // DWORD 2
    uint32_t bufhi;                         /**< Data buffer pointer hi */

    // DWORD 3
    uint32_t translen               : 17;   /**< TRB transfer length */
    uint32_t tdsz                   : 5;    /**< TD size */
    uint32_t inttarget              : 10;   /**< Interrupt target */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t ent                    : 1;    /**< Evaluate next TRB */
    uint32_t isp                    : 1;    /**< Interrupt on Short Packet */
    uint32_t ns                     : 1;    /**< No snoop */
    uint32_t ch                     : 1;    /**< Chain bit */
    uint32_t ioc                    : 1;    /**< Interrupt on completion */
    uint32_t idt                    : 1;    /**< Immediate data */
    uint32_t res1                   : 2;    /**< Reserved */
    uint32_t bei                    : 1;    /**< Bloc event interrupt */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t res2                   : 16;   /**< Reserved */
} __attribute__((packed));

/*
 * Link TRB (Transfer Request Block).
 * See Section 6.4.4.1, page 503.
 */
struct xhci_trb_link_t
{
    // DWORD 1
    uint32_t ringseglo;                     /**< Ring segment pointer lo (bits 4:0 reserved) */

    // DWORD 2
    uint32_t ringseghi;                     /**< Ring segment pointer hi */

    // DWORD 3
    uint32_t res1                   : 22;   /**< Reserved */
    uint32_t inttarget              : 10;   /**< Interrupt target */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t tc                     : 1;    /**< Toggle cycle */
    uint32_t res2                   : 2;    /**< Reserved */
    uint32_t ch                     : 1;    /**< Chain bit */
    uint32_t ioc                    : 1;    /**< Interrupt on completion */
    uint32_t res3                   : 4;    /**< Reserved */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t res4                   : 16;   /**< Reserved */
} __attribute__((packed));

/*
 * Event TRB (Transfer Request Block).
 * See Section 6.4.2, page 477.
 */
struct xhci_trb_event_t
{
    // DWORD 1
    uint32_t ptrlo;                         /**< Phys memory pointer lo */

    // DWORD 2
    uint32_t ptrhi;                         /**< Phys memory pointer hi */

    // DWORD 3
    uint32_t tlen                   : 24;   /**< Transfer length (for Transfer Events) */
    uint32_t ccode                  : 8;    /**< Completion code */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t res1                   : 1;    /**< Reserved */
    uint32_t ed                     : 1;    /**< Event data (for Transfer Events) */
    uint32_t res2                   : 7;    /**< Reserved */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t id                     : 8;    /**< Endpoint id (for Transfer Events)
                                                 Virt func id (for Command Completion
                                                               and Doorbell Events) */
    uint32_t slot                   : 8;    /**< Slot id */
} __attribute__((packed));

/*
 * Setup Stage TRB (Transfer Request Block).
 * See Section 6.4.1.2.1, page 468.
 */
struct xhci_trb_setup_t
{
    // DWORD 1
    uint32_t reqtype                : 8;    /**< Request Type */
    uint32_t req                    : 8;    /**< Request */
    uint32_t val                    : 16;   /**< Value */

    // DWORD 2
    uint32_t index                  : 16;   /**< Index */
    uint32_t len                    : 16;   /**< Length */

    // DWORD 3
    uint32_t tlen                   : 17;   /**< Transfer length */
    uint32_t res1                   : 5;    /**< Reserved */
    uint32_t inttarget              : 10;   /**< Interrupt target */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t res2                   : 4;    /**< Reserved */
    uint32_t ioc                    : 1;    /**< Interrupt on completion */
    uint32_t idt                    : 1;    /**< Immediate data */
    uint32_t res3                   : 3;    /**< Reserved */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t trt                    : 2;    /**< Transfer type */
    uint32_t res4                   : 14;   /**< Reserved */
} __attribute__((packed));

/*
 * Data Stage TRB (Transfer Request Block).
 * See Section 6.4.1.2.2, page 469.
 */
struct xhci_trb_data_t
{
    // DWORD 1
    uint32_t buflo;                         /**< Data buffer pointer lo */

    // DWORD 2
    uint32_t bufhi;                         /**< Data buffer pointer hi */

    // DWORD 3
    uint32_t tlen                   : 17;   /**< Transfer length */
    uint32_t tdsz                   : 5;    /**< TD size */
    uint32_t inttarget              : 10;   /**< Interrupt target */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t ent                    : 1;    /**< Evaluate next TRB */
    uint32_t isp                    : 1;    /**< Interrupt on Short Packet */
    uint32_t ns                     : 1;    /**< No snoop */
    uint32_t ch                     : 1;    /**< Chain bit */
    uint32_t ioc                    : 1;    /**< Interrupt on completion */
    uint32_t idt                    : 1;    /**< Immediate data */
    uint32_t res1                   : 3;    /**< Reserved */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t dir                    : 1;    /**< Direction 0=OUT, 1=IN */
    uint32_t res2                   : 15;   /**< Reserved */
} __attribute__((packed));

/*
 * Address Device Command TRB (Transfer Request Block).
 * See Section 6.4.3.4, page 490.
 */
struct xhci_trb_cmd_addrdev_t
{
    // DWORD 1
    uint32_t ptrlo;                     /**< Input context pointer lo */

    // DWORD 2
    uint32_t ptrhi;                     /**< Input context pointer hi */

    // DWORD 3
    uint32_t res1;                      /**< Reserved */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t res2                   : 8;    /**< Reserved */
    uint32_t bsr                    : 1;    /**< Block Set Address Request
                                                 0 = generate USB SET_ADDRESS request */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t res3                   : 8;    /**< Reserved */
    uint32_t slot                   : 8;    /**< Slot id */
} __attribute__((packed));

/*
 * Reset Endpoint Command TRB (Transfer Request Block).
 * See Section 6.4.3.7, page 492.
 */
struct xhci_trb_cmd_resetendpoint_t
{
    // DWORD 1
    uint32_t res1;                      /**< Reserved */

    // DWORD 2
    uint32_t res2;                      /**< Reserved */

    // DWORD 3
    uint32_t res3;                      /**< Reserved */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t res4                   : 8;    /**< Reserved */
    uint32_t tsp                    : 1;    /**< Transfer state preserve */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t endpoint               : 5;    /**< Endpoint id */
    uint32_t res5                   : 3;    /**< Reserved */
    uint32_t slot                   : 8;    /**< Slot id */
} __attribute__((packed));

/*
 * Set TR Dequeue Pointer Command TRB (Transfer Request Block).
 * See Section 6.4.3.9, page 494.
 */
struct xhci_trb_cmd_setdqptr_t
{
    // DWORD 1
    uint32_t ptrlo;                         /**< New dequeue pointer lo */

    // DWORD 2
    uint32_t ptrhi;                         /**< New dequeue pointer hi */

    // DWORD 3
    uint32_t res1                   : 16;   /**< Reserved */
    uint32_t streamid               : 16;   /**< Stream id */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t res2                   : 9;    /**< Reserved */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t endpoint               : 5;    /**< Endpoint id */
    uint32_t res3                   : 3;    /**< Reserved */
    uint32_t slot                   : 8;    /**< Slot id */
} __attribute__((packed));

/*
 * Evaluate Context Command TRB (Transfer Request Block).
 * See Section 6.4.3.6, page 492.
 */
struct xhci_trb_cmd_evalctxt_t
{
    // DWORD 1
    uint32_t ptrlo;                         /**< Input context pointer lo */

    // DWORD 2
    uint32_t ptrhi;                         /**< Input context pointer hi */

    // DWORD 3
    uint32_t res1;                          /**< Reserved */

    // DWORD 4
    uint32_t cycle                  : 1;    /**< Cycle bit */
    uint32_t res2                   : 8;    /**< Reserved */
    uint32_t bsr                    : 1;    /**< Block Set Address Request
                                                 0 = generate USB SET_ADDRESS request */
    uint32_t type                   : 6;    /**< TRB type */
    uint32_t res3                   : 8;    /**< Reserved */
    uint32_t slot                   : 8;    /**< Slot id */
} __attribute__((packed));
#endif


/*
 * Event Ring Segment Table Entry.
 * See Section 6.5, page 514.
 */
struct xhci_ringseg_tab_ent_t
{
    // DWORD 1
    uint32_t baselo;                    /**< Ring segment base address lo (bits 5:0 reserved) */

    // DWORD 2
    uint32_t basehi;                    /**< Ring segment base address hi */

    // DWORD 3
    uint32_t sz;                        /**< Ring segment size */

    // DWORD 4
    uint32_t res;                       /**< Reserved */
} __attribute__((packed));


/*
 * Device Context Base Address Array.
 * Used to associate device slot with its respective Device Context data struct.
 * See Section 6.1, page 440.
 */
struct xhci_dcbaa_t
{
    volatile uint64_t scratchpad_bufarr_base;
    volatile uint64_t devcontext[XHCI_MAX_SLOTS];
} __attribute__((packed));


struct xhci_transaction_t
{
    volatile struct xhci_trb_t *td;     /**< TD virtual address */
    void *tdbuf;                        /**< TD buffer virtual address */
    void *inbuf;                        /**< incoming buffer (maybe NULL) */
    size_t inlen;                       /**< size of inbuf */
};

struct xhci_endpoint_t
{
    uint8_t state;
    volatile uint8_t terr;
    volatile uint8_t tpending;
    volatile uint8_t transring_pcs;        /**< Producer cycle state */

    struct selinfo select_channel;
    volatile struct xhci_trb_t *enqptr;
    volatile struct xhci_trb_t *deqptr;
    volatile struct xhci_trb_t *ringbase;
    uintptr_t ringbase_phys;
};

struct xhci_slot_t
{
    struct xhci_endpoint_t endpoint[XHCI_MAX_ENDPOINTS];
    uint8_t state;
};

struct xhci_port_t
{
#define XHCI_PORT_FLAG_CONNECTED        0x01
#define XHCI_PORT_FLAG_ENABLED          0x02
    volatile int flags;              /**< port flags */

    unsigned int port;               /**< port number */
    volatile struct xhci_dev_t *xhci;/**< back pointer to xHCI device */
    volatile struct usb_dev_t *usb;  /**< if non-NULL, pointer to the USB device
                                          currently connected on this port */
};

struct slot_for_port_t
{
    volatile struct xhci_trb_t *cmd;
    volatile unsigned int slot;
};

#define XHCI_DEFERRED_EVENT_QUEUE_SIZE  64

struct xhci_deferred_event_t
{
    uint32_t dword1;
    uint32_t dword2;
    uint32_t dword3;
    uint32_t dword4;
};

struct xhci_event_queue_t
{
    struct xhci_deferred_event_t events[XHCI_DEFERRED_EVENT_QUEUE_SIZE];
    volatile uint32_t head;
    volatile uint32_t tail;
    struct kernel_mutex_t queue_lock; 
};

#define XHCI_ENUM_QUEUE_SIZE            32

struct xhci_enum_job_t
{
    uint8_t port_index;
    uint8_t speed;
};

struct xhci_enum_queue_t
{
    struct xhci_enum_job_t jobs[XHCI_ENUM_QUEUE_SIZE];
    volatile uint32_t head;
    volatile uint32_t tail;
    struct kernel_mutex_t queue_lock; 
};

struct xhci_dev_t
{
#define XHCI_FLAG_RUN                   0x01
#define XHCI_FLAG_PORTENABLED           0x02
    volatile int flags; /**< device flags */
    uint32_t caplen;    /**< capabilities register length */
    uint32_t rtoff;     /**< runtime registers offset */
    uint32_t dboff;     /**< doorbell registers offset */

    dev_t devid;        /**< device id */
    int mmio;           /**< device uses memory-mapped I/O (MMIO) */

    uintptr_t iobase,   /**< I/O space base address */
              iosize;   /**< I/O space size */

    uintptr_t tdbufpool;        /**< TD buffer pool */
    uintptr_t tdbufpool_phys;   /**< TD buffer pool physical address */

    uint8_t tdbuf_used[4][XHCI_MAX_TDBUF]; /**< TD buffer use bitmap */

    volatile uint32_t addr_bitmap[MAX_DEV_PER_HC / 32];
                                /**< bitmap of used addresses on this bus */

    volatile uint32_t active_enum_jobs;     /**< pending device configurations */

    struct pci_dev_t *pci;      /**< back pointer to PCI device */
    struct xhci_dev_t *next;    /**< next xHCI device */

    // ports
    uint8_t port_count; /**< number of root ports */
    uint8_t contextsz;
    volatile struct xhci_port_t *ports;  /**< root ports */
    volatile struct slot_for_port_t slot_for_port[XHCI_MAX_PORTS];

    // device and input contexts
    uintptr_t dcbaa_phys;
    volatile struct xhci_dcbaa_t *dcbaa;

    uintptr_t devcontext_phys[XHCI_MAX_SLOTS];
    volatile struct xhci_dev_context_t *devcontext[XHCI_MAX_SLOTS];

    uintptr_t inputcontext_phys[XHCI_MAX_SLOTS];
    volatile struct xhci_input_context_t *inputcontext[XHCI_MAX_SLOTS];

    // slots
    unsigned int slot_count; /**< number of root slots */
    volatile struct xhci_slot_t slots[XHCI_MAX_SLOTS];

    // transfer rings
    volatile struct xhci_trb_t *trb[XHCI_MAX_SLOTS][XHCI_MAX_ENDPOINTS];

    // command ring
    uintptr_t cmdring_base_phys;
    volatile struct xhci_trb_t *cmdring_base;
    volatile struct xhci_trb_t *cmdring_enqptr;
    volatile struct kernel_mutex_t cmdring_lock;
    volatile uint32_t cmdpending;

    volatile uint8_t cmdring_pcs;        /**< Producer cycle state */

    // event ring
    uintptr_t evring_base_phys;
    volatile struct xhci_trb_t *evring_base;
    volatile struct xhci_trb_t *evring_deqptr;

    volatile uint8_t evring_ccs;         /**< Consumer cycle state */

    struct xhci_event_queue_t deferred_queue;
    struct xhci_enum_queue_t enum_queue;

    volatile struct task_t *bh_task, *enum_task;
};


/****************************
 * Function prototypes
 ****************************/

int xhci_install(struct pci_dev_t *pci, struct pci_bar_t *bar);
struct usb_dev_t *xhci_get_dev_struct(struct pci_dev_t *bus, uint8_t num);
void xhci_wait_for_enum_complete(void);

#endif      /* KERNEL_USB_XHCI_H */
