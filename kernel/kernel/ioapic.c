/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2025, 2026 (c)
 * 
 *    file: ioapic.c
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
 *  \file ioapic.c
 *
 *  Code to support I/O Advanced Programmable Interrupt Controllers (I/O APIC)
 *  in the kernel.
 */

#include <kernel/laylaos.h>
#include <kernel/ioapic.h>
#include <kernel/apic.h>
#include <kernel/smp.h>
#include <kernel/irq.h>
#include <mm/mmngr_virtual.h>

// base registers
#define IOAPIC_REGSEL               0x00
#define IOAPIC_REGWIN               0x10

// register offsets for read/write
#define IOAPIC_REG_IOAPIC_ID        0x00
#define IOAPIC_REG_IOAPIC_VER       0x01
#define IOAPIC_REG_IOAPIC_ARB       0x02
#define IOAPIC_REG_IOREDTBL         0x10


int ioapic_count = 0;

struct ioapic_t ioapics[MAX_IOAPIC];

union ioapic_redirect_ent_t
{
    struct
    {
        uint8_t interrupt:8;
        uint8_t delivery_mode:3;
        uint8_t dest_mode:1;
        uint8_t delivery_status:1;
        uint8_t pin_polarity:1;     // 0: Active high, 1: Active low
        uint8_t remote_irr:1;
        uint8_t trigger_mode:1;     // 0: Edge, 1: Level
        uint8_t mask:1;
        uint64_t resesrved:39;
        uint8_t dest:8;
    } __attribute__ ((packed));

    struct
    {
        uint32_t low_byte;
        uint32_t high_byte;
    } __attribute__ ((packed));
};


void ioapic_reg_write(int index, uint8_t off, uint32_t val)
{
    *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGSEL) = off;
    *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGWIN) = val;
}


uint32_t ioapic_reg_read(int index, uint8_t off)
{
    *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGSEL) = off;
    return *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGWIN);
}


uint32_t ioapic_get_id(int index)
{
    return (ioapic_reg_read(index, IOAPIC_REG_IOAPIC_ID) >> 24) & 0x0F;
}


uint32_t ioapic_get_ver(int index)
{
    return ioapic_reg_read(index, IOAPIC_REG_IOAPIC_VER) & 0xFF;
}


uint32_t ioapic_get_irqs(int index)
{
    return ((ioapic_reg_read(index, IOAPIC_REG_IOAPIC_VER) >> 16) & 0xFF) + 1;
}


uint64_t ioapic_get_redirect_ent(int index, uint8_t irq)
{
    uint32_t reg = IOAPIC_REG_IOREDTBL + (2 * irq);
    uint64_t val = (uint64_t)ioapic_reg_read(index, reg) |
                   ((uint64_t)ioapic_reg_read(index, reg + 1) << 32);

    return val;
}


void ioapic_set_redirect_ent(int index, uint8_t irq, uint64_t redir)
{
    uint32_t reg = IOAPIC_REG_IOREDTBL + (2 * irq);

    *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGSEL) = reg;
    *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGWIN) = (redir & 0xFFFFFFFF);

    *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGSEL) = reg + 1;
    *(volatile uint32_t *)(ioapics[index].virt_base + IOAPIC_REGWIN) = ((redir >> 32) & 0xFFFFFFFF);
}


static int ioapic_from_gsi(uint32_t irq_base)
{
    int i;

    for(i = 0; i < ioapic_count; i++)
    {
        if(ioapics[i].irq_base <= irq_base &&
           (ioapics[i].irq_base + ioapics[i].max_redirect) > irq_base)
        {
            return i;
        }
    }

    kpanic("ioapic: IRQ base not found\n");
    return 0;       // to pacify gcc
}


