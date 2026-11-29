/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2026 (c)
 * 
 *    file: usb_xhci.c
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
 *  \file usb_xhci.c
 *
 *  The Universal Serial Bus (USB) driver code is split into several files:
 *    - usb.c       => main entry point and general functions
 *    - usb_msd.c   => functions to handle Mass Storage Devices (MSD)
 *    - usb_hid.c   => functions to handle Human Interaction Devices (HID)
 *    - usb_hub.c   => functions to handle USB hubs
 *    - usb_ioctl.c => functions to handle ioctl() calls
 *    - usb_ohci.c  => OHCI layer
 *    - usb_uhci.c  => UHCI layer
 *    - usb_ehci.c  => EHCI layer
 *    - usb_xhci.c  => XHCI layer
 */

//#define __DEBUG

#include <errno.h>
#include <kernel/pci.h>
#include <kernel/pciio.h>
#include <kernel/asm.h>
#include <kernel/usb.h>
#include <kernel/usb_xhci.h>
#include <kernel/pic.h>
#include <gui/vbe.h>
#include <mm/kheap.h>
#include <mm/mmap.h>


static volatile struct xhci_dev_t *first_xhci = NULL;
static struct usb_ops_t xhci_ops;
//static volatile struct task_t *xhci_bh_task = NULL;
//static volatile struct task_t *xhci_enum_task = NULL;

static size_t bufsz[] = { 512, 1024, 2048, 4096 };
static size_t bufoff[] = { 512  * XHCI_MAX_TDBUF, 
                           1024 * XHCI_MAX_TDBUF,
                           2048 * XHCI_MAX_TDBUF,
                           4096 * XHCI_MAX_TDBUF };

#define BUFSZ_COUNT     (sizeof(bufsz) / sizeof(bufsz[0]))

int xhci_intr(struct regs *r, void *arg);
static int xhci_setup_device(volatile struct xhci_dev_t *xhci, unsigned int port, uint8_t speed);
static void cmd_address_device(volatile struct xhci_dev_t *xhci, unsigned int slot, int bsr);
static void reset_slot(volatile struct xhci_dev_t *xhci, unsigned int slot);
void xhci_bottom_half_worker(void *arg);
static void xhci_enum_worker(void *arg);


struct usb_dev_t *xhci_get_dev_struct(struct pci_dev_t *bus, uint8_t num)
{
    volatile struct xhci_dev_t *xhci = first_xhci;

    if(!bus || num < 1)
    {
        return NULL;
    }

    while(xhci)
    {
        if(xhci->pci == bus)
        {
            if(num > xhci->port_count)
            {
                return NULL;
            }

            return (struct usb_dev_t *)(xhci->ports[num - 1].usb);
        }

        xhci = xhci->next;
    }

    return NULL;
}


static unsigned int xhci_get_next_addr(void *__xhci)
{
    struct xhci_dev_t *xhci = __xhci;
    volatile unsigned int i, j;

    for(i = 0; i < (MAX_DEV_PER_HC / 32); i++)
    {
        for(j = 0; j < 32; j++)
        {
            if(!(xhci->addr_bitmap[i] & (1 << j)))
            {
                xhci->addr_bitmap[i] |= (1 << j);
                return (i * 32) + j;
            }
        }
    }

    return 0;
}


static void xhci_free_addr(void *__xhci, unsigned int i)
{
    struct xhci_dev_t *xhci = __xhci;

    if(i < 1 || i >= MAX_DEV_PER_HC)
    {
        return;
    }

    xhci->addr_bitmap[i / 32] &= ~(1 << (i % 32));
}


static void free_tdbuf(struct xhci_dev_t *xhci, uintptr_t tdbuf)
{
    uintptr_t off = tdbuf - xhci->tdbufpool;
    volatile size_t i, j;

    for(j = 0; j < BUFSZ_COUNT; j++)
    {
        if(off < bufoff[j])
        {
            i = off / bufsz[j];
            __sync_bool_compare_and_swap(&xhci->tdbuf_used[j][i], 1, 0);
            return;
        }

        off -= bufoff[j];
    }
}


static uintptr_t alloc_tdbuf(struct xhci_dev_t *xhci, size_t wanted, uintptr_t *tdbufphys)
{
    volatile size_t i, j;
    size_t presize = 0;

    *tdbufphys = 0;

    for(j = 0; j < BUFSZ_COUNT; j++)
    {
        //printk("alloc_tdbuf: j %lu, wanted %lu, bufsz %lu\n", j, wanted, bufsz[j]);

        if(wanted <= bufsz[j])
        {
            break;
        }

        presize += bufoff[j];
    }

    if(j == BUFSZ_COUNT)
    {
        /*
         * TODO: handle larger buffer sizes
         */
        kpanic("xhci: TD buffer length > 4096\n");
    }

    for(i = 0; i < XHCI_MAX_TDBUF; i++)
    {
        if(__sync_bool_compare_and_swap(&xhci->tdbuf_used[j][i], 0, 1))
        {
            uintptr_t v = xhci->tdbufpool + presize + (i * bufsz[j]);

            *tdbufphys = xhci->tdbufpool_phys + presize + (i * bufsz[j]);
            A_memset((void *)v, 0, bufsz[j]);

            return v;
        }
    }

    printk("%s: failed to alloc TD buffer\n", "xhci");

    return 0;
}


static uint8_t calc_dci(volatile struct usb_endpoint_t *endpoint)
{
    switch(endpoint->direction)
    {
        case USB_ENDPOINT_BI:
        case USB_ENDPOINT_IN:
            return (endpoint->addr * 2) + 1;

        case USB_ENDPOINT_OUT:
            return (endpoint->addr * 2) + 0;

        default:
            return 0;
    }
}


static void wait_on_doorbell(volatile struct xhci_dev_t *xhci)
{
    volatile int timeout = 1000000;
    volatile uint32_t cmdpending;

    cmdpending = __atomic_load_n(&(xhci->cmdpending), __ATOMIC_SEQ_CST);

    while((cmdpending > 0) && timeout--)
    {
        __asm__ __volatile__("pause" ::: "memory");
        //tick_delay(1);
        cmdpending = __atomic_load_n(&(xhci->cmdpending), __ATOMIC_SEQ_CST);
    }

    if(timeout <= 0)
    {
        printk("%s: doorbell timeout (pending cmds %d)\n", "xhci", xhci->cmdpending);
    }

    __atomic_store_n(&(xhci->cmdpending), 0, __ATOMIC_SEQ_CST);
}


static void xhci_set_cmdenqptr(volatile struct xhci_dev_t *xhci)
{
    xhci->cmdring_enqptr->param1 = 0;
    xhci->cmdring_enqptr->param2 = 0;
    xhci->cmdring_enqptr->status = 0;
    xhci->cmdring_enqptr->ctrl = 0;
}


static volatile 
struct xhci_trb_t *xhci_send_cmd_to_host(volatile struct xhci_dev_t *xhci, 
                                         uint32_t param1, uint32_t param2,
                                         uint32_t status, uint32_t ctrl)
{
    volatile struct xhci_trb_t *res = xhci->cmdring_enqptr;

    ctrl &= ~1;
    ctrl |= xhci->cmdring_pcs;

    res->param1 = param1;
    res->param2 = param2;
    res->status = status;
    res->ctrl = ctrl;

    xhci->cmdring_enqptr++;
    __sync_add_and_fetch(&(xhci->cmdpending), 1);

    // end of command ring
    if(xhci->cmdring_enqptr == &xhci->cmdring_base[XHCI_CMDRING_LAST])
    {
        xhci->cmdring_enqptr->ctrl &= ~0x01;
        xhci->cmdring_enqptr->ctrl |= xhci->cmdring_pcs;
        xhci->cmdring_pcs = !xhci->cmdring_pcs;
        xhci->cmdring_enqptr = xhci->cmdring_base;
    }

    xhci_set_cmdenqptr(xhci);

    return res;
}


static volatile
struct xhci_trb_t *xhci_send_trans_to_host(struct xhci_dev_t *xhci, 
                                           uint32_t param1, uint32_t param2,
                                           uint32_t status, uint32_t ctrl,
                                           unsigned int slot, uint8_t dci)
{
    volatile struct xhci_endpoint_t *ep = &(xhci->slots[slot - 1].endpoint[dci - 1]);
    volatile struct xhci_trb_t *res = ep->enqptr;

    ctrl &= ~1;
    ctrl |= ep->transring_pcs;

    res->param1 = param1;
    res->param2 = param2;
    res->status = status;
    res->ctrl = ctrl;

    ep->enqptr++;

    // end of transfer ring
    if(ep->enqptr == &ep->enqptr[XHCI_TRANSRING_LAST])
    {
        ep->enqptr->ctrl &= ~0x01;
        ep->enqptr->ctrl |= ep->transring_pcs;
        ep->transring_pcs = !ep->transring_pcs;
        ep->enqptr = ep->ringbase;
    }

    return res;
}


static void xhci_setup_transfer(struct usb_transfer_t *transfer)
{
    transfer->data = 0;
}


static void xhci_delete_transfer(struct usb_transfer_t *transfer)
{
    UNUSED(transfer);
}


