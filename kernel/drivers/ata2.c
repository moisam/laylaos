/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2021, 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: ata2.c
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
 *  \file ata2.c
 *
 *  This file impelements the functions used by the kernel to identify ATA
 *  (Advanced Technology Attachment) devices, initialize them, and identify 
 *  disk partitions.
 *  This file handles both PATA and PATAPI (DVD or CD-ROM) devices.
 *  The rest of the ATA group of functions can be found in ata_irq.c and
 *  ata_rw.c.
 */

//#define __DEBUG

#include <errno.h>
#include <string.h>
#include <sys/hdreg.h>
#include <kernel/laylaos.h>
#include <kernel/vfs.h>
#include <kernel/ata.h>
#include <kernel/pci.h>
#include <kernel/pic.h>
#include <kernel/io.h>
#include <kernel/dev.h>
#include <kernel/ahci.h>
#include <kernel/loop.h>
#include <kernel/loop_internal.h>
#include <kernel/cdrom.h>
#include <kernel/syscall.h>
#include <kernel/blkpg.h>
#include <mm/kheap.h>
#include <mm/dma.h>
#include <kernel/gpt_mbr.h>
#include <fs/procfs.h>
#include <fs/devfs.h>

unsigned char ide_buf[2048] = { 0, };

char *psstr[] = { "Primary", "Secondary" };
char *msstr[] = { "master", "slave" };

struct ata_devtab_s tab1 = {0,};     // for devices with maj == 3
struct ata_devtab_s tab2 = {0,};     // for devices with maj == 22
volatile struct kernel_mutex_t atatab_lock = {0,};

char *dev_type_str[] =
{
    "PATA",
    "PATAPI",
    "SATA",
    "SATAPI",
    "UNKNOWN",
};

struct handler_t ide_irq_handler =
{
    .handler = ide_irq_callback,
    .handler_arg = 0,
};


// function prototypes

int reset_finished(uint16_t iobase, uint8_t drv);
void ata_setup_controller(uint16_t iobase, uint16_t ctrl, uint16_t bmide,
                          uint8_t irq, uint8_t ps,
                          uint8_t *master, uint8_t *slave);
int ata_identify(struct ata_dev_s *dev);
void ata_setup_device(uint16_t iobase,
                      uint16_t ctrl, uint16_t bmide, uint8_t irq,
                      uint8_t ps, uint8_t ms);
int ata_cmd(struct ata_dev_s *dev, unsigned int cmd,
            unsigned int feat, unsigned int sects);

void ata_register_dev(void *dev, struct parttab_s *part, int n);
static int read_sector_direct(void *__dev, uintptr_t phys_buf, uintptr_t virt_buf, uint32_t lba);


static inline size_t disk_size_in_bytes(struct ata_dev_s *dev)
{
    return dev->size ? dev->size : (dev->sectors * dev->bytes_per_sector);
}


static inline size_t disk_size_in_sectors(struct ata_dev_s *dev)
{
    return dev->size ? (dev->size / dev->bytes_per_sector) : dev->sectors;
}


/*
 * Initialise disk devices.
 */
void ata_init(struct pci_dev_t *pci)
{
	/*
	 * See: https://wiki.osdev.org/PCI_IDE_Controller
	 */

    int i;
    unsigned int bar[6];
    uint8_t master, slave;
    uint8_t irq = pci_config_read(pci, 0x3c) & 0xff;

    for(i = 0; i < 6; i++)
    {
        bar[i] = pci->bar[i] & 0xFFFFFFFC;
    }

	if((pci->prog_if & 1) == 0)  /* Primary operating in legacy ISA mode */
	{
	    bar[0] = 0x1F0;
	    bar[1] = 0x3F6;
	    pci->irq[0] = 14;
	}
	else                         /* Native PCI mode */
    {
        pci->irq[0] = irq;
    }

	if((pci->prog_if & 4) == 0)  /* Secondary operating in legacy ISA mode */
	{
	    KDEBUG("1 pci->prog_if = 0x%x\n", pci->prog_if);
        bar[2] = 0x170;
        bar[3] = 0x376;
        pci->irq[1] = 15;
	}
	/*
	 * Native mode uses same IRQ for both 1ry & 2ry channels.
	 */
	else                         /* Native PCI mode */
    {
	    KDEBUG("2 pci->prog_if = 0x%x\n", pci->prog_if);
        pci->irq[1] = irq;
    }
    
    pci_enable_busmastering(pci);


    // setup primary IDE controller
    ata_setup_controller(bar[0], bar[1], bar[4], pci->irq[0], 1,
                         &master, &slave);
    
    // setup secondary IDE controller
    ata_setup_controller(bar[2], bar[3], bar[4] + 8, pci->irq[1], 0,
                         &master, &slave);
}


int reset_finished(uint16_t iobase, uint8_t drv)
{
    int i = 50000;
    volatile uint8_t status;
    
    outb(iobase + ATA_REG_DRVHD, drv);
    ata_delay(iobase + ATA_REG_STATUS);
    
    while(--i)
    {
        status = inb(iobase + ATA_REG_STATUS);
        
        if((status & ATA_SR_BUSY) == 0)
        {
            return 1;
        }
    }
    
    // timed out
    return 0;
}


