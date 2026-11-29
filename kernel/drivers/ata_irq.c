/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2021, 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: ata_irq.c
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
 *  \file ata_irq.c
 *
 *  This file impelements the functions used by the kernel to send ATA
 *  (Advanced Technology Attachment) device requests and wait for IRQs.
 *  It also contains the ATA disk I/O function, disk_task_func(), which
 *  handles all ATA read/write requests.
 *  The rest of the ATA group of functions can be found in ata2.c and
 *  ata_rw.c.
 */

//#define __DEBUG

#include <errno.h>
#include <string.h>
#include <kernel/laylaos.h>
#include <kernel/task.h>
#include <kernel/asm.h>
#include <kernel/syscall.h>
#include <kernel/ata.h>
#include <kernel/pic.h>
#include <kernel/io.h>
#include <kernel/tty.h>

#define NR_REQUESTS         64

struct ata_request_t
{
    int write, err;
    struct ata_dev_s *dev;
    size_t lba;
    int numsects;
    volatile unsigned char irq, active;
    virtual_addr buf;
    volatile struct ata_request_t *next;
    long res;
    long (*func)(struct ata_dev_s *, virtual_addr);
                                      /**< if this request is being served by 
                                           a special function, this is a 
                                           pointer to the function */
};

volatile struct ata_request_t requests[NR_REQUESTS];
volatile struct ata_request_t *cur_request = NULL;
volatile struct kernel_mutex_t request_lock;

static void ata_do_request(void);


static inline void init_bufs(void)
{
    static int inited = 0;
    
    if(!inited)
    {
        inited = 1;
        memset((void *)requests, 0, sizeof(struct ata_request_t) * NR_REQUESTS);
        init_kernel_mutex(&request_lock);
    }
}


/*
 * Request an ATA I/O operation.
 */
long ata_add_req(struct ata_dev_s *dev,
                 size_t lba, int numsects,
                 virtual_addr buf, int write,
                 long (*func)(struct ata_dev_s *, virtual_addr))
{
    if(!dev || !numsects)
    {
        return -EINVAL;
    }

    // you have to either read into a buffer, or provide a function that
    // will handle the request
    if(!buf && !func)
    {
        return -EINVAL;
    }

    volatile struct ata_request_t req;
    int res;
    unsigned long long oticks = ticks;

    elevated_priority_lock(&request_lock);
    cur_request = &req;

    req.dev = dev;
    req.buf = buf;
    req.lba = lba;
    req.numsects = numsects;
    req.next = NULL;
    req.irq = 0;
    req.res = 0;
    req.write = write;
    req.err = 0;
    req.func = func;

    ata_do_request();

    res = req.res;
    cur_request = NULL;
    
    elevated_priority_unlock(&request_lock);
    //printk("ata_add_req: res %d\n", res);

    this_core->iowait += (ticks - oticks);

    return res ? -EIO : (long)(numsects * dev->bytes_per_sector);
}


static void ata_do_request(void)
{
    KDEBUG("ata_do_request:\n");
    
    if(cur_request == NULL)
    {
        return;
    }
    
    if(cur_request->func)
    {
        cur_request->res = cur_request->func(cur_request->dev,
                                             cur_request->buf);
    }
    else
    {
        if(!cur_request->write)
        {
            cur_request->res = ata_read_sectors(cur_request->dev,
                                                cur_request->numsects,
                                                cur_request->lba,
                                                cur_request->buf);
        }
        else
        {
            cur_request->res = ata_write_sectors(cur_request->dev,
                                                 cur_request->numsects,
                                                 cur_request->lba,
                                                 cur_request->buf);
        }
    }
}


volatile int irq15_counter = 0;

/*
 * Wait for a disk IRQ.
 */