static void xhci_schedule_transfer(struct usb_transfer_t *transfer)
{
    struct usb_dev_t *usb = transfer->dev;
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)usb->priv;
    unsigned int slot = xhci->slot_for_port[usb->port - 1].slot;
    uint8_t dci = calc_dci(transfer->endpoint);
    //printk("xhci_schedule_transfer: slot %d, port %d\n", slot, usb->port);

    if(transfer->data == (void *)(uintptr_t)5)     // SET_ADDRESS
    {
        return;
    }

    if(slot == 0 || slot == 0xFF)
    {
        transfer->success = 0;
        return;
    }

    // get interrupt from last transaction
    if(transfer->trans_tail)
    {
        volatile struct usb_transaction_t *last = transfer->trans_tail;
        struct xhci_transaction_t *xt2 = last->data;

        // only append a STATUS stage TRB if it is a default control endpoint
        if((dci == 1) && (last == transfer->trans_head))
        {
            uint32_t status_ctrl = (TRB_TYPE_STATUS << 10) | (1 << 16);

            kernel_mutex_lock(&(xhci->cmdring_lock));
            xt2->td = xhci_send_trans_to_host(xhci, 0, 0, 0, status_ctrl, slot, dci);
            xt2->td->ctrl |= (1 << 5);       // IOC
            kernel_mutex_unlock(&(xhci->cmdring_lock));
        }
        else if(xt2 && xt2->td)
        {
            volatile struct xhci_trb_t *td = xt2->td;
            td->ctrl |= (1 << 5);       // IOC
        }
    }

    volatile struct xhci_endpoint_t *ep = &(xhci->slots[slot - 1].endpoint[dci - 1]);

    __atomic_store_n(&(ep->tpending), 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&(ep->terr), 0, __ATOMIC_SEQ_CST);
    ep->enqptr->param1 = 0;
    ep->enqptr->param2 = 0;
    ep->enqptr->status = 0;
    ep->enqptr->ctrl = !ep->transring_pcs;

    pcidev_outl(xhci, XHCI_REG_DOORBELL(slot), dci);
}


static int xhci_poll_transfer(struct usb_transfer_t *transfer)
{
    struct usb_dev_t *usb = transfer->dev;
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)usb->priv;
    unsigned int slot = xhci->slot_for_port[usb->port - 1].slot;
    uint8_t dci = calc_dci(transfer->endpoint);
    volatile struct xhci_endpoint_t *ep = &(xhci->slots[slot - 1].endpoint[dci - 1]);
    volatile struct usb_transaction_t *usbtrans;

    if(__atomic_load_n(&(ep->tpending), __ATOMIC_SEQ_CST) == 1)
    {
        //printk("xhci_poll_transfer: pending %d\n", ep->tpending);
        return 0;
    }

    // Success (1), Short Packet (13), and Event Ring Full (21) are valid states
    if(ep->terr == 1 || ep->terr == 13 || ep->terr == 21)
    {
        transfer->success = 1;

        for(usbtrans = transfer->trans_head; usbtrans != NULL; usbtrans = usbtrans->next)
        {
            struct xhci_transaction_t *xt = usbtrans->data;

            if(xt && xt->inbuf && xt->inlen)
            {
                A_memcpy(xt->inbuf, xt->tdbuf, xt->inlen);
            }
        }
    }
    else
    {
        transfer->success = 0;
        printk("xhci: interrupt transfer error code 0x%x on DCI %d\n", ep->terr, dci);
        return 0;
    }

    // re-schedule
    for(usbtrans = transfer->trans_head; usbtrans != NULL; usbtrans = usbtrans->next)
    {
        struct xhci_transaction_t *xt = usbtrans->data;
        uint32_t status = xt->inlen | (usbtrans->remaining_transactions << 17);

        // set ISP (Interrupt on Short Packet)
        uint32_t ctrl = (1 << 2) | (TRB_TYPE_NORMAL << 10); 
        uintptr_t tdphys = 0;

        // get interrupt from last transaction
        if(usbtrans == transfer->trans_tail)
        {
            ctrl |= (1 << 5);       // IOC
        }

        A_memset(xt->tdbuf, 0, xt->inlen);
        tdphys = (uintptr_t)xt->tdbuf - xhci->tdbufpool + xhci->tdbufpool_phys;

        kernel_mutex_lock(&(xhci->cmdring_lock));

        xt->td = xhci_send_trans_to_host(xhci,
                                         (uint32_t)(tdphys & 0xFFFFFFFF),
                                         (uint32_t)((tdphys >> 32) & 0xFFFFFFFF),
                                         status,
                                         ctrl,
                                         slot, dci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));
    }

    __atomic_store_n(&(ep->tpending), 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&(ep->terr), 0, __ATOMIC_SEQ_CST);
    ep->enqptr->param1 = 0;
    ep->enqptr->param2 = 0;
    ep->enqptr->status = 0;
    ep->enqptr->ctrl = !ep->transring_pcs;
    pcidev_outl(xhci, XHCI_REG_DOORBELL(slot), dci);

    //printk("xhci_poll_transfer: requeued\n");

    return transfer->success;
}


static void xhci_wait_transfer(struct usb_transfer_t *transfer)
{
    volatile struct usb_transaction_t *usbtrans;
    struct usb_dev_t *usb = transfer->dev;
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)usb->priv;
    unsigned int slot = xhci->slot_for_port[usb->port - 1].slot;
    uint8_t dci = calc_dci(transfer->endpoint);
    volatile struct xhci_endpoint_t *ep = &(xhci->slots[slot - 1].endpoint[dci - 1]);
    volatile int timeout = 550000000;
    //printk("xhci_wait_transfer: slot %d, port %d, dci %d\n", slot, usb->port, dci);
    //screen_refresh(NULL);

    if(transfer->endpoint->type == USB_ENDPOINT_INTERRUPT)
    {
        return;
    }

    if(transfer->data == (void *)(uintptr_t)5)     // SET_ADDRESS
    {
        return;
    }

    if(slot == 0 || slot == 0xFF)
    {
        transfer->success = 0;
        return;
    }

    // check results
    transfer->success = 1;

    while(timeout--)
    {
        if(__atomic_load_n(&ep->tpending, __ATOMIC_SEQ_CST) > 0)
        {
            set_task_waking_signal(this_core->cur_task, 0);
            __sync_and_and_fetch(&this_core->cur_task->properties, ~PROPERTY_SELECT_EVENT);
            selrecord((struct selinfo *)&ep->select_channel);
            set_task_waitchan(this_core->cur_task, &ep->select_channel);

            if(__atomic_load_n(&ep->tpending, __ATOMIC_SEQ_CST) == 0)
            {
                break;
            }

            set_task_state(this_core->cur_task, TASK_SLEEPING);
            scheduler();
        }
        else
        {
            break;
        }
    }

    if(timeout <= 0)
    {
        switch_tty(1);
        printk("%s: async transfer timed out (slot %d, port %d, pending %d, err %d)\n", 
                "xhci", slot, usb->port, ep->tpending, ep->terr);
        kpanic("xhci: async transfer timed out\n");
        transfer->success = 0;
    }

    //printk("xhci_wait_transfer: slot %d, port %d, ep->terr %d\n", slot, usb->port, ep->terr);
    //screen_refresh(NULL);

    // check for success, short pkt, and full event ring
    if(!(ep->terr == 1 || ep->terr == 13 || ep->terr == 21))
    {
        transfer->success = 0;
    }

    for(usbtrans = transfer->trans_head; usbtrans != NULL; usbtrans = usbtrans->next)
    {
        struct xhci_transaction_t *xhcitrans = usbtrans->data;

        if(transfer->success)
        {
            if(xhcitrans->inbuf && xhcitrans->inlen)
            {
                A_memcpy(xhcitrans->inbuf, xhcitrans->tdbuf, xhcitrans->inlen);
            }
        }
    }
}


static void cmd_address_device(volatile struct xhci_dev_t *xhci, unsigned int slot, int bsr)
{
    uint32_t ctrl = ((bsr & 1) << 9) | 
                    ((TRB_TYPE_ADDRESS_DEV & 0x3F) << 10) | 
                    ((slot & 0xFF) << 24);

    xhci_send_cmd_to_host(xhci,
                          (uint32_t)(xhci->inputcontext_phys[slot - 1] & 0xFFFFFFFF),
                          (uint32_t)((xhci->inputcontext_phys[slot - 1] >> 32) & 0xFFFFFFFF),
                          0,
                          ctrl);
}


static void cmd_config_endpoint(struct xhci_dev_t *xhci, unsigned int slot, int bsr)
{
    uint32_t ctrl = ((bsr & 1) << 9) | 
                    ((TRB_TYPE_CONFIG_ENDPOINT & 0x3F) << 10) | 
                    ((slot & 0xFF) << 24);

    xhci_send_cmd_to_host(xhci,
                          (uint32_t)(xhci->inputcontext_phys[slot - 1] & 0xFFFFFFFF),
                          (uint32_t)((xhci->inputcontext_phys[slot - 1] >> 32) & 0xFFFFFFFF),
                          0,
                          ctrl);
}