void ioapic_create_redirect(uint8_t irq_id, uint32_t irq_base,
                            uint16_t flags, int cpu, int enable)
{
    int ioapic_target = ioapic_from_gsi(irq_base);
    uint32_t irq_off = irq_base - ioapics[ioapic_target].irq_base;
    uint64_t v = ioapic_get_redirect_ent(ioapic_target, irq_off);
    union ioapic_redirect_ent_t redir;

    redir.low_byte = v & 0xFFFFFFFF;
    redir.high_byte = (v >> 32) & 0xFFFFFFFF;

    if(redir.remote_irr)
    {
        printk("ioapic: old hanging IRQ %d\n", irq_id);
        kpanic("*****\n");
    }

    uint8_t target_lapicid = processor_local_data[cpu].lapicid;

    if(!enable && redir.mask)
    {
        return;
    }

    redir.interrupt = irq_id;       // target vector
    redir.delivery_mode = 0;        // fixed delivery mode
    redir.dest_mode = 0;            // physical destination
    redir.delivery_status = 0;
    redir.remote_irr = 0;
    redir.resesrved = 0;
    redir.pin_polarity = !!(flags & IOAPIC_ACTIVE_LOW);
    redir.trigger_mode = !!(flags & IOAPIC_LEVEL_TRIGGER);
    redir.mask = !enable;
    redir.dest = target_lapicid;

    v = (uint64_t)redir.low_byte | ((uint64_t)redir.high_byte << 32);

    ioapic_set_redirect_ent(ioapic_target, irq_off, v);

    //printk("ioapic: mapped IRQ %d to interrupt %d\n", irq_id, irq_base);
    printk("ioapic: mapped IRQ %d to interrupt %d (cpu %d, lapic %u)\n",
           irq_id, irq_base, cpu, target_lapicid);
}


static void ioapic_redirect_irq_to_cpu(int cpuid, uint8_t irq, uint16_t enable_flags, int enable)
{
    if(irq < 16 && irq_redir[irq].gsi != 0xFFFFFFFF)
    {
        ioapic_create_redirect(irq + 32, irq_redir[irq].gsi, 
                               irq_redir[irq].flags, cpuid, enable);
        return;
    }

    ioapic_create_redirect(irq + 32, irq, enable_flags, cpuid, enable);
}


void ioapic_enable_irq_on_cpu(uint32_t i, int cpu_idx, uint16_t enable_flags)
{
    int total = (online_processor_count > 0 && online_processor_count <= MAX_CORES) ? 
                                online_processor_count : 1;

    if(cpu_idx < 0 || cpu_idx >= total)
    {
        cpu_idx = 0;
    }

    printk("ioapic: enabling IRQ %u on cpu %d (lapic %u)\n",
           i, cpu_idx, processor_local_data[cpu_idx].lapicid);
    ioapic_redirect_irq_to_cpu(cpu_idx, i, enable_flags, 1);
}


static int ioapic_pick_cpu_round_robin(void)
{
    static volatile int next_cpu = 0;
    int total = (online_processor_count > 0 && online_processor_count <= MAX_CORES) ? 
                                online_processor_count : 1;
    int chosen = __atomic_fetch_add(&next_cpu, 1, __ATOMIC_RELAXED) % total;

    if(chosen < 0)
    {
        chosen = 0;
    }

    return chosen;
}


void ioapic_enable_irq(uint32_t i, uint16_t enable_flags)
{
    //printk("ioapic: enabling IRQ %d\n", i);
    //ioapic_redirect_irq_to_cpu(lapic_cur_cpu(), i, enable_flags, 1);
    int cpu_idx = ioapic_pick_cpu_round_robin();
    ioapic_enable_irq_on_cpu(i, cpu_idx, enable_flags);
}


void ioapic_disable_irq(uint32_t i)
{
    //printk("ioapic: disabling IRQ %d\n", i);
    //ioapic_redirect_irq_to_cpu(lapic_cur_cpu(), i, 0, 0);
    uint32_t gsi = (i < 16 && irq_redir[i].gsi != 0xFFFFFFFF) ? irq_redir[i].gsi : i;
    int ioapic_target = ioapic_from_gsi(gsi);
    uint32_t irq_off = gsi - ioapics[ioapic_target].irq_base;
    uint64_t v = ioapic_get_redirect_ent(ioapic_target, (uint8_t)irq_off);
    union ioapic_redirect_ent_t redir;

    redir.low_byte = (uint32_t)(v & 0xFFFFFFFFULL);
    redir.high_byte = (uint32_t)((v >> 32) & 0xFFFFFFFFULL);

    if(redir.mask)
    {
        return;
    }

    redir.mask = 1;
    v = (uint64_t)redir.low_byte | ((uint64_t)redir.high_byte << 32);
    ioapic_set_redirect_ent(ioapic_target, (uint8_t)irq_off, v);

    printk("ioapic: disabled IRQ %u (gsi %u)\n", i, gsi);
}