void ata_setup_controller(uint16_t iobase, uint16_t ctrl, uint16_t bmide,
                          uint8_t irq, uint8_t ps,
                          uint8_t *master, uint8_t *slave)
{
	*master = IDE_UNKNOWN;
	*slave = IDE_UNKNOWN;

    // register IRQ handler
    struct handler_t *h = irq_handler_alloc(ide_irq_callback, 0, "ide");
    register_interrupt_handler(irq + 32, h);
	
	// disable IRQs
	outb(ctrl + ATA_REG_CONTROL, NIEN);
	
	// reset controller
	outb(ctrl + ATA_REG_CONTROL, SRST | NIEN);
    ata_delay(iobase + ATA_REG_STATUS);
	outb(ctrl + ATA_REG_CONTROL, NIEN);
    ata_delay(iobase + ATA_REG_STATUS);

    // wait for devices to finish
    if(!reset_finished(iobase, 0x00))
    {
        printk("ata: timed out waiting for master hdd to reset\n");
        *master = 0;
    }

    if(!reset_finished(iobase, 0x10))
    {
        printk("ata: timed out waiting for slave hdd to reset\n");
        *slave = 0;
    }
    
    // identify devices
    if(*master)
    {
        ata_setup_device(iobase, ctrl, bmide, irq, ps, 1);
    }

    if(*slave)
    {
        ata_setup_device(iobase, ctrl, bmide, irq, ps, 0);
    }


    // enable IRQs
    enable_irq(irq, 0);
	outb(ctrl + ATA_REG_CONTROL, 0x00);
    ata_delay(iobase + ATA_REG_STATUS);
    KDEBUG("ata_setup_controller: enabled IRQ %d\n", irq);
    //__asm__("xchg %%bx, %%bx"::);
}


void ata_get_blocksz(struct ata_dev_s *dev, uint8_t *ide_buf)
{
    dev->heads = U32(ide_buf, ATA_IDENT_HEADS);
    dev->cylinders = U32(ide_buf, ATA_IDENT_CYLINDERS);
    dev->sectors = U32(ide_buf, ATA_IDENT_SECTORS);

    // ATA specification says word 5 is obsolete. It contains valid
    // information (physical block size) in emulators, but not when I
    // tested the code on real hardware.
    dev->bytes_per_sector = U16(ide_buf, ATA_IDENT_BYTES_PER_SECTOR);

    // In this case, we need to get the physical/logical sector size 
    // information from words 106 & 107
    if(dev->bytes_per_sector == 0)
    {
        dev->physlog = U16(ide_buf, ATA_IDENT_LOGICSECTSZ);

        // If bit 14 is set and bit 15 is clear, this word contains valid info
        if((dev->physlog & 0xC000) == 0x4000)
        {
            // If bit 12 is set, sector size is > 256 words and can be found in
            // words 117 & 118. Otherwise, sector size is the default 256 words.
            if(dev->physlog & 0x1000)
            {
                dev->bytes_per_sector = U32(ide_buf, (117 * 2));
                dev->bytes_per_sector *= 2;
            }
            else
            {
                dev->bytes_per_sector = 512;
            }
        }
    }

    // If the above fails, fallback to the default 512 bytes
    if(dev->bytes_per_sector == 0)
    {
        dev->bytes_per_sector = 512;
    }

    //printk("block_len = %lu\n", dev->bytes_per_sector);

    if(dev->commandsets & (1 << 26))
    {
        // device uses 48bit addressing
        dev->size = U64(ide_buf, ATA_IDENT_MAX_LBA_EXT);
        //printk("    Uses 48bit LBA, size = %luMB\n", dev->size / 1024 / 2);
    }
    else
    {
        // device uses CHS or 28bit addressing
        dev->size = U32(ide_buf, ATA_IDENT_MAX_LBA);
        //printk("    Uses 28bit LBA/CHS, size = %luMB\n", dev->size / 1024 / 2);
    }

    dev->size *= dev->bytes_per_sector;
}