static int xhci_setup_transaction(struct usb_transaction_t *transaction)
{
    struct xhci_transaction_t *xt;
    struct usb_dev_t *usb = transaction->dev;
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)usb->priv;
    unsigned int slot = xhci->slot_for_port[usb->port - 1].slot;
    uint8_t dci = calc_dci(transaction->transfer->endpoint);
    //printk("xhci_setup_transaction: slot %d, port %d\n", slot, usb->port);
    //screen_refresh(NULL);

    if(slot == 0 || slot == 0xFF)
    {
        return transaction->loval;
    }

    transaction->transfer->data = (void *)(uintptr_t)transaction->req;

    if(transaction->req == 5)           // SET_ADDRESS
    {
        /*
        kernel_mutex_lock(&(xhci->cmdring_lock));

        cmd_address_device(xhci, slot, 0);
        __sync_synchronize();
        pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
        wait_on_doorbell(xhci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));

        if(xhci->devcontext[slot - 1]->slot.state < 2)
        {
            printk("xhci: Address Device command failed\n");
        }
        */
        //printk("xhci_setup_transaction: SET_ADDRESS slot %d, port %d, devaddr %d\n", slot, usb->port, xhci->devcontext[slot - 1]->slot.devaddr);

        return xhci->devcontext[slot - 1]->slot.devaddr;
    }
    else if(transaction->req == 9)       // SET_CONFIGURE
    {
        //printk("xhci_setup_transaction: SET_CONFIGURE slot %d, port %d, devaddr %d\n", slot, usb->port, xhci->devcontext[slot - 1]->slot.devaddr);

        kernel_mutex_lock(&(xhci->cmdring_lock));

        cmd_config_endpoint(xhci, slot, 0);
        __sync_synchronize();
        pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
        wait_on_doorbell(xhci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));

        if(xhci->devcontext[slot - 1]->slot.state < 3)
        {
            printk("xhci: Set Configure command failed\n");
        }
    }

    if(!(xt = kmalloc(sizeof(struct xhci_transaction_t))))
    {
        printk("%s: failed to set up transaction\n", "xhci");
        return 0;
    }

    A_memset(xt, 0, sizeof(struct xhci_transaction_t));
    transaction->data = xt;

    uint32_t param1 = (transaction->type) |
                      (transaction->req << 8) |
                      (transaction->loval << 16) |
                      (transaction->hival << 24);
    uint32_t param2 = transaction->index | (transaction->len << 16);
    uint32_t ctrl = (1 << 6) | (TRB_TYPE_SETUP << 10) | (3 << 16);

    //printk("xhci_setup_transaction: cmd %x %x %x %x\n", param1, param2, 8, ctrl);
    //screen_refresh(NULL);

    kernel_mutex_lock(&(xhci->cmdring_lock));

    xt->td = xhci_send_trans_to_host(xhci, param1, param2, 8, ctrl, slot, dci);

    kernel_mutex_unlock(&(xhci->cmdring_lock));

    return transaction->loval;
}


static void xhci_in_transaction(struct usb_transaction_t *transaction)
{
    struct xhci_transaction_t *xt;
    struct usb_transfer_t *transfer = (struct usb_transfer_t *)transaction->transfer;
    struct usb_dev_t *usb = transaction->dev;
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)usb->priv;
    unsigned int slot = xhci->slot_for_port[usb->port - 1].slot;
    uint8_t dci = calc_dci(transaction->transfer->endpoint);
    //printk("xhci_in_transaction: slot %d, port %d\n", slot, usb->port);
    //screen_refresh(NULL);

    if(transfer->data == (void *)(uintptr_t)5)     // SET_ADDRESS
    {
        return;
    }

    if(slot == 0 || slot == 0xFF)
    {
        return;
    }

    if(!(xt = kmalloc(sizeof(struct xhci_transaction_t))))
    {
        printk("%s: failed to set up IN transaction\n", "xhci");
        return;
    }

    A_memset(xt, 0, sizeof(struct xhci_transaction_t));
    transaction->data = xt;
    xt->inbuf = transaction->buf;
    xt->inlen = transaction->len;

    uint32_t status = transaction->len | (transaction->remaining_transactions << 17);
    uint32_t ctrl = 0;

    // DCI 1 is the default control pipe. DCIs > 1 are Bulk or Interrupt pipes
    if(dci > 1) 
    {
        // bulk Transfers use TRB_TYPE_NORMAL packets (Type 1)
        // set ISP (Interrupt on Short Packet)
        ctrl = (1 << 2) | (TRB_TYPE_NORMAL << 10);
    } 
    else 
    {
        // Control Transfers follow the legacy 3-stage setup/data/status rules
        if(transaction->buf)
        {
            ctrl = (1 << 2) | (1 << 16) | (TRB_TYPE_DATA << 10);
        }
        else
        {
            ctrl = (1 << 16) | (TRB_TYPE_STATUS << 10);
        }
    }

    if(transaction->buf)
    {
        uintptr_t tdvirt, tdphys;

        if(!(tdvirt = alloc_tdbuf(xhci, transaction->len, &tdphys)))
        {
            printk("%s: failed to set up IN transaction\n", "xhci");
            kfree(xt);
            return;
        }

        xt->tdbuf = (void *)tdvirt;
        //printk("xhci_in_transaction: cmd %x %x %x %x\n", (tdphys & 0xFFFFFFFF), ((tdphys >> 32) & 0xFFFFFFFF), status, ctrl | (TRB_TYPE_DATA << 10));

        kernel_mutex_lock(&(xhci->cmdring_lock));

        xt->td = xhci_send_trans_to_host(xhci,
                                         (tdphys & 0xFFFFFFFF),
                                         ((tdphys >> 32) & 0xFFFFFFFF),
                                         status,
                                         ctrl,
                                         slot, dci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));
    }
    else
    {
        //printk("xhci_in_transaction: cmd %x %x %x %x\n", 0, 0, status, ctrl | (TRB_TYPE_STATUS << 10));

        kernel_mutex_lock(&(xhci->cmdring_lock));

        xt->td = xhci_send_trans_to_host(xhci,
                                         0,
                                         0,
                                         status,
                                         ctrl,
                                         slot, dci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));
    }
}


static void xhci_out_transaction(struct usb_transaction_t *transaction)
{
    struct xhci_transaction_t *xt;
    struct usb_transfer_t *transfer = (struct usb_transfer_t *)transaction->transfer;
    struct usb_dev_t *usb = transaction->dev;
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)usb->priv;
    unsigned int slot = xhci->slot_for_port[usb->port - 1].slot;
    uint8_t dci = calc_dci(transaction->transfer->endpoint);
    //printk("xhci_out_transaction: slot %d, port %d\n", slot, usb->port);
    //screen_refresh(NULL);

    if(transfer->data == (void *)(uintptr_t)5)     // SET_ADDRESS
    {
        return;
    }

    if(slot == 0 || slot == 0xFF)
    {
        return;
    }

    if(!(xt = kmalloc(sizeof(struct xhci_transaction_t))))
    {
        printk("%s: failed to set up OUT transaction\n", "xhci");
        return;
    }

    A_memset(xt, 0, sizeof(struct xhci_transaction_t));
    transaction->data = xt;

    if(transfer->trans_tail)
    {
        volatile struct usb_transaction_t *last = transfer->trans_tail;

        // CONTROL followed by OUT
        if(last->type == USB_TRANS_SETUP)
        {
            struct xhci_transaction_t *xt2 = last->data;

            if(xt2 && xt2->td)
            {
                //((struct xhci_trb_setup_t *)xt2->td)->trt = 2;  // OUT
                ((struct xhci_trb_t *)xt2->td)->ctrl |= (2 << 16);  // TRT = OUT
            }
        }
    }

    uint32_t status = (transaction->remaining_transactions << 17);
    uint32_t ctrl = 0;

    // DCI 1 is the default control pipe. DCIs > 1 are Bulk or Interrupt pipes
    if(dci > 1) 
    {
        // bulk Transfers use TRB_TYPE_NORMAL packets (Type 1)
        // set ISP (Interrupt on Short Packet)
        ctrl = (1 << 2) | (TRB_TYPE_NORMAL << 10);
    } 
    else 
    {
        // Control Transfers follow the legacy 3-stage setup/data/status rules
        ctrl = (1 << 2) | (0 << 16);

        if(transaction->buf && transaction->len)
        {
            ctrl |= (TRB_TYPE_DATA << 10);
        }
        else
        {
            ctrl |= (TRB_TYPE_STATUS << 10);
        }
    }

    if(transaction->buf && transaction->len)
    {
        uintptr_t tdvirt, tdphys;

        if(!(tdvirt = alloc_tdbuf(xhci, transaction->len, &tdphys)))
        {
            printk("%s: failed to set up OUT transaction\n", "xhci");
            kfree(xt);
            return;
        }

        xt->tdbuf = (void *)tdvirt;
        A_memcpy(xt->tdbuf, transaction->buf, transaction->len);

        //printk("xhci_out_transaction: cmd %x %x %x %x\n", (tdphys & 0xFFFFFFFF), ((tdphys >> 32) & 0xFFFFFFFF), status | transaction->len, ctrl | (TRB_TYPE_DATA << 10));

        kernel_mutex_lock(&(xhci->cmdring_lock));

        xt->td = xhci_send_trans_to_host(xhci,
                                         (tdphys & 0xFFFFFFFF),
                                         ((tdphys >> 32) & 0xFFFFFFFF),
                                         status | transaction->len,
                                         ctrl,
                                         slot, dci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));
    }
    else
    {
        //printk("xhci_out_transaction: cmd %x %x %x %x\n", 0, 0, status, ctrl | (TRB_TYPE_STATUS << 10));

        kernel_mutex_lock(&(xhci->cmdring_lock));

        xt->td = xhci_send_trans_to_host(xhci,
                                         0,
                                         0,
                                         status,
                                         ctrl,
                                         slot, dci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));
    }
}


static void xhci_free_usb_transaction_data(volatile struct usb_transaction_t *usbtrans)
{
    struct usb_transfer_t *transfer = (struct usb_transfer_t *)usbtrans->transfer;
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)transfer->dev->priv;
    struct xhci_transaction_t *xt = usbtrans->data;

    if(!xt)
    {
        return;
    }

    if(xt->tdbuf)
    {
        free_tdbuf(xhci, (uintptr_t)xt->tdbuf);
    }

    xt->tdbuf = 0;

    kfree(xt);
    usbtrans->data = NULL;
}