void ioapic_add(uint32_t int_base, uint32_t phys_base)
{
    uint32_t i;

    if(ioapic_count >= MAX_IOAPIC)
    {
        printk("ioapic: too many I/O APICs (max %d)\n", MAX_IOAPIC);
        return;
    }

    if(!(ioapics[ioapic_count].virt_base = 
                mmio_map(phys_base, phys_base + PAGE_SIZE)))
    {
        printk("ioapic: failed to map base registers\n");
        return;
    }

    ioapics[ioapic_count].id = ioapic_get_id(ioapic_count);
    ioapics[ioapic_count].phys_base = phys_base;
    ioapics[ioapic_count].irq_base = int_base;
    ioapics[ioapic_count].max_redirect = ioapic_get_irqs(ioapic_count);

    printk("ioapic: initializing I/O APIC:\n");
    printk("ioapic:    base phys " _XPTR_", virt " _XPTR_ "\n",
            ioapics[ioapic_count].phys_base, ioapics[ioapic_count].virt_base);
    printk("ioapic:    id %d, ver %d, IRQs %d\n",
            ioapics[ioapic_count].id, 
            ioapic_get_ver(ioapic_count), 
            ioapics[ioapic_count].max_redirect);

    // disable interrupts
    for(i = 0; i < ioapics[ioapic_count].max_redirect; i++)
    {
        uint64_t v = ioapic_get_redirect_ent(ioapic_count, i);
        union ioapic_redirect_ent_t redir;

        redir.low_byte = v & 0xFFFFFFFF;
        redir.high_byte = (v >> 32) & 0xFFFFFFFF;
        redir.mask = 1;
        v = (uint64_t)redir.low_byte | ((uint64_t)redir.high_byte << 32);

        if(redir.remote_irr)
        {
            printk("ioapic:    old hanging IRQ %d\n", i);
        }

        ioapic_set_redirect_ent(ioapic_count, i, v);
    }

    printk("ioapic: disabled all redirections\n");
    ioapic_count++;
}


static int ioapic_next_online_cpu(int start_idx)
{
    int idx;

    if(online_processor_bitmap == 0)
    {
        return 0;
    }

    for(int offset = 0; offset < MAX_CORES; offset++)
    {
        idx = (start_idx + offset) % MAX_CORES;

        if(online_processor_bitmap & (1U << idx))
        {
            return idx;
        }
    }

    return 0;
}


void ioapic_rebalance_irqs(void)
{
    int next_cpu_cursor = 1; // start on an AP (cpu 1) when available

    for(int a = 0; a < ioapic_count; a++)
    {
        for(uint32_t pin = 0; pin < ioapics[a].max_redirect; pin++)
        {
            uint32_t gsi = ioapics[a].irq_base + pin;
            uint64_t raw = ioapic_get_redirect_ent(a, (uint8_t)pin);
            union ioapic_redirect_ent_t redir;

            redir.low_byte = (uint32_t)(raw & 0xFFFFFFFFULL);
            redir.high_byte = (uint32_t)((raw >> 32) & 0xFFFFFFFFULL);

            // Only move entries that are currently unmasked and not hanging
            if(redir.mask || redir.remote_irr)
            {
                continue;
            }

            // Skip PIC cascade (IRQ 2) and keep timer single-sourced
            if(gsi == 2 || redir.interrupt == (IRQ_TIMER + 32))
            {
                continue;
            }

            int target_cpu = ioapic_next_online_cpu(next_cpu_cursor);
            next_cpu_cursor = (target_cpu + 1) % MAX_CORES;

            // Mask before updating 64-bit redirection entry, then restore mask=0
            union ioapic_redirect_ent_t masked = redir;
            masked.mask = 1;
            ioapic_set_redirect_ent(a, (uint8_t)pin,
                                    (uint64_t)masked.low_byte |
                                    ((uint64_t)masked.high_byte << 32));

            redir.dest = processor_local_data[target_cpu].lapicid;
            redir.mask = 0;
            ioapic_set_redirect_ent(a, (uint8_t)pin,
                                    (uint64_t)redir.low_byte |
                                    ((uint64_t)redir.high_byte << 32));

            printk("ioapic: rebalanced GSI %u (vec %u) -> cpu %d (lapic %u)\n",
                   gsi, redir.interrupt, target_cpu, redir.dest);
        }
    }
}