static int send_identify_cmd(struct ata_dev_s *dev, unsigned char *buf)
{
    unsigned int slavebit = MS(dev);
    uint8_t ch, cl;
    int type = IDE_UNKNOWN;
    volatile uint8_t status;
    int res, err;
    int i;

    // select device
    outb(dev->base + ATA_REG_FEATURE, 0);
    outb(dev->base + ATA_REG_DRVHD, (slavebit << 4));
    
    ata_delay(dev->base + ATA_REG_STATUS);

    //delay for 400 nanoseconds
    /*
    for(i = 0; i < 16; i++)
    {
        status = inb(dev->base + ATA_REG_STATUS);
    }
    */

    // send ATA IDENTIFY command
    outb(dev->base + ATA_REG_COMMAND, ATA_CMD_IDENTIFY);

    // wait for drive to be ready
    //ata_wait(dev, ATA_SR_DRQ, TIMEOUT_DRQ);
    
    i = 0;
    
    while(((status = inb(dev->base + ATA_REG_STATUS)) & ATA_SR_BUSY) &&
          (i < TIMEOUT_DRQ))
    {
        i++;
    }
    
    res = inb(dev->base + ATA_REG_STATUS);
    err = (res & ATA_SR_ERR);
    
    /*
    if((res = ata_wait(dev, ATA_SR_DRQ, TIMEOUT_DRQ)) != 0)
    {
        KDEBUG("ata_identify: 1 - res %d\n", res);
        return res;
    }
    */

    cl = inb(dev->base + ATA_REG_TRACKLSB);
    ch = inb(dev->base + ATA_REG_TRACKMSB);

    //printk("ata_identify: 2 - cl 0x%x, ch 0x%x, res 0x%x, err 0x%x\n", cl, ch, res, err);
    //__asm__ ("xchg %%bx, %%bx"::);

    if(cl == 0x14 && ch == 0xEB)
    {
        err = 0;
        type = IDE_PATAPI;
    }
    else if(cl == 0x69 && ch == 0x96)
    {
        err = 0;
        type = IDE_SATAPI;
    }
    else if(cl == 0x00 && ch == 0x00 && res != 0x00)
    {
        type = IDE_PATA;
    }
    else if(cl == 0x3C && ch == 0xC3)
    {
        type = IDE_SATA;
    }
    else
    {
        return IDE_ERROR;    // unknown type
    }

    if(err)
    {
        return IDE_ERROR;    // unknown type
    }

    if(type & 1)    // ATAPI
    {
        outb(dev->base + ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
        ata_delay(dev->base + ATA_REG_STATUS);
    }

    // read the identification space
    insl(dev->base + ATA_REG_DATA, buf, 128);

    return type;
}


void ata_parse_identify_data(struct ata_dev_s *dev, unsigned char *buf)
{
    int l;

    // read device parameters
    dev->sign = U16(buf, ATA_IDENT_DEVICETYPE);
    dev->capabilities = U16(buf, ATA_IDENT_CAPABILITIES);
    dev->commandsets =  U32(buf, ATA_IDENT_COMMANDSETS);

    // string indicating device model
    for(l = ATA_IDENT_MODEL; l < (ATA_IDENT_MODEL + 40); l += 2)
    {
	    dev->model[l - ATA_IDENT_MODEL] = buf[l + 1];
	    dev->model[(l + 1) - ATA_IDENT_MODEL] = buf[l];
    }
    
    dev->model[40] = 0;

    for(l = ATA_IDENT_SERIAL; l < (ATA_IDENT_SERIAL + 20); l += 2)
    {
	    dev->serial[l - ATA_IDENT_SERIAL] = buf[l + 1];
	    dev->serial[(l + 1) - ATA_IDENT_SERIAL] = buf[l];
    }
    
    dev->serial[20] = 0;

    for(l = 46; l < 54; l += 2)
    {
	    dev->firmware[l - 46] = buf[l + 1];
	    dev->firmware[(l + 1) - 46] = buf[l];
    }
    
    dev->firmware[8] = 0;

    if(dev->type & 1)    // (S)ATAPI
    {
        dev->size = 0;
        dev->bytes_per_sector = ATAPI_SECTOR_SIZE;

        /*
        uint16_t commandsets =  U32(buf, 166);
        printk("    Capabilities = 0x%x, Commandsets = 0x%x:0x%x\n",
                dev->capabilities, dev->commandsets, commandsets);
        screen_refresh(NULL);
        __asm__ __volatile__("xchg %%bx, %%bx"::);
        for(;;);
        */
    }
    /* read (S)ATA device capacity */
    else
    {
        ata_get_blocksz(dev, buf);
    }
}


int ata_identify(struct ata_dev_s *dev)
{
    int type;
    uint16_t valid, udma;

    if((type = send_identify_cmd(dev, ide_buf)) == IDE_ERROR)
    {
        return -EIO;
    }

    dev->type = type;
    ata_parse_identify_data(dev, ide_buf);

	/*
	 * Determine UDMA mode
	 */

    valid = U16(ide_buf, ATA_IDENT_FIELDVALID);
    udma = U16(ide_buf, ATA_IDENT_UDMA_MODE);
    
    if((valid & 4) && (udma & (udma >> 8) & 0x3F))
    {
        if((udma >> 13) & 1)
        {
            dev->uses_dma = 6;      // mode 5 -- UDMA 100
        }
        else if((udma >> 12) & 1)
        {
            dev->uses_dma = 5;      // mode 4 -- UDMA 66
        }
        else if((udma >> 11) & 1)
        {
            dev->uses_dma = 4;      // mode 3 -- UDMA 44
        }
        else if((udma >> 10) & 1)
        {
            dev->uses_dma = 3;      // mode 2 -- UDMA 33
        }
        else if((udma >> 9) & 1)
        {
            dev->uses_dma = 2;      // mode 1 -- UDMA 25
        }
        else
        {
            dev->uses_dma = 1;      // mode 0 -- UDMA 16
        }
    }
    /*
    else
    {
        dev->uses_dma = (pci->prog_if & (1 << 7)) ? 1 : 0;
    }
    */

    if(dev->uses_dma && ata_dma_init(dev) != 0)
    {
        dev->uses_dma = 0;
    }
    
    //dev->uses_dma = 0;

   	printk("  %s %s exists and is %s\n", psstr[PS(dev)], msstr[MS(dev)],
   	                dev_type_str[type == 0xFF ? 4 : type]);
    printk("    Model = %s\n", dev->model);
    printk("    Serial = %s, ", dev->serial);
    printk("Firmware = %s\n", dev->firmware);

    if(!(type & 1))    // ATA
    {
        printk("    Capacity = %luMB\n", dev->size / 1024 / 1024);
    }
    
    return 0;
}


void ata_setup_device(uint16_t iobase,
                      uint16_t ctrl, uint16_t bmide, uint8_t irq,
                      uint8_t ps, uint8_t ms)
{
    struct ata_dev_s *dev;
    uint8_t status;
    
    if(!(dev = kmalloc(sizeof(struct ata_dev_s))))
    {
        kpanic("Insufficient memory to initialise IDE disk\n");
        empty_loop();
    }

	memset(dev, 0, sizeof(struct ata_dev_s));
	dev->base = iobase;
	dev->ctrl = ctrl;
	dev->bmide = bmide;
	dev->nien = 0;
	dev->irq = irq;
    dev->masterslave = ((!ps) * 2) + !ms;
    //dev->type = type;

	// identify
	if(ata_identify(dev) != 0)
	{
	    printk("ata: cannot identify %s %s - skipping\n",
	           psstr[PS(dev)], msstr[MS(dev)]);
	    kfree(dev);
	    return;
	}

    if(!(dev->identify = kmalloc(512)))
	{
	    printk("ata: insufficient memory to identify %s %s\n",
	           psstr[PS(dev)], msstr[MS(dev)]);
	}
	else
	{
	    memcpy(dev->identify, ide_buf, 512);
	}

    // add the new device
    ata_register_dev(dev, NULL, 0);
    
    // if PATA or SATA, read the MBR
    if((dev->type & 1) == 0)
    {
        //ata_read_mbr(dev);
        read_disk_mbr("ata", dev, dev->bytes_per_sector, read_sector_direct, ata_register_dev);
    }

	// enable UDMA if the device supports it
	// do this AFTER reading the MBR, to simplify the MBR-reading logic
	if(dev->uses_dma)
	{
	    // enable UDMA in bus master status register
	    status = inb(dev->bmide + ATA_BUS_MASTER_REG_STATUS);
	    outb(dev->bmide + ATA_BUS_MASTER_REG_STATUS,
	                status | (ms ? 0x20 : 0x40));

	    // enable UDMA in IDE controller
	    if(ata_cmd(dev, ATA_CMD_SET_FEATURES, ATA_FEAT_XFER_MODE,
	               (ATA_XFER_MODE_UDMA | (dev->uses_dma - 1))) != 0)
        {
            printk("ata: failed to set UDMA mode\n");
            dev->uses_dma = 0;
        }
	}
}


int ata_cmd(struct ata_dev_s *dev, unsigned int cmd,
            unsigned int feat, unsigned int sects)
{
    unsigned int slavebit = MS(dev);
    int res;

    // send command
    outb(dev->base + ATA_REG_FEATURE, feat);
    outb(dev->base + ATA_REG_SECTORCNT, sects);
    outb(dev->base + ATA_REG_DRVHD, (slavebit << 4));
    outb(dev->base + ATA_REG_COMMAND, cmd);

    // wait for data
    if((res = ata_wait(dev, ATA_SR_DRDY, TIMEOUT_DRDY)) != 0)
    {
        printk("  Skipping disk with error status\n");
        return res;
    }
    
    return 0;
}


static void add_ata_dev(struct ata_dev_s *tmp, struct parttab_s *part,
                        int maj, int min)
{
    struct ata_devtab_s *tab = (maj == 3) ? &tab1 : &tab2;

    kernel_mutex_lock(&atatab_lock);

    tab->dev[min] = tmp;
    tab->part[min] = part;

    kernel_mutex_unlock(&atatab_lock);
}


static void remove_ata_dev(int maj, int min)
{
    struct ata_devtab_s *tab = (maj == 3) ? &tab1 : &tab2;
    struct parttab_s *part;

    kernel_mutex_lock(&atatab_lock);

    tab->dev[min] = NULL;
    part = tab->part[min];
    tab->part[min] = NULL;

    kernel_mutex_unlock(&atatab_lock);

    if(part)
    {
        kfree(part);
    }
}


void ata_register_dev(void *__dev, struct parttab_s *part, int n)
{
    struct ata_dev_s *dev = __dev;
    char name[] = { 'h', 'd', '?', '\0', '\0', '\0' };
    static char d[] = { 'a', 'b', 'c', 'd' };   // 3rd letter in name
    static int majs[] = { 3, 3, 22, 22 };       // maj for primary/secondary
                                                // master/slave
    static int mins[] = { 0, 64, 0, 64 };       // min for primary/secondary
                                                // master/slave
    int i = dev->masterslave;
    int min;
    
    if(i < 0 || i > 3)
    {
        kpanic("invalid IDE device id\n");
    }
    
    min = mins[i];
    name[2] = d[i];
    
    // add partition number if needed
    if(part)
    {
        int j = 3;

        if(n >= 10)
        {
            name[j++] = '0' + (int)(n / 10);
        }

        name[j] = '0' + (int)(n % 10);
        min += n;
    }

    KDEBUG("ata_register_dev: %s, 0x%x\n", name, TO_DEVID(majs[i], min));
    //empty_loop();
    
    add_dev_node(name, TO_DEVID(majs[i], min), (S_IFBLK | 0664));
    add_ata_dev(dev, part, majs[i], min);

    // if PATAPI, add a cdrom device node
    if(dev->type & 1)
    {
        add_cdrom_device(TO_DEVID(majs[i], min), (S_IFBLK | 0664));
    }
}


/*
 * Read the given device's GUID Partition Table (GPT).
 *
 * For details on GPT partition table format, see:
 *    https://wiki.osdev.org/GPT
 */
int read_disk_gpt(char *module, void *dev, size_t bytes_per_sector,
                  int (*read_sector)(void *, uintptr_t, uintptr_t, uint32_t),
                  void (*register_dev)(void *, struct parttab_s *, int),
                  uintptr_t phys_buf, uintptr_t virt_buf)
{
    int dev_index, res;
    uint32_t gpthdr_lba = 0, off;
    uint32_t gptent_lba = 0, gptent_count = 0, gptent_sz = 0;
    struct gpt_part_entry_t *ent;
    struct parttab_s *part;

    // Sector 0 has already been read for us.
    if((gpthdr_lba = get_gpthdr_lba((unsigned char *)virt_buf)) == 0)
    {
        // This shouldn't happen
        printk("%s: failed to get GPT header LBA\n", module);
        return -EIO;
    }

    // Read the Partition Table Header
    if((res = read_sector(dev, phys_buf, virt_buf, gpthdr_lba)) < 0)
    {
        printk("%s: failed to read GPT (err %d)\n", module, res);
        return res;
    }

    // Verify GPT signature
    if(!valid_gpt_signature((unsigned char *)virt_buf))
    {
        printk("%s: skipping disk with invalid GPT signature\n", module);
        return -EIO;
    }

    // Get partition entry starting lba, entry size and count
    gptent_lba = get_dword((unsigned char *)virt_buf + 0x48);
    gptent_count = get_dword((unsigned char *)virt_buf + 0x50);
    gptent_sz = get_dword((unsigned char *)virt_buf + 0x54);
    /*
    gptent_count = 
            ((unsigned char *)virt_buf)[0x50] | 
            (((unsigned char *)virt_buf)[0x51] << 8) |
            (((unsigned char *)virt_buf)[0x52] << 16) | 
            (((unsigned char *)virt_buf)[0x53] << 24);
    gptent_sz = 
            ((unsigned char *)virt_buf)[0x54] | 
            (((unsigned char *)virt_buf)[0x55] << 8) |
            (((unsigned char *)virt_buf)[0x56] << 16) | 
            (((unsigned char *)virt_buf)[0x57] << 24);
    */

    off = 0;
    dev_index = 1;

    /*
    printk("%s: gpthdr_lba %x\n", module, gpthdr_lba);
    printk("%s: gptent_lba %x (%x %x %x %x %x %x %x %x)\n", module, gptent_lba, 
            ((unsigned char *)virt_buf)[0x48], ((unsigned char *)virt_buf)[0x49],
            ((unsigned char *)virt_buf)[0x4a], ((unsigned char *)virt_buf)[0x4b],
            ((unsigned char *)virt_buf)[0x4c], ((unsigned char *)virt_buf)[0x4d],
            ((unsigned char *)virt_buf)[0x4e], ((unsigned char *)virt_buf)[0x4f]);
    printk("%s: gptent_count %x (%x %x %x %x)\n", module, gptent_count, 
            ((unsigned char *)virt_buf)[0x50], ((unsigned char *)virt_buf)[0x51],
            ((unsigned char *)virt_buf)[0x52], ((unsigned char *)virt_buf)[0x53]);
    printk("%s: gptent_sz %x (%x %x %x %x)\n", module, gptent_sz, 
            ((unsigned char *)virt_buf)[0x54], ((unsigned char *)virt_buf)[0x55],
            ((unsigned char *)virt_buf)[0x56], ((unsigned char *)virt_buf)[0x57]);
    */

    printk("%s: found GPT with 0x%x entries (entsz 0x%x)\n", module, gptent_count, gptent_sz);

    // Read the first set of partition entries
    if((res = read_sector(dev, phys_buf, virt_buf, gptent_lba)) < 0)
    {
        printk("%s: skipping disk with invalid 1st GPT LBA (%x)\n", module, gptent_lba);
        return -EIO;
    }

    while(gptent_count--)
    {
        if(off >= bytes_per_sector)
        {
            // Read the next set of partition entries
            if((res = read_sector(dev, phys_buf, virt_buf, ++gptent_lba)) < 0)
            {
                printk("%s: skipping disk with invalid nth GPT LBA (%x)\n", module, gptent_lba);
                return -EIO;
            }

            off = 0;
        }

        ent = (struct gpt_part_entry_t *)(virt_buf + off);

        // Check for unused entries
        if(unused_gpt_entry(ent))
        {
            KDEBUG("  Skipping unused GPT entry\n");
            off += gptent_sz;
            continue;
        }

        if(!(part = part_from_gpt_ent(ent)))
        {
            printk("%s: skipping disk with invalid GPT entries\n", module);
            return -EIO;
        }

        /*
        printk("%s: off %x, lba %x, entries %x, ent %lx ( ", module, off, gptent_lba, gptent_count, ent);
        for(volatile int z = 0; z < 16; z++) printk("%x ", ent->guid[z]);
        printk(")\n");
        */

        part->dev = dev;
        register_dev(dev, part, dev_index);
        dev_index++;
        off += gptent_sz;
    }

    return 0;
}


/*
 * Read the given device's master boot record (MBR).
 *
 * For details on MBR and partition table format, see:
 *    https://wiki.osdev.org/MBR_(x86)
 */
int read_disk_mbr(char *module, void *dev, size_t bytes_per_sector,
                  int (*read_sector)(void *, uintptr_t, uintptr_t, uint32_t),
                  void (*register_dev)(void *, struct parttab_s *, int))
{
    int i;
    uint8_t *ide_buf;
    uintptr_t tmp_phys, tmp_virt;
    struct parttab_s *part;

    /* Read the MBR */
    if(!(tmp_phys = (uintptr_t)pmmngr_alloc_block()))
    //if(get_next_addr(&tmp_phys, &tmp_virt, PTE_FLAGS_PW, REGION_DMA) != 0)
    {
        printk("%s: insufficient memory to reload partition table\n", module);
        return -ENOMEM;
    }

    tmp_virt = PHYS_TO_HIMEM(tmp_phys);
    ide_buf = (uint8_t *)tmp_virt;
    memset(ide_buf, 0, PAGE_SIZE);

    if((i = read_sector(dev, tmp_phys, tmp_virt, 0)) < 0)
    {
        printk("%s: failed to read MBR (err %d)\n", module, i);
        pmmngr_free_block((void *)tmp_phys);
        //vmmngr_unmap_page((void *)tmp_virt);
        return i;
    }

    /* add the partitions */
    for(i = 0; i < 4; i++)
    {
        //KDEBUG("i %d..\n", i);

        // Check for unused entries
        if(ide_buf[mbr_offset[i] + 4] == 0)
        {
            continue;
        }

        // Check for GPT partition table
        if(ide_buf[mbr_offset[i] + 4] == 0xEE)
        {
            i = read_disk_gpt(module, dev, bytes_per_sector, 
                              read_sector, register_dev, tmp_phys, tmp_virt);
            pmmngr_free_block((void *)tmp_phys);
            //vmmngr_unmap_page((void *)tmp_virt);
            return i;
        }

        // Check partition start sector is legal
        if((ide_buf[mbr_offset[i] + 2] & 0x3f) == 0)
        {
            continue;
        }

        if(!(part = part_from_mbr_buf(ide_buf, i)))
        {
            pmmngr_free_block((void *)tmp_phys);
            //vmmngr_unmap_page((void *)tmp_virt);
            return -EIO;
        }

        part->dev = dev;
        register_dev(dev, part, i + 1);
    }

    pmmngr_free_block((void *)tmp_phys);
    //vmmngr_unmap_page((void *)tmp_virt);

    return 0;
}


static int read_sector_direct(void *__dev, uintptr_t phys_buf, uintptr_t virt_buf, uint32_t lba)
{
    struct ata_dev_s *dev = __dev;

    UNUSED(phys_buf);

    outb(dev->base + ATA_REG_FEATURE, 0x00);
    outb(dev->base + ATA_REG_SECTORCNT, (unsigned char)1);
    outb(dev->base + ATA_REG_SECTOR, (lba & 0xff));
    outb(dev->base + ATA_REG_TRACKLSB, ((lba >> 8) & 0xff));
    outb(dev->base + ATA_REG_TRACKMSB, ((lba >> 16) & 0xff));
    outb(dev->base + ATA_REG_DRVHD, 0xE0 | (MS(dev) << 4) | 
                                            ((lba >> 24) & 0xff));
    outb(dev->base + ATA_REG_COMMAND, 0x20);

    if(ata_wait(dev, ATA_SR_DRDY, TIMEOUT_DRDY) != 0)
    {
        return -EIO;
    }

    insw(dev->base, (void *)virt_buf, dev->bytes_per_sector / 2 /* 256 */);

    return 0;
}


long common_ata_ioctl(dev_t devid, struct ata_dev_s *dev, 
                      struct parttab_s *part, 
                      unsigned int cmd, char *arg, int kernel)
{
    switch(cmd)
    {
        case BLKSSZGET:
            // get the block size in bytes
            RETURN_IOCTL_RES(int, arg, dev->bytes_per_sector, kernel);

        case BLKGETSIZE:
        {
            // get disk size in 512-blocks
            long sects = part_or_disk_size(dev, part) / 512;
            RETURN_IOCTL_RES(long, arg, sects, kernel);
        }

        case BLKGETSIZE64:
        {
            // get disk size in bytes
            unsigned long long bytes = part_or_disk_size(dev, part);
            RETURN_IOCTL_RES(unsigned long long, arg, bytes, kernel);
        }

        case HDIO_GETGEO:
        {
            struct hd_geometry hdg;

            hdg.heads = dev->heads;
            hdg.sectors = dev->sectors;
            hdg.cylinders = dev->cylinders;
            hdg.start = part ? part->lba : 0;

            return copy_to_user(arg, &hdg, sizeof(struct hd_geometry));
        }

        case BLKFLSBUF:
            //syscall_sync();
            remove_old_cached_pages(MAJOR(devid), 1);
            invalidate_dev_dentries(devid);
            remove_cached_disk_pages(devid);
            return 0;

        default:
            return -EINVAL;
    }
}


long common_blkpg_ioctl(dev_t devid, struct ata_dev_s *dev, 
                        struct parttab_s *part, 
                        struct blkpg_ops_t *ops, char *arg)
{
    struct blkpg_ioctl_arg blkpgarg;
    struct blkpg_partition userpart;
    size_t disksz, lba, sectors, end;
    int maj = MAJOR(devid);
    int min = MINOR(devid);

    // cannot manipulate partitions on a partition, has to be the whole disk
    if(part != NULL)
    {
        return -EINVAL;
    }

    COPY_FROM_USER(&blkpgarg, arg, sizeof(struct blkpg_ioctl_arg));
    COPY_FROM_USER(&userpart, blkpgarg.data, sizeof(struct blkpg_partition));

    /*
    switch_tty(1);
    printk("common_blkpg_ioctl: %d:%d: op %d, ", maj, min, blkpgarg.op);
    printk("pno %d, start %lld, length %lld ", userpart.pno, userpart.start, userpart.length);
    screen_refresh(NULL);
    */

    if(userpart.pno <= 0 || userpart.pno >= ops->maxparts(devid))
    {
        return -ENXIO;
    }

    // 1. remove a partition
    if(blkpgarg.op == BLKPG_DEL_PARTITION)
    {
        // first ensure the partition and the whole disk are not mounted
        if(get_mount_info(TO_DEVID(maj, min)))
        {
            return -EBUSY;
        }

        if(get_mount_info(TO_DEVID(maj, min + userpart.pno)))
        {
            return -EBUSY;
        }

        // just in case but it shouldn't happen
        remove_cached_disk_pages(TO_DEVID(maj, min + userpart.pno));

        return ops->remove(devid, userpart.pno);
    }

    // check start and end are legit
    if(userpart.start < 0 || userpart.length <= 0 ||
       userpart.length < (long long)dev->bytes_per_sector ||
       LLONG_MAX - userpart.length < userpart.start)
    {
        return -EINVAL;
    }

    // check partition is aligned to sector size
    if((userpart.start & (dev->bytes_per_sector - 1)) ||
       (userpart.length & (dev->bytes_per_sector - 1)))
    {
        return -EINVAL;
    }

    disksz = disk_size_in_sectors(dev);
    lba = userpart.start / dev->bytes_per_sector;
    sectors = userpart.length / dev->bytes_per_sector;
    end = lba + sectors;

    // check start and end are within disk boundaries
    if(lba >= disksz || end > disksz)
    {
        return -EINVAL;
    }

    // 2. add a new partition
    if(blkpgarg.op == BLKPG_ADD_PARTITION)
    {
        if(ops->overlaps(devid, userpart.pno, lba, end) != 0)
        {
            return -EBUSY;
        }

        return ops->add(devid, userpart.pno, lba, end);
    }

    // 3. resize a partition
    if(blkpgarg.op == BLKPG_RESIZE_PARTITION)
    {
        if(ops->overlaps(devid, userpart.pno, lba, end) != 0)
        {
            return -EBUSY;
        }

        return ops->resize(devid, userpart.pno, lba, end);
    }

    return -EINVAL;
}


long ata_remove_partition(dev_t devid, int part)
{
    int maj = MAJOR(devid);
    int min = MINOR(devid);

    remove_dev_node(TO_DEVID(maj, min + part));
    remove_ata_dev(maj, min + part);

    /*
    printk("(done)\n");
    screen_refresh(NULL);
    */

    return 0;
}


long ata_partition_overlaps(dev_t devid, int partno, size_t lba, size_t end)
{
    int maj = MAJOR(devid);
    int min = MINOR(devid);
    int i, curpart = 1;
    struct ata_devtab_s *tab = (maj == 3) ? &tab1 : &tab2;

    kernel_mutex_lock(&atatab_lock);

    for(i = min + 1; i < min + 64; i++, curpart++)
    {
        if(tab->part[i] == NULL)
        {
            continue;
        }

        if(partno != curpart &&
           lba < (tab->part[i]->lba + tab->part[i]->total_sectors) &&
           end > tab->part[i]->lba)
        {
            kernel_mutex_unlock(&atatab_lock);
            return -EBUSY;
        }
    }

    kernel_mutex_unlock(&atatab_lock);

    return 0;
}


long ata_add_partition(dev_t devid, int partno, size_t lba, size_t end)
{
    char name[8];
    int maj = MAJOR(devid);
    int min = MINOR(devid);
    struct parttab_s *part;
    struct ata_devtab_s *tab = (maj == 3) ? &tab1 : &tab2;

    if(partno >= 64)
    {
        return -ENXIO;
    }

    if(!(part = kmalloc(sizeof(struct parttab_s))))
    {
        return -ENOMEM;
    }

    memset(part, 0, sizeof(struct parttab_s));

    kernel_mutex_lock(&atatab_lock);

    // parent device must exist, and make sure no one slipped in and created
    // a partition here before us
    if(tab->dev[min] == NULL || tab->part[min + partno] != NULL)
    {
        kernel_mutex_unlock(&atatab_lock);
        kfree(part);
        return -ENXIO;
    }

    part->lba = lba;
    part->total_sectors = end - lba;
    part->dev = tab->dev[min];

    name[0] = 'h';
    name[1] = 'd';

    if(maj == 3)
    {
        name[2] = (min == 0) ? 'a' : 'b';
    }
    else
    {
        name[2] = (min == 0) ? 'c' : 'd';
    }

    int j = 3;

    if(partno >= 10)
    {
        name[j++] = '0' + (int)(partno / 10);
    }

    name[j++] = '0' + (int)(partno % 10);
    name[j] = '\0';

    partno += min;
    tab->dev[partno] = part->dev;
    tab->part[partno] = part;

    kernel_mutex_unlock(&atatab_lock);

    add_dev_node(name, TO_DEVID(maj, partno), (S_IFBLK | 0664));

    return 0;
}


long ata_resize_partition(dev_t devid, int partno, size_t lba, size_t end)
{
    int maj = MAJOR(devid);
    int min = MINOR(devid);
    struct ata_devtab_s *tab = (maj == 3) ? &tab1 : &tab2;

    if(partno >= 64)
    {
        return -ENXIO;
    }

    partno += min;

    kernel_mutex_lock(&atatab_lock);

    // parent device must exist, as well as the partition itself
    if(tab->dev[partno] == NULL || tab->part[partno] == NULL)
    {
        kernel_mutex_unlock(&atatab_lock);
        return -ENXIO;
    }

    // TODO: should we allow resize to the left?
    if(lba != tab->part[partno]->lba)
    {
        kernel_mutex_unlock(&atatab_lock);
        return -ENXIO;
    }

    tab->part[partno]->total_sectors = end - lba;

    kernel_mutex_unlock(&atatab_lock);

    return 0;
}


int ata_max_partitions(dev_t devid)
{
    UNUSED(devid);

    return 64;
}


struct blkpg_ops_t ata_blkpg_ops =
{
    .remove = ata_remove_partition,
    .overlaps = ata_partition_overlaps,
    .add = ata_add_partition,
    .resize = ata_resize_partition,
    .maxparts = ata_max_partitions,
};


/*
 * General block device control function.
 */
long ata_ioctl(dev_t dev_id, unsigned int cmd, char *arg, int kernel)
{
    int min = MINOR(dev_id);
    int maj = MAJOR(dev_id);
    struct ata_devtab_s *tab = (maj == 3) ? &tab1 : &tab2;
    struct ata_dev_s *dev = tab->dev[min];
    struct parttab_s *part = tab->part[min];

    /*
    printk("ata_ioctl: dev 0x%x (%d:%d), cmd 0x%x\n", dev_id, maj, min, cmd);
    screen_refresh(NULL);
    */

    if(!dev)
    {
        /*
        for(i = 0; i < 128; i++) printk("[%d:0x%lx] ", i, tab->dev[i]);
        printk("\n");
        */

        return -EINVAL;
    }
    
    switch(cmd)
    {
        case BLKSSZGET:
        case BLKGETSIZE:
        case BLKGETSIZE64:
        case BLKFLSBUF:
        case HDIO_GETGEO:
            return common_ata_ioctl(dev_id, dev, part, cmd, arg, kernel);

        case BLKPG:
            // has to be PATA or SATA
            if(dev->type & 1)
            {
                return -EINVAL;
            }

            return common_blkpg_ioctl(dev_id, dev, part, &ata_blkpg_ops, arg);

        case HDIO_GET_IDENTITY:
        {
            int res;
            //unsigned char *tmp;

            // has to be PATA or SATA
            if(dev->type & 1)
            {
                return -ENOSYS;
            }

            if(!dev->identify)
            {
                return -EIO;
            }

            /*
            printk("identity: %p, %p\n", arg, dev->identify);
            memcpy(arg, dev->identify, 512);
            res = 0;
            */
            res = copy_to_user(arg, dev->identify, 512);

            if(res == 0)
            {
                /*
                 * Byte pairs for mode, serial and firmware come in reverse 
                 * order, we need to fix this now.
                 *
                 * We can access arg safely as copy_to_user() checked it was 
                 * a kosher user address.
                 */
                int l;
                char c;

                for(l = ATA_IDENT_MODEL; l < (ATA_IDENT_MODEL + 40); l += 2)
                {
                    c = arg[l];
            	    arg[l] = arg[l + 1];
            	    arg[l + 1] = c;
                }

                for(l = ATA_IDENT_SERIAL; l < (ATA_IDENT_SERIAL + 20); l += 2)
                {
                    c = arg[l];
            	    arg[l] = arg[l + 1];
            	    arg[l + 1] = c;
                }

                for(l = 46; l < 54; l += 2)     // firmware
                {
                    c = arg[l];
            	    arg[l] = arg[l + 1];
            	    arg[l + 1] = c;
                }
            }

            /*
            if(!(tmp = kmalloc(1024)))      // more than required
            {
                return -ENOMEM;
            }

            memset(tmp, 0, 1024);

            extern volatile struct kernel_mutex_t request_lock;
            elevated_priority_lock(&request_lock);
            res = send_identify_cmd(dev, tmp);
            elevated_priority_unlock(&request_lock);

            if(res == IDE_ERROR)
            {
                kfree(tmp);
                return -EIO;
            }

            res = copy_to_user(arg, tmp, 512);
            kfree(tmp);
            */

            return res;
        }

        case BLKRRPART:
        {
            // force re-reading the partition table
            // NOTE: NOT TESTED!
            int dev_index;

            // get the min devid of the parent disk
            min = (min / 64) * 64;

            // has to be PATA or SATA
            if(dev->type & 1)
            {
                return -EINVAL;
            }

            // first ensure none of the partitions (or the whole disk) is mounted
            for(dev_index = min; dev_index < min + 64; dev_index++)
            {
                if(get_mount_info(TO_DEVID(maj, dev_index)))
                {
                    return -EBUSY;
                }
            }

            // now remove the partitions and their /dev nodes, but leave the
            // parent disk intact
            for(dev_index = min + 1; dev_index < min + 64; dev_index++)
            {
                remove_dev_node(TO_DEVID(maj, dev_index));
                remove_ata_dev(maj, dev_index);
            }

            // finally read the new partition table
            //ata_read_mbr(dev);
            read_disk_mbr("ata", dev, dev->bytes_per_sector, read_sector_direct, ata_register_dev);

            return 0;
        }
    }

    // see if this is a CD-ROM ioctl
    if(dev->type & 1)
    {
        return ahci_cdrom_ioctl(dev_id, cmd, arg, kernel);
    }

    return -EINVAL;
}


#define ADD_TO_BUF(tmp, maj, i, kb, name)                           \
    ksprintf(tmp, 64, "%4d  %4d  %10u   %s\n", maj, i, kb, name);   \
    kfree(entry);                                                   \
    len = strlen(tmp);                                              \
    if(count + len >= bufsz) {                                      \
        PR_REALLOC(*buf, bufsz, count);                             \
        p = *buf + count;                                           \
    }                                                               \
    count += len;                                                   \
    strcpy(p, tmp);                                                 \
    p += len;


/*
 * Read /proc/partitions.
 */
size_t get_partitions(char **buf, void *arg)
{
    struct ata_devtab_s *tab;
    struct dirent *entry;
    int maj, i, j;
    size_t kb, len, count = 0, bufsz = 1024;
    char tmp[64];
    char *p;

    UNUSED(arg);

    PR_MALLOC(*buf, bufsz);
    p = *buf;
    *p = '\0';

    ksprintf(p, 64, "major minor    #blocks   name\n\n");
    len = strlen(p);
    count += len;
    p += len;

    /*
     * First check IDE devices
     */
    for(j = 0; j < 2; j++)
    {
        maj = j ? 22 : 3;
        tab = j ? &tab2 : &tab1;

        for(i = 0; i < MAX_ATA_DEVICES; i++)
        {
            entry = NULL;
            kb = 0;

            if(tab->part[i] == NULL)
            {
                // check for a whole disk
                if(tab->dev[i] == NULL)
                {
                    continue;
                }

                if(devfs_find_deventry(TO_DEVID(maj, i), 1, &entry) == 0)
                {
                    kb = disk_size_in_sectors(tab->dev[i]);
                }
            }
            else if(devfs_find_deventry(TO_DEVID(maj, i), 1, &entry) == 0)
            {
                // get partition size in sectors
                kb = tab->part[i]->total_sectors;
            }

            if(entry)
            {
                ADD_TO_BUF(tmp, maj, i, kb, entry->d_name);
            }
        }
    }

    /*
     * Next check AHCI disk devices
     */
    for(i = 0; i < MAX_AHCI_DEVICES; i++)
    {
        entry = NULL;
        kb = 0;

        if(ahci_disk_part[i] == NULL)
        {
            // check for a whole disk
            if(ahci_disk_dev[i] == NULL)
            {
                continue;
            }

            if(devfs_find_deventry(TO_DEVID(AHCI_DEV_MAJ, i), 1, &entry) == 0)
            {
                kb = disk_size_in_sectors(ahci_disk_dev[i]);
            }
        }
        else if(devfs_find_deventry(TO_DEVID(AHCI_DEV_MAJ, i), 1, &entry) == 0)
        {
            // get partition size in sectors
            kb = ahci_disk_part[i]->total_sectors;
        }

        if(entry)
        {
            ADD_TO_BUF(tmp, AHCI_DEV_MAJ, i, kb, entry->d_name);
        }
    }

    /*
     * Next check AHCI CD-ROM devices
     */
    for(i = 0; i < MAX_AHCI_CDROMS; i++)
    {
        entry = NULL;
        kb = 0;

        if(ahci_cdrom_dev[i] == NULL)
        {
            continue;
        }

        if(devfs_find_deventry(TO_DEVID(AHCI_CDROM_MAJ, i), 1, &entry) == 0)
        {
            kb = disk_size_in_sectors(ahci_cdrom_dev[i]);
        }

        if(entry)
        {
            ADD_TO_BUF(tmp, AHCI_CDROM_MAJ, i, kb, entry->d_name);
        }
    }

    /*
     * Next check loopback devices
     */
    for(i = 0; i < NR_LODEV; i++)
    {
        if(lodev[i] == NULL)
        {
            continue;
        }

        entry = NULL;
        kb = 0;

        if(devfs_find_deventry(TO_DEVID(LODEV_MAJ, i), 1, &entry) == 0)
        {
            // get disk size in sectors
            kb = lodev[i]->sizelimit ? lodev[i]->sizelimit :
                    ((lodev[i]->file && lodev[i]->file->node) ? 
                        lodev[i]->file->node->size : 0);
            kb /= lodev[i]->blocksz;
            ADD_TO_BUF(tmp, LODEV_MAJ, i, kb, entry->d_name);
        }
    }

    /*
     * And their partitions (if any)
     */
    for(i = 0; i < MAX_LODEV_PARTITIONS; i++)
    {
        if(lodev_disk_part[i] == NULL)
        {
            continue;
        }

        entry = NULL;
        kb = 0;

        if(devfs_find_deventry(TO_DEVID(LODEV_PART_MAJ, i), 1, &entry) == 0)
        {
            // get partition size in sectors
            kb = lodev_disk_part[i]->total_sectors;
            ADD_TO_BUF(tmp, LODEV_PART_MAJ, i, kb, entry->d_name);
        }
    }

    return count;
}