static void xhci_update_endpoint_info(struct usb_dev_t *usb)
{
    struct xhci_dev_t *xhci = (struct xhci_dev_t *)usb->priv;
    unsigned int slot = xhci->slot_for_port[usb->port - 1].slot;
    volatile struct xhci_input_context_t *ic = xhci->inputcontext[slot - 1];
    volatile struct xhci_endpoint_context_t *ec = ic->dev.endpoint;
    volatile struct usb_endpoint_t *endpoint;
    uintptr_t phys;
    int has_other_dcis = 0;

    /*
     * Section 6.2.3.2 - page 454:
     * The Configure Endpoint Command does not reference the Input or Output
     * Endpoint 0 Context (DCI = 1). Any other Endpoint Context (DCI = 2-31) may be
     * referenced by the Configure Endpoint Command.
     */
    for(endpoint = usb->endpoints; endpoint != NULL; endpoint = endpoint->next)
    {
        if(calc_dci(endpoint) > 1)
        {
            has_other_dcis = 1;
            break;
        }
    }

    if(!has_other_dcis)
    {
        return;
    }

    ic->dev.slot.ctxt_entries = 0;
    ic->dev.slot.inttarget = 0;
    ic->ctrl.A = 0;
    ic->ctrl.D = 0;

    for(endpoint = usb->endpoints; endpoint != NULL; endpoint = endpoint->next)
    {
        uint8_t dci = calc_dci(endpoint);

        ic->dev.slot.ctxt_entries = dci;
        ic->ctrl.A = (1 << 0) | (1 << dci);

        ec[dci - 1].state = 0;

        if(endpoint->type == USB_ENDPOINT_CONTROL)
        {
            ec[dci - 1].type = 4;
        }
        else
        {
            ec[dci - 1].type = endpoint->type;
        }

        if(endpoint->direction == USB_ENDPOINT_IN)      // Table 6-9
        {
            ec[dci - 1].type += 4;
        }

        ec[dci - 1].maxpktsz = endpoint->mps;
        ec[dci - 1].maxburstsz = 0;
        ec[dci - 1].interval = endpoint->interval;
        ec[dci - 1].maxpstreams = 0;
        ec[dci - 1].mult = 0;
        ec[dci - 1].errcnt = 3;
        ec[dci - 1].avgtrblen = endpoint->mps / 2;

        // Table 6-10
        phys = ((uintptr_t)(xhci->slots[slot - 1].endpoint[dci - 1].deqptr) - 
                (uintptr_t)(xhci->slots[slot - 1].endpoint[dci - 1].ringbase));
        phys += (uintptr_t)(xhci->slots[slot - 1].endpoint[dci - 1].ringbase_phys);

        ec[dci - 1].dword3 = (uint32_t)(phys & ~0x0F) | 1;
        ec[dci - 1].trdeqhi = (uint32_t)(phys >> 32);

        //printk("xhci_update_endpoint_info: dci %d mps %d type %d\n", dci, endpoint->mps, endpoint->type);
        //printk("xhci_update_endpoint_info: phys %lx b1 %x b2 %x\n", phys, (phys & 0xFFFFFFFF) >> 4, (phys >> 32) & 0xFFFFFFFF);

        uint8_t cmd_type = (dci == 1) ? TRB_TYPE_EVAL_CONTEXT : TRB_TYPE_CONFIG_ENDPOINT;

        phys = (uintptr_t)xhci->inputcontext_phys[slot - 1];

        kernel_mutex_lock(&(xhci->cmdring_lock));

        xhci_send_cmd_to_host(xhci, (phys & 0xFFFFFFFF), ((phys >> 32) & 0xFFFFFFFF), 0,
                              (cmd_type << 10) | (slot << 24));
        __sync_synchronize();
        pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
        wait_on_doorbell(xhci);

        kernel_mutex_unlock(&(xhci->cmdring_lock));
    }
}


static char *speed_str(uint8_t speed)
{
    switch(speed)
    {
        case USB_SPEED_LOW: return "low-speed";
        case USB_SPEED_FULL: return "full-speed";
        case USB_SPEED_HIGH: return "high-speed";
        case USB_SPEED_SUPER: return "super-speed";
        default: return "unknown speed";
    }
}


static int xhci_setup_device(volatile struct xhci_dev_t *xhci, unsigned int port, uint8_t speed)
{
    struct usb_dev_t *usb;
    int res;

    printk("%s: setting up %s USB device on port %d\n", "xhci", speed_str(speed), port);

    if(!(usb = usb_create_dev(xhci->pci->unit, port, speed)))
    {
        printk("%s: failed to create USB device\n", "xhci");
        return -ENOMEM;
    }

    usb->type = USB_TYPE_XHCI;
    usb->priv = (void *)xhci;
    usb->ops = &xhci_ops;

    // TODO: check the result of xhci_get_next_addr() != 0
    if((res = usb_setup_device(usb, /* xhci_get_next_addr((void *)xhci) */ port)) < 0)
    {
        printk("%s: failed to set up USB device\n", "xhci");
        xhci_free_addr((void *)xhci, usb->num);
        usb_destroy_dev(usb);
        return res;
    }

    xhci->ports[port].usb = usb;
    xhci->ports[port].flags |= XHCI_PORT_FLAG_CONNECTED;

    return 0;
}


static void reset_slot(volatile struct xhci_dev_t *xhci, unsigned int slot)
{
    volatile struct xhci_input_context_t *ic = xhci->inputcontext[slot - 1];
    volatile struct xhci_slot_context_t *sc = &(ic->dev.slot);
    volatile struct xhci_endpoint_context_t *ec = ic->dev.endpoint;
    uintptr_t phys;

    ic->ctrl.A = (1 << 0) | (1 << 1);
    ic->ctrl.D = 0;

    sc->routestr = 0;
    sc->speed = 3;
    sc->ctxt_entries = 1;
    sc->roothub_port = slot;
    sc->inttarget = 0;
    sc->mtt = 0;
    sc->hub = 0;
    sc->devaddr = 0;

    phys = ((uintptr_t)(xhci->slots[slot - 1].endpoint[0].deqptr) - 
            (uintptr_t)(xhci->slots[slot - 1].endpoint[0].ringbase));
    phys += (uintptr_t)(xhci->slots[slot - 1].endpoint[0].ringbase_phys);

    ec[0].state = 0;
    ec[0].type = 4;     // CTRL
    ec[0].maxpktsz = 8;
    ec[0].maxburstsz = 0;
    ec[0].dword3 = (uint32_t)(phys & ~0x0F) | 1;
    //ec[0].trdeqlo = (phys & 0xFFFFFFFF) >> 4;
    ec[0].trdeqhi = (uint32_t)(phys >> 32);
    ec[0].interval = 0;
    ec[0].maxpstreams = 0;
    ec[0].mult = 0;
    ec[0].errcnt = 3;
    //ec[0].dcs = 1;
    ec[0].avgtrblen = 8;
}


static void xhci_probe_ports(volatile struct xhci_dev_t *xhci)
{
    volatile unsigned int i;
    uint32_t dword;

    printk("%s: startup port probe\n", "xhci");

    for(i = 0; i < xhci->port_count; i++)
    {
        dword = pcidev_inl(xhci, XHCOP_PORTSC(i));

        // ensure Port Power (PP) is enabled - if not, toggle it on
        if(!(dword & XHCI_PORTSC_PP))
        {
            pcidev_outl(xhci, XHCOP_PORTSC(i), dword | XHCI_PORTSC_PP);
            tick_delay(2);
            dword = pcidev_inl(xhci, XHCOP_PORTSC(i));
        }

        // check if a device is connected
        if(dword & XHCI_PORTSC_CCS)
        {
            printk("xhci: found device on port %u, resetting now\n", i);

            // clear any change status bits by writing 1 to them
            // and trigger Port Reset (PR)
            uint32_t reset_mask = dword & (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | 
                                           XHCI_PORTSC_PRC | XHCI_PORTSC_PLC);
            pcidev_outl(xhci, XHCOP_PORTSC(i), (dword | XHCI_PORTSC_PR) | reset_mask);
        }
    }
}


static void deactivate_legacy_support(volatile struct xhci_dev_t *xhci)
{
    volatile uint32_t hccparams1;
    volatile uint32_t xecp_offset;
    volatile int timeout;

    // first get the xHCI Extended Capabilities Pointer (xECP), which is
    // in the HCCPARAMS1 register
    hccparams1 = pcidev_inl(xhci, XHCI_REG_HCCAP + xHCCAP_HCCPARAMS1);
    xecp_offset = ((hccparams1 >> 16) & 0xFFFF);
    //printk("hccparams1 0x%x, xecp_offset 0x%x\n", hccparams1, xecp_offset);

    // 0x00 means no extended capabilities
    // otherwise it is an offset in the PCI config space
    if(xecp_offset == 0)
    {
        printk("%s: failed to find xECP\n", "xhci");
        return;
    }

    uintptr_t current_cap_addr = (xecp_offset << 2);
    uintptr_t legacy_sup_addr = 0;

    while(current_cap_addr != 0)
    {
        uint32_t cap_header = pcidev_inl(xhci, current_cap_addr);
        uint8_t cap_id = cap_header & 0xFF;
        //printk("current_cap_addr 0x%x, cap_header 0x%x, cap_id 0x%x\n", current_cap_addr, cap_header, cap_id);

        if(cap_id == 0x01)
        {
            legacy_sup_addr = current_cap_addr;
            break;
        }

        uint32_t next = (cap_header & 0xFF00) >> 8;

        if(next == 0)
        {
            break;
        }

        current_cap_addr += (next << 2);
    }

    if(legacy_sup_addr == 0)
    {
        printk("%s: could not find legacy support capability\n", "xhci");
        return;
    }

    // check for a set BIOS owned semaphore
    uint32_t legacy_sup = pcidev_inl(xhci, legacy_sup_addr);

    if(!(legacy_sup & (1 << 16)))
    {
        printk("%s: semaphore not owned by BIOS\n", "xhci");
        return;
    }

    // set the OS semaphore
    legacy_sup |= (1 << 24);
    pci_config_write_long(xhci->pci, legacy_sup_addr, legacy_sup);

    timeout = 300;

    // wait for the BIOS semaphore to clear
    while(timeout > 0)
    {
        legacy_sup = pci_config_read_long(xhci->pci, legacy_sup_addr);

        // Handshake complete when BIOS clears its bit and OS bit remains set
        if(!(legacy_sup & (1 << 16)) && (legacy_sup & (1 << 24)))
        {
            printk("%s: finished BIOS handover\n", "xhci");
            return; 
        }

        tick_delay(1);
        timeout--;
    }

    /*
     * TODO: should this be a fatal error?
     */
    printk("%s: BIOS semaphore timeout\n", "xhci");
}