int ide_wait_irq(void)
{
    KDEBUG("Waiting for IRQ\n");
    
    if(!cur_request)
    {
        kpanic("Waiting for IRQ but cur_request == NULL");
        empty_loop();
    }

    volatile unsigned char irq = cur_request->irq;
    volatile int timeout = 90000000;
    
    /*
     * There is a small window of time between checking ide_irq_invoked and 
     * the task sleeping, during which the IRQ can occur and we sleep
     * indefinitely. So instead of blocking the task, just wait for the IRQ
     * to happen, which should be soon anyway as the actual read/write is
     * being done in ide_access().
     */
    
    while(1)
    {
        sti();
        
        if(irq)
        {
            KDEBUG("no need to wait for IRQ\n");
            break;
        }
        
        if(--timeout == 0)
        {
            break;
        }
        
        KDEBUG("Still waiting!\n");

        //scheduler();

        irq = cur_request->irq;
    }
    
    if(cur_request->irq == 0)
    {
        extern uint64_t ioapic_get_redirect_ent(int index, uint8_t irq);
        extern int ioapic_count;
        uint64_t pin15 = (ioapic_count > 0) ? ioapic_get_redirect_ent(0, 15) : 0;

        volatile uint8_t status = inb(cur_request->dev->bmide +
                                      ATA_BUS_MASTER_REG_STATUS);
        uint8_t missed_irq = (status & ATA_IRQ_PENDING);

        switch_tty(1);
        printk("!!! cpu[%d] status=0x%x missed_irq=%d IRQ=%d base=0x%x ctrl=0x%x bmide=0x%x type=%d dma=%d\n",
               this_core->cpuid, status, missed_irq, cur_request->dev->irq,
               cur_request->dev->base, cur_request->dev->ctrl, cur_request->dev->bmide,
               cur_request->dev->type, cur_request->dev->uses_dma);
        printk("!!! dev_st=0x%x dev_err=0x%x ioapic0_pin15=0x%016llx\n",
               inb(cur_request->dev->base + ATA_REG_STATUS),
               inb(cur_request->dev->base + ATA_REG_ERR),
               (unsigned long long)pin15);
        printk("!!! irq15_counter=%d\n", irq15_counter);
        kpanic("****\n");

        status = (ATA_DMA_ERROR | ATA_IRQ_PENDING);
        outb(cur_request->dev->bmide + ATA_BUS_MASTER_REG_STATUS, status);

        // delay for 400 nanoseconds
        ata_delay(cur_request->dev->ctrl + ATA_REG_ALT_STATUS);

        // read the device status register
        status = inb(cur_request->dev->base + ATA_REG_STATUS);

        return missed_irq ? 0 : -EAGAIN;
    }

    __atomic_fetch_sub(&cur_request->irq, 1, __ATOMIC_SEQ_CST);
    KDEBUG("cur_request->irq %d\n", cur_request->irq);

    return cur_request->err;
}


/*
 * Disk IRQ callback function.
 */
int ide_irq_callback(struct regs *r, void *arg)
{
    UNUSED(arg);
    volatile uint8_t int_no = (r->int_no & 0xFF);

    if(int_no == 15) irq15_counter++;

    if(!cur_request)
    {
        switch_tty(1);
        printk("cpu[%d] Unexpected IRQ %d\n", this_core->cpuid, int_no - 32);
        kpanic("****\n");
        return 0;
    }
    
    // check if the IRQ came from this device
    volatile uint8_t status = inb(cur_request->dev->bmide +
                                  ATA_BUS_MASTER_REG_STATUS);
    int_no = cur_request->dev->irq;

    // reset the Start/Stop bit if using DMA and not PATAPI drive
    if(cur_request->dev->uses_dma && !(cur_request->dev->type & 1))
    {
        if(!(status & ATA_IRQ_PENDING))
        {
            switch_tty(1);
            printk("cpu[%d] IRQ %d not from this device\n", this_core->cpuid, int_no - 32);
            kpanic("****\n");
            // IRQ not coming from this device
            return 0;
        }
    
        uint8_t cmd = inb(cur_request->dev->bmide +
                          ATA_BUS_MASTER_REG_COMMAND);

        cmd &= ~ATA_DMA_START;
        outb(cur_request->dev->bmide + ATA_BUS_MASTER_REG_COMMAND, cmd);
        
        if(status & ATA_DMA_ERROR)
        {
            __atomic_store_n(&cur_request->err, -EIO, __ATOMIC_SEQ_CST);
        }
        else
        {
            __atomic_store_n(&cur_request->err, 0, __ATOMIC_SEQ_CST);
        }

        // clear the ERR and IRQ flags
        status |= (ATA_DMA_ERROR | ATA_IRQ_PENDING);
        outb(cur_request->dev->bmide + ATA_BUS_MASTER_REG_STATUS, status);
    }
    else
    {
        // PIO / ATAPI commands may not set ATA_IRQ_PENDING on bmide;
        // acknowledge via the device status register
        if(status & ATA_IRQ_PENDING)
        {
            outb(cur_request->dev->bmide + ATA_BUS_MASTER_REG_STATUS,
                 status | ATA_IRQ_PENDING);
        }
    }

    // delay for 400 nanoseconds
    ata_delay(cur_request->dev->ctrl + ATA_REG_ALT_STATUS);

    // read the device status register
    status = inb(cur_request->dev->base + ATA_REG_STATUS);

    __atomic_fetch_sub(&cur_request->numsects, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&cur_request->err, 0, __ATOMIC_SEQ_CST);

    volatile uintptr_t s = int_off();

    __atomic_fetch_add(&cur_request->irq, 1, __ATOMIC_SEQ_CST);

    int_on(s);

    return 1;
}