static int xhci_start(volatile struct xhci_dev_t *xhci)
{
    volatile uint8_t byte;
    volatile uint32_t dword;
    volatile unsigned int i, j;
    volatile int timeout;
    uintptr_t phys;

    // stop the host controller
    dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD);
    dword &= ~(1 << 0);     // clear the run/stop bit
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD, dword);

    // wait for host controller to signal it stopped
    dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBSTS);

    while(!(dword & XCHI_USBSTS_HCH))
    {
        tick_delay(2);
        dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBSTS);
    }

    // reset the host controller
    dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD);
    dword |= (1 << 1);
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD, dword);

    // wait for host controller to signal it reset
    timeout = 50;

    while((pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD) & (1 << 1)) && timeout--)
    {
        tick_delay(1);
    }

    if(timeout <= 0)
    {
        printk("%s: reset timeout\n", "xhci");
        return -ETIMEDOUT;
    }

    deactivate_legacy_support(xhci);

    // set the max device slots enabled field
    dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_CONFIG);
    dword &= ~0xFF;
    dword |= xhci->slot_count;
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_CONFIG, dword);

    // init Device Context Base Address Array (DCBAA)
    // Max size is 8192 bytes = 256 enties * 64-bit each
    // alloc an extra page to avoid a dangling extra alloc in the loop below
    if(!(xhci->dcbaa_phys = (uintptr_t)pmmngr_alloc_blocks(3)))
    {
        return -ENOMEM;
    }

    xhci->dcbaa = (struct xhci_dcbaa_t *)
                        mmio_map(xhci->dcbaa_phys,
                                 xhci->dcbaa_phys + (PAGE_SIZE * 3));
    A_memset((void *)xhci->dcbaa, 0, (PAGE_SIZE * 3));

    // set the Device Context Base Address Array Pointer (DCBAAP) register
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_DCBAAP, 
                        (uint32_t)(xhci->dcbaa_phys & 0xFFFFFFFF));
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_DCBAAP + 4, 
                        (uint32_t)((xhci->dcbaa_phys >> 32) & 0xFFFFFFFF));

    // init scratch buffers if needed
    // See Section 4.20, page 334
    // bits 25:21 of HCCPARAMS2 are the hi 5 bits of the count
    // bits 31:27 of HCCPARAMS2 are the lo 5 bits of the count
    dword = pcidev_inl(xhci, XHCI_REG_HCCAP + xHCCAP_HCCPARAMS2);
    byte = ((dword >> 27) & 0x1F) | (((dword >> 21) & 0x1F) << 5);

    if(byte != 0)
    {
        size_t sz = align_up(sizeof(uint64_t) * byte);
        uint64_t *arr;

        if(!(phys = (uintptr_t)pmmngr_alloc_blocks(sz / PAGE_SIZE)))
        {
            return -ENOMEM;
        }

        arr = (uint64_t *)PHYS_TO_HIMEM(phys);
        A_memset((void *)arr, 0, sz);

        for(i = 0; i < byte; i++)
        {
            if(!(arr[i] = (uintptr_t)pmmngr_alloc_block()))
            {
                return -ENOMEM;
            }

            A_memset((void *)PHYS_TO_HIMEM(arr[i]), 0, PAGE_SIZE);
        }

        xhci->dcbaa->scratchpad_bufarr_base = phys;
    }
    else
    {
        xhci->dcbaa->scratchpad_bufarr_base = 0;
    }

    // init command ring
    if(!(xhci->cmdring_base_phys = (uintptr_t)pmmngr_alloc_block()))
    {
        return -ENOMEM;
    }

    xhci->cmdring_base = (volatile struct xhci_trb_t *)
                                mmio_map(xhci->cmdring_base_phys,
                                         xhci->cmdring_base_phys + PAGE_SIZE);
    xhci->cmdring_enqptr = xhci->cmdring_base;
    A_memset((void *)xhci->cmdring_base, 0, PAGE_SIZE);

    // insert a link TRB as the last cmd in the ring
    xhci->cmdring_base[XHCI_CMDRING_LAST].param1 = (xhci->cmdring_base_phys & 0xFFFFFFFF);
    xhci->cmdring_base[XHCI_CMDRING_LAST].param2 = ((xhci->cmdring_base_phys >> 32) & 0xFFFFFFFF);
    xhci->cmdring_base[XHCI_CMDRING_LAST].status = 0;
    xhci->cmdring_base[XHCI_CMDRING_LAST].ctrl = (TRB_TYPE_LINK << 10) | (1 << 1);    // toggle cycle

    // set the Command Ring Control Register (CRCR)
    xhci->cmdring_pcs = 0x01;
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_CRCR, 
                        (uint32_t)((xhci->cmdring_base_phys | 0x01) & 0xFFFFFFFF));
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_CRCR + 4, 
                        (uint32_t)((xhci->cmdring_base_phys >> 32) & 0xFFFFFFFF));

    // set the device notification control register
    // enable FUNCTION_WAKE (See Section 5.4.4, page 400)
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_DNCTRL, (1 << 1));

    // init the event ring segment
    // a page allows 256 TRBs (32 byte each)
    if(!(xhci->evring_base_phys = (uintptr_t)pmmngr_alloc_block()))
    {
        return -ENOMEM;
    }

    xhci->evring_base = (volatile struct xhci_trb_t *)
                            mmio_map(xhci->evring_base_phys,
                                     xhci->evring_base_phys + PAGE_SIZE);
    xhci->evring_deqptr = xhci->evring_base;
    A_memset((void *)xhci->evring_base, 0, PAGE_SIZE);

    // alloc a page for the table
    if(!(phys = (uintptr_t)pmmngr_alloc_block()))
    {
        return -ENOMEM;
    }

    struct xhci_ringseg_tab_ent_t *ent = (struct xhci_ringseg_tab_ent_t *)PHYS_TO_HIMEM(phys);

    ent->baselo = (xhci->evring_base_phys & 0xFFFFFFFF);
    ent->basehi = ((xhci->evring_base_phys >> 32) & 0xFFFFFFFF);
    ent->sz = XHCI_EVENT_SEGSZ;
    ent->res = 0;

    // set the Event Ring Segment Table Size (ERSTSZ) register
    pcidev_outl(xhci, XHCI_REG_ERSTSZ(0), XHCI_EVENT_SEGCNT);

    // set the Event Ring Dequeue Pointer (ERDP) register
    pcidev_outl(xhci, XHCI_REG_ERDP_LO(0), 
                        (uint32_t)((xhci->evring_base_phys & 0xFFFFFFFF) | (1 << 3)));
    pcidev_outl(xhci, XHCI_REG_ERDP_HI(0), 
                        (uint32_t)((xhci->evring_base_phys >> 32) & 0xFFFFFFFF));

    // set the Event Ring Segment Table Base Address (ERSTBA) register
    pcidev_outl(xhci, XHCI_REG_ERSTBA_LO(0), (uint32_t)(phys & 0xFFFFFFFF));
    pcidev_outl(xhci, XHCI_REG_ERSTBA_HI(0), (uint32_t)((phys >> 32) & 0xFFFFFFFF));

    xhci->evring_ccs = 1;

    // each device context struct has 32 entries and can be 2048 bytes (64 byte
    // entries) or 1024 bytes (32 byte entries)
    // allocate one page for each 2 device context structs
    for(i = 0; i < xhci->slot_count; i += 2)
    {
       	if(!(xhci->devcontext_phys[i] = (uintptr_t)pmmngr_alloc_block()))
        {
            return -ENOMEM;
        }

        xhci->devcontext[i] = (struct xhci_dev_context_t *)
                                mmio_map(xhci->devcontext_phys[i], 
                                       xhci->devcontext_phys[i] + PAGE_SIZE);

        A_memset((void *)xhci->devcontext[i], 0, PAGE_SIZE);
        xhci->dcbaa->devcontext[i] = xhci->devcontext_phys[i];

        xhci->devcontext_phys[i + 1] = (uintptr_t)(xhci->devcontext_phys[i]) + 2048;
        xhci->devcontext[i + 1] = (void *)((uintptr_t)(xhci->devcontext[i]) + 2048);
        xhci->dcbaa->devcontext[i + 1] = xhci->devcontext_phys[i + 1];
    }

    // each input context struct can be 2112 bytes (64 byte entries) or
    // 1056 bytes (32 byte entries)
    // allocate one page for each input context struct (such a waste!)
    for(i = 0; i < xhci->slot_count; i++)
    {
       	if(!(xhci->inputcontext_phys[i] = (uintptr_t)pmmngr_alloc_block()))
        {
            return -ENOMEM;
        }

        xhci->inputcontext[i] = (struct xhci_input_context_t *)
                                    mmio_map(xhci->inputcontext_phys[i], 
                                         xhci->inputcontext_phys[i] + PAGE_SIZE);

        A_memset((void *)xhci->inputcontext[i], 0, PAGE_SIZE);
    }

    // alloc transfer rings
    for(i = 0; i < xhci->slot_count; i++)
    {
        struct xhci_trb_t *trb, *ltrb;

        for(j = 0; j < XHCI_MAX_ENDPOINTS; j += 2)
        {
            // a page allows 256 TRBs (32 byte each)
           	if(!(phys = (uintptr_t)pmmngr_alloc_block()))
            {
                return -ENOMEM;
            }

            trb = (void *)mmio_map(phys, phys + PAGE_SIZE);
            A_memset((void *)trb, 0, PAGE_SIZE);
            xhci->trb[i][j] = trb;

            xhci->slots[i].endpoint[j].enqptr = trb;
            xhci->slots[i].endpoint[j].deqptr = trb;
            xhci->slots[i].endpoint[j].ringbase = trb;
            xhci->slots[i].endpoint[j].ringbase_phys = phys;
            xhci->slots[i].endpoint[j].transring_pcs = 1;

            // link TRB as the last entry
            ltrb = trb + XHCI_TRANSRING_LAST;
            ltrb->param1 = (phys & 0xFFFFFFFF);
            ltrb->param2 = ((phys >> 32) & 0xFFFFFFFF);
            ltrb->status = 0;
            ltrb->ctrl = (1 << 1) | (TRB_TYPE_LINK << 10);

            if(j != 30)
            {
                trb = ltrb + 1;
                phys += (PAGE_SIZE / 2);
                xhci->trb[i][j + 1] = trb;

                xhci->slots[i].endpoint[j + 1].enqptr = trb;
                xhci->slots[i].endpoint[j + 1].deqptr = trb;
                xhci->slots[i].endpoint[j + 1].ringbase = trb;
                xhci->slots[i].endpoint[j + 1].ringbase_phys = phys;
                xhci->slots[i].endpoint[j + 1].transring_pcs = 1;

                // link TRB as the last entry
                ltrb = trb + XHCI_TRANSRING_LAST;
                ltrb->param1 = (phys & 0xFFFFFFFF);
                ltrb->param2 = ((phys >> 32) & 0xFFFFFFFF);
                ltrb->status = 0;
                ltrb->ctrl = (1 << 1) | (TRB_TYPE_LINK << 10);
            }
        }
    }

    // set the Interrupt Moderation (IMOD) register
    dword = 4000 |          /* interval = ~1ms */
            (0 << 16);      /* counter = undefined */
    pcidev_outl(xhci, XHCI_REG_IMOD(0), dword);

    // enable interrupts
    dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD);
    dword |= (1 << 2);
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD, dword);

    // clear the pending interrupt bit
    // set the interrupt enable bit
    dword = pcidev_inl(xhci, XHCI_REG_IMAN(0));
    dword |= (1 << 0) | (1 << 1);
    pcidev_outl(xhci, XHCI_REG_IMAN(0), dword);

    // wait a bit
    tick_delay(5);

    // start the host controller
    dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD);
    dword |= (1 << 0);      // set the run/stop bit
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD, dword);

    timeout = 100;

    while((pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBSTS) & XCHI_USBSTS_HCH) && timeout--)
    {
        tick_delay(1);
    }

    if(timeout <= 0)
    {
        printk("%s: host controller halted\n", "xchi");
        return -ETIMEDOUT;
    }

    printk("%s: host controller started (USBCMD 0x%x, USBSTS 0x%x, IMAN0 0x%x)\n", 
            "xchi",
            pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBCMD),
            pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBSTS),
            pcidev_inl(xhci, XHCI_REG_IMAN(0)));

    if(!(xhci->ports = kmalloc(sizeof(struct xhci_port_t) * xhci->port_count)))
    {
        printk("%s: insufficienct memory to enable ports\n", "xhci");
        return -ENOMEM;
    }

    A_memset((void *)xhci->ports, 0, sizeof(struct xhci_port_t) * xhci->port_count);

    //enable_slots(xhci);

    for(i = 0; i < xhci->port_count; i++)
    {
        xhci->slot_for_port[i].slot = 0xFF;
        xhci->slot_for_port[i].cmd = NULL;
        xhci->ports[i].port = i;
        xhci->ports[i].xhci = xhci;
    }

    xhci_probe_ports(xhci);
    xhci->flags |= XHCI_FLAG_PORTENABLED;

    return 0;
}


int xhci_install(struct pci_dev_t *pci, struct pci_bar_t *bar)
{
    struct xhci_dev_t *xhci;
    char buf[16];
    //uintptr_t phys, virt;
    int res = 0;
    uintptr_t base = bar->base;
    volatile unsigned int i, j;
    volatile uint32_t dword;

    if(!(xhci = kmalloc(sizeof(struct xhci_dev_t))))
    {
        printk("%s: insufficient memory to init device\n", "xchi");
        return -ENOMEM;
    }
    
    A_memset(xhci, 0, sizeof(struct xhci_dev_t));

    // entry 0 in the device address bitmap is always used so that we
    // don't use device address 0 by mistake, as it is reserved
    xhci->addr_bitmap[0] = 1;

    xhci->pci = pci;
    xhci->iosize = bar->iosize;

    // check whether I/O is memory-mapped or normal I/O
    if(bar->iotype == PCI_IOTYPE_MMIO)
    {
        // MMIO
        base &= ~0xf;
        xhci->iobase = mmio_map(base, base + bar->iosize);
        xhci->mmio = 1;
    }
    else
    {
        // I/O
        xhci->iobase = base & ~0x3;
    }

    printk("%s: base " _XPTR_ ", iobase " _XPTR_ ", iosize " _XPTR_ " (%s)\n", 
           "xhci", base, xhci->iobase, xhci->iosize, xhci->mmio ? "MMIO" : "I/O");

    if(!first_xhci)
    {
        first_xhci = xhci;
    }
    else
    {
        volatile struct xhci_dev_t *tmp = first_xhci;

        while(tmp->next)
        {
            tmp = tmp->next;
        }

        tmp->next = xhci;
    }

    // register IRQ handler
    ksprintf(buf, 16, "xhci%d", pci->unit);
    pci_register_irq_handler(pci, xhci_intr, buf);

    pci_enable_busmastering(pci);
    pci_enable_interrupts(pci);
    pci_enable_memoryspace(pci);

    // get the capabilities register length
    xhci->caplen = pcidev_inl(xhci, XHCI_REG_HCCAP + xHCCAP_CAPLENGTH) & 0xFF;

    // get the runtime and doorbell registers offsets
    xhci->rtoff = pcidev_inl(xhci, XHCI_REG_HCCAP + xHCCAP_RTSOFF);
    xhci->dboff = pcidev_inl(xhci, XHCI_REG_HCCAP + xHCCAP_DBOFF);
    printk("%s: caplen 0x%x, rtoff 0x%x, dboff 0x%x\n", "xhci", xhci->caplen, xhci->rtoff, xhci->dboff);

    // get port and slot count
    dword = pcidev_inl(xhci, XHCI_REG_HCCAP + xHCCAP_HCSPARAMS1);
    xhci->port_count = BYTE4(dword);
    xhci->slot_count = BYTE1(dword);

    if(xhci->slot_count > XHCI_MAX_SLOTS)
    {
        xhci->slot_count = XHCI_MAX_SLOTS;
    }

    dword = pcidev_inl(xhci, XHCI_REG_HCCAP + xHCCAP_HCCPARAMS1);
    xhci->contextsz = XHCI_HCCPARAMS1_CSZ(dword) ? 64 : 32;

    printk("%s: root ports %u, slots %u, ctxtsz %u\n", 
            "xhci", xhci->port_count, xhci->slot_count, xhci->contextsz);

    // alloc memory for transfer descriptor buffer pool
    if(!(xhci->tdbufpool_phys = 
            (uintptr_t)pmmngr_alloc_blocks(XHCI_TDBUF_POOL_SIZE / PAGE_SIZE)))
    {
        res = -ENOMEM;
        goto err;
    }

    xhci->tdbufpool = mmio_map(xhci->tdbufpool_phys, xhci->tdbufpool_phys + XHCI_TDBUF_POOL_SIZE);

    printk("%s: tdbufpool virt " _XPTR_ ", phys " _XPTR_ "\n", 
                "xhci", xhci->tdbufpool, xhci->tdbufpool_phys);

    if((res = xhci_start(xhci)) < 0)
    {
        goto err;
    }

    xhci->flags |= XHCI_FLAG_RUN;

    printk("%s: setup done\n", "xhci");

    // fork the bottom half worker thread
    ksprintf(buf, 16, "xhci-bh%d", pci->unit);
    (void)start_kernel_task(buf, xhci_bottom_half_worker, xhci, &xhci->bh_task, 0);

    // fork the device enumeration thread
    ksprintf(buf, 16, "xhci-enum%d", pci->unit);
    (void)start_kernel_task(buf, xhci_enum_worker, xhci, &xhci->enum_task, 0);

    printk("%s: started bottom-half worker threads\n", "xhci");

    return 0;

err:

    if(xhci->dcbaa_phys)
    {
        pmmngr_free_blocks((void *)xhci->dcbaa_phys, 2);
        xhci->dcbaa_phys = 0;
        xhci->dcbaa = 0;
    }

    if(xhci->cmdring_base_phys)
    {
        pmmngr_free_block((void *)xhci->cmdring_base_phys);
        xhci->cmdring_base_phys = 0;
        xhci->cmdring_base = 0;
    }

    if(xhci->evring_base_phys)
    {
        pmmngr_free_block((void *)xhci->evring_base_phys);
        xhci->evring_base_phys = 0;
        xhci->evring_base = 0;
    }

    if(xhci->tdbufpool_phys)
    {
        pmmngr_free_blocks((void *)xhci->tdbufpool_phys, XHCI_TDBUF_POOL_SIZE / PAGE_SIZE);
        xhci->tdbufpool_phys = 0;
        xhci->tdbufpool = 0;
    }

    for(i = 0; i < XHCI_MAX_SLOTS; i += 2)
    {
       	if(xhci->devcontext_phys[i])
       	{
            pmmngr_free_block((void *)xhci->devcontext_phys[i]);
            xhci->devcontext_phys[i] = 0;
            xhci->devcontext[i] = 0;
            xhci->devcontext_phys[i + 1] = 0;
            xhci->devcontext[i + 1] = 0;
        }
    }

    for(i = 0; i < XHCI_MAX_SLOTS; i++)
    {
       	if(xhci->inputcontext[i])
       	{
            pmmngr_free_block((void *)xhci->inputcontext[i]);
            xhci->inputcontext_phys[i] = 0;
            xhci->inputcontext[i] = 0;
        }
    }

    for(i = 0; i < XHCI_MAX_SLOTS; i++)
    {
        for(j = 0; j < XHCI_MAX_ENDPOINTS; j += 2)
        {
            if(xhci->slots[i].endpoint[j].ringbase)
            {
                pmmngr_free_block((void *)xhci->slots[i].endpoint[j].ringbase);
                xhci->slots[i].endpoint[j].ringbase = 0;
            }
        }
    }

    return res;
}


static void xhci_enum_worker(void *arg)
{
    volatile struct xhci_dev_t *xhci = (volatile struct xhci_dev_t *)arg;
    struct xhci_enum_job_t current_job = { 0, };

    while(1)
    {
        volatile int has_job = 0;

        kernel_mutex_lock(&(xhci->enum_queue.queue_lock));

        if(xhci->enum_queue.head != xhci->enum_queue.tail)
        {
            current_job = xhci->enum_queue.jobs[xhci->enum_queue.tail];
            xhci->enum_queue.tail = (xhci->enum_queue.tail + 1) % XHCI_ENUM_QUEUE_SIZE;
            has_job = 1;
        }

        kernel_mutex_unlock(&(xhci->enum_queue.queue_lock));

        if(has_job)
        {
            xhci_setup_device(xhci, current_job.port_index + 1, current_job.speed);
            __sync_sub_and_fetch(&(xhci->active_enum_jobs), 1);
        }
        else
        {
            //set_task_waitchan(this_core->cur_task, &xhci_enum_task);
            //block_task_timeout(this_core->cur_task, 10);
            set_task_waitchan(this_core->cur_task, &xhci->enum_task);
            set_task_state(this_core->cur_task, TASK_SLEEPING);
            scheduler();
        }
    }
}


static void xhci_process_single_port(volatile struct xhci_dev_t *xhci, uint8_t i)
{
    uint32_t dword;
    volatile struct usb_dev_t *usb;
    uint8_t j;

    dword = pcidev_inl(xhci, XHCOP_PORTSC(i));

    // acknowledge change flags
    uint32_t change_flags = dword & (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | 
                                     XHCI_PORTSC_PRC | XHCI_PORTSC_PLC);
    if(change_flags)
    {
        pcidev_outl(xhci, XHCOP_PORTSC(i), dword);
        dword = pcidev_inl(xhci, XHCOP_PORTSC(i));
    }

    // a device is connected and enabled
    if((dword & XHCI_PORTSC_CCS) && (dword & XHCI_PORTSC_PED))
    {
        if(xhci->slot_for_port[i].slot == 0xFF)
        {
            kernel_mutex_lock(&(xhci->cmdring_lock));

            printk("xhci: enumerating device on port %u\n", i + 1);

            xhci->slot_for_port[i].cmd = xhci_send_cmd_to_host(xhci, 0, 0, 0, (TRB_TYPE_ENABLE_SLOT << 10));
            __sync_synchronize(); 
            pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
            wait_on_doorbell(xhci); 

            kernel_mutex_unlock(&(xhci->cmdring_lock));

            // at this point, the EINT interrupt has fired, xhci_handle_events() has parsed
            // the CMD_COMPLETION TRB, and xhci->slot_for_port[i].slot contains the slot id
            unsigned int allocated_slot = xhci->slot_for_port[i].slot;

            if(allocated_slot == 0 || allocated_slot == 0xFF)
            {
                printk("xhci: failed to obtain slot for port %u\n", i + 1);
                xhci->slot_for_port[i].cmd = NULL;
                return;
            }

            printk("xhci: port %u successfully mapped to slot %u\n", i + 1, allocated_slot);

            // reset and configure slot
            reset_slot(xhci, allocated_slot);
            xhci->ports[i].flags |= XHCI_PORT_FLAG_ENABLED;
            xhci->ports[i].flags |= XHCI_PORT_FLAG_CONNECTED;

            uint8_t speed = (dword >> 10) & 0x0F;
            volatile struct xhci_input_context_t *ic = xhci->inputcontext[allocated_slot - 1];
            volatile struct xhci_endpoint_context_t *ec = ic->dev.endpoint;

            ic->ctrl.A = (1 << 0) | (1 << 1);
            ic->ctrl.D = 0;
            ic->dev.slot.speed = speed;
            ic->dev.slot.devaddr = 0;

            if(speed == USB_SPEED_LOW || speed == USB_SPEED_FULL)
            {
                ec[0].maxpktsz = 8;
            }
            else if(speed == USB_SPEED_HIGH)
            {
                ec[0].maxpktsz = 64;
            }
            else
            {
                ec[0].maxpktsz = 512;
            }

            printk("xhci: issuing Address Device command for slot %u\n", allocated_slot);

            kernel_mutex_lock(&(xhci->cmdring_lock));

            cmd_address_device(xhci, allocated_slot, 0);
            __sync_synchronize();
            pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
            wait_on_doorbell(xhci);

            kernel_mutex_unlock(&(xhci->cmdring_lock));

            kernel_mutex_lock(&(xhci->enum_queue.queue_lock));
            
            uint32_t next_head = (xhci->enum_queue.head + 1) % XHCI_ENUM_QUEUE_SIZE;

            if(next_head != xhci->enum_queue.tail)
            {
                __sync_add_and_fetch(&(xhci->active_enum_jobs), 1);

                xhci->enum_queue.jobs[xhci->enum_queue.head].port_index = i;
                xhci->enum_queue.jobs[xhci->enum_queue.head].speed = speed;
                xhci->enum_queue.head = next_head;
            }
            else
            {
                printk("xhci: enum job queue overflow!\n");
            }
            
            kernel_mutex_unlock(&(xhci->enum_queue.queue_lock));
            unblock_kernel_task(xhci->enum_task);
        }
    }
    // a device is removed
    else if(!(dword & XHCI_PORTSC_CCS))
    {
        unsigned int active_slot = xhci->slot_for_port[i].slot;

        if(active_slot != 0xFF)
        {
            kernel_mutex_lock(&(xhci->cmdring_lock));

            printk("xhci: device detached from port %u. freeing slot %u\n", i + 1, active_slot);

            xhci_send_cmd_to_host(xhci, 0, 0, 0, (TRB_TYPE_DISABLE_SLOT << 10) | (active_slot << 24));
            __sync_synchronize();
            pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
            wait_on_doorbell(xhci);

            kernel_mutex_unlock(&(xhci->cmdring_lock));

            xhci->ports[i].flags &= ~(XHCI_PORT_FLAG_ENABLED | XHCI_PORT_FLAG_CONNECTED);
            A_memset((void *)xhci->devcontext[active_slot - 1], 0, sizeof(struct xhci_dev_context_t));

            for(j = 0; j < XHCI_MAX_ENDPOINTS - 1; j++)
            {
                volatile struct xhci_trb_t *trb = xhci->trb[active_slot - 1][j];
                A_memset((void *)trb, 0, PAGE_SIZE / 2);
                xhci->slots[active_slot - 1].endpoint[j].enqptr = trb;
                xhci->slots[active_slot - 1].endpoint[j].deqptr = trb;
                xhci->slots[active_slot - 1].endpoint[j].transring_pcs = 1;
            }

            usb = xhci->ports[i].usb;

            if(usb && usb->type == USB_TYPE_XHCI)
            {
                xhci->ports[i].usb = NULL;
                xhci_free_addr((void *)xhci, usb->num);
                usb_destroy_dev((struct usb_dev_t *)usb);
            }

            xhci->slot_for_port[i].slot = 0xFF;
        }
    }
}


void xhci_bottom_half_worker(void *arg)
{
    volatile struct xhci_dev_t *xhci = (volatile struct xhci_dev_t *)arg;
    struct xhci_deferred_event_t local_ev = { 0, };

    while(1)
    {
        volatile int has_event = 0;

        if(xhci->deferred_queue.head != xhci->deferred_queue.tail)
        {
            local_ev = xhci->deferred_queue.events[xhci->deferred_queue.tail];
            xhci->deferred_queue.tail = (xhci->deferred_queue.tail + 1) % XHCI_DEFERRED_EVENT_QUEUE_SIZE;
            has_event = 1;
        }

        if(has_event)
        {
            uint8_t type = (local_ev.dword4 >> 10) & 0x3F;
            //printk("xhci_bottom_half_worker: type 0x%x\n", type);

            if(type == TRB_TYPE_PORT_STSCHG)
            {
                uint8_t hardware_port = (local_ev.dword1 >> 24) & 0xFF;

                if(hardware_port > 0 && hardware_port <= xhci->port_count)
                {
                    xhci_process_single_port(xhci, hardware_port - 1);
                }
            }
            else if(type == TRB_TYPE_TRANSFER)
            {
                uint8_t slot = ((local_ev.dword4 >> 24) & 0xFF) - 1;
                uint8_t dci = ((local_ev.dword4 >> 16) & 0x1F);
                uint8_t ccode = ((local_ev.dword3 >> 24) & 0xFF);
                volatile struct xhci_endpoint_t *ep = &(xhci->slots[slot].endpoint[dci - 1]);

                //printk("xhci_bottom_half_worker: slot %d, dci %d, ccode %d\n", slot, dci, ccode);

                __atomic_store_n(&(ep->tpending), 0, __ATOMIC_SEQ_CST);
                __atomic_store_n(&(ep->terr), ccode, __ATOMIC_SEQ_CST);

                // Handle error state recovery (Babbles/Stalls)
                // See Section 6.4.5 and Table 6-90, page 507
                if(((ccode == 3) || (ccode == 6)) && 
                   (xhci->devcontext[slot]->endpoint[0].state == 1) && 
                   (xhci->devcontext[slot]->slot.state == 3))
                {
                    kernel_mutex_lock(&(xhci->cmdring_lock));

                    xhci_send_cmd_to_host(xhci, 0, 0, 0, 
                                                (TRB_TYPE_RESET_ENDPOINT << 10) |
                                                (dci << 16) |
                                                ((slot + 1) << 24));
                    __sync_synchronize();
                    pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
                    wait_on_doorbell(xhci);

                    uintptr_t p = (local_ev.dword1 | ((uintptr_t)local_ev.dword2 << 32)) + 
                                                    sizeof(struct xhci_trb_t);

                    xhci_send_cmd_to_host(xhci, 
                                          (p & 0xFFFFFFFF),
                                          ((p >> 32) & 0xFFFFFFFF),
                                          0,
                                          (TRB_TYPE_SET_TR_DQ << 10) | (dci << 16) | ((slot + 1) << 24));
                    __sync_synchronize();
                    pcidev_outl(xhci, XHCI_REG_DOORBELL(0), 0);
                    wait_on_doorbell(xhci);

                    kernel_mutex_unlock(&(xhci->cmdring_lock));

                    tick_delay(2);
                }

                selwakeup((struct selinfo *)&ep->select_channel);
            }
        }
        else
        {
            //set_task_waitchan(this_core->cur_task, &xhci->bh_task);
            //block_task_timeout(this_core->cur_task, 4);
            set_task_waitchan(this_core->cur_task, &xhci->bh_task);
            set_task_state(this_core->cur_task, TASK_SLEEPING);
            scheduler();
        }
    }
}


static void xhci_handle_events(volatile struct xhci_dev_t *xhci)
{
    volatile struct xhci_trb_t *ev;
    volatile unsigned int i;
    uint32_t type;
    uint32_t next_head;
    uintptr_t phys;

    ev = __atomic_load_n(&(xhci->evring_deqptr), __ATOMIC_SEQ_CST);

    while((__atomic_load_n(&ev->ctrl, __ATOMIC_SEQ_CST) & 1) == xhci->evring_ccs)
    {
        type = (ev->ctrl >> 10) & 0x3F;
        //printk("xhci_handle_events: ev->cycle %d, ccs %d, type %d\n", (ev->ctrl & 1), xhci->evring_ccs, type);

        if(type == TRB_TYPE_CMD_COMPLETION)
        {
            if(__atomic_load_n(&xhci->cmdpending, __ATOMIC_SEQ_CST) > 0)
            {
                __sync_sub_and_fetch(&(xhci->cmdpending), 1);
            }

            uint32_t slot = ((ev->ctrl >> 24) & 0xFF);

            if((ev->status >> 24) != 1)
            {
                switch_tty(1);
                printk("xhci_handle_events: slot 0x%x, ccode 0x%x\n", slot, (ev->status >> 24));
                kpanic("xhci: cmd completion error!\n");
            }

            for(i = 0; i < xhci->port_count; i++)
            {
                phys = (uintptr_t)xhci->slot_for_port[i].cmd - 
                       (uintptr_t)xhci->cmdring_base +
                       xhci->cmdring_base_phys;

                if(phys == ((uintptr_t)ev->param1 | ((uintptr_t)ev->param2 << 32)))
                {
                    __atomic_store_n(&xhci->slot_for_port[i].slot, slot, __ATOMIC_SEQ_CST);
                }
            }
        }
        else if(type == TRB_TYPE_TRANSFER || type == TRB_TYPE_PORT_STSCHG)
        {
            next_head = (xhci->deferred_queue.head + 1) % XHCI_DEFERRED_EVENT_QUEUE_SIZE;

            if(next_head != xhci->deferred_queue.tail)
            {
                volatile struct xhci_deferred_event_t *dest = 
                        &xhci->deferred_queue.events[xhci->deferred_queue.head];
                dest->dword1 = ev->param1;
                dest->dword2 = ev->param2;
                dest->dword3 = ev->status;
                dest->dword4 = ev->ctrl;

                xhci->deferred_queue.head = next_head;
            }
            else
            {
                printk("xhci: event deferral queue overflow!\n");
            }

            unblock_kernel_task(xhci->bh_task);
        }

        volatile struct xhci_trb_t *next_ev = ev + 1;

        if(next_ev == &xhci->evring_base[XHCI_EVENT_SEGSZ])
        {
            next_ev = xhci->evring_base;
            xhci->evring_ccs = !xhci->evring_ccs;
        }

        __atomic_store_n(&(xhci->evring_deqptr), next_ev, __ATOMIC_SEQ_CST);
        ev = next_ev;
    }

    phys = ((uintptr_t)ev - (uintptr_t)xhci->evring_base) + xhci->evring_base_phys;
    pcidev_outl(xhci, XHCI_REG_ERDP_LO(0), (uint32_t)(phys & 0xFFFFFFFF) | (1 << 3));
    pcidev_outl(xhci, XHCI_REG_ERDP_HI(0), (uint32_t)((phys >> 32) & 0xFFFFFFFF));
}


/*
 * IRQ callback function.
 */
int xhci_intr(struct regs *r, void *arg)
{
    UNUSED(r);

    struct pci_dev_t *pci = arg;
    volatile struct xhci_dev_t *xhci = first_xhci;
    volatile uint32_t dword;

    while(xhci)
    {
        if(xhci->pci == pci)
        {
            break;
        }

        xhci = xhci->next;
    }

    if(!xhci)
    {
        //printk("xhci_intr: not from here\n");
        return 0;
    }

    dword = pcidev_inl(xhci, XHCI_REG_HCOP + xHCOP_USBSTS);

    if(!(dword & XCHI_USBSTS_INTMASK))
    {
        // IRQ not from this device
        //printk("xhci_intr: dword 0\n");
        return 0;
    }

    //printk("xhci_intr: dword 0x%x\n", dword);
    pcidev_outl(xhci, XHCI_REG_HCOP + xHCOP_USBSTS, dword);

    if(dword & XCHI_USBSTS_HSE)
    {
        /*
         * TODO: Handle Host System errors
         */
    }

    if(dword & XCHI_USBSTS_EINT)
    {
        xhci_handle_events(xhci);
    }

    dword = pcidev_inl(xhci, XHCI_REG_IMAN(0));
    pcidev_outl(xhci, XHCI_REG_IMAN(0), dword | (1 << 0));

    return 1;
}


void xhci_wait_for_enum_complete(void)
{
    volatile struct xhci_dev_t *xhci = first_xhci;
    int total_pending_jobs;

    printk("xhci: waiting for device enumeration to complete\n");
    screen_refresh(NULL);

    while(xhci)
    {
        // loop and check if any commands, deferred bottom-half events,
        // or sequential device setups are still actively being processed
        do
        {
            total_pending_jobs = 0;
            total_pending_jobs += __atomic_load_n(&(xhci->cmdpending), __ATOMIC_SEQ_CST);
            total_pending_jobs += __atomic_load_n(&(xhci->active_enum_jobs), __ATOMIC_SEQ_CST);

            // also verify if there are unconsumed events sitting in the ring buffer
            if(xhci->deferred_queue.head != xhci->deferred_queue.tail)
            {
                total_pending_jobs++;
            }

            if(total_pending_jobs > 0)
            {
                tick_delay(2); 
            }
        } while (total_pending_jobs > 0);

        xhci = xhci->next;
    }

    printk("xhci: device enumeration done\n");
    screen_refresh(NULL);
}


static struct usb_ops_t xhci_ops =
{
    .setup_transfer = xhci_setup_transfer,
    .schedule_transfer = xhci_schedule_transfer,
    .wait_transfer = xhci_wait_transfer,
    .poll_transfer = xhci_poll_transfer,
    .delete_transfer = xhci_delete_transfer,
    .setup_transaction = xhci_setup_transaction,
    .in_transaction = xhci_in_transaction,
    .out_transaction = xhci_out_transaction,
    .free_transaction_data = xhci_free_usb_transaction_data,
    .get_next_addr = xhci_get_next_addr,
    .free_addr = xhci_free_addr,
    .update_endpoint_info = xhci_update_endpoint_info,
};

