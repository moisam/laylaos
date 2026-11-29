/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2025, 2026 (c)
 * 
 *    file: apic.c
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
 *  \file apic.c
 *
 *  Code to support Advanced Programmable Interrupt Controllers (APIC) in the kernel.
 */

#include <kernel/laylaos.h>
#include <kernel/kbd.h>
#include <kernel/mouse.h>
#include <kernel/apic.h>
#include <kernel/irq.h>
#include <kernel/msr.h>
#include <kernel/asm.h>
#include <kernel/io.h>
#include <kernel/pic.h>
#include <kernel/ioapic.h>
#include <gui/vbe.h>            // screen_refresh()

uintptr_t lapic_phys = 0;
uintptr_t lapic_virt = 0;
volatile int apic_running = 0;

int spurious_callback(struct regs *r, void *arg);


struct handler_t spurious_handler =
{
    .handler = spurious_callback,
    .handler_arg = 0,
    .short_name = "spurious",
};


int spurious_callback(struct regs *r, void *arg)
{
    UNUSED(r);
    UNUSED(arg);

    return 1;
}


static inline void lapic_mmio_write(uint32_t reg, uint32_t val)
{
    *((volatile uint32_t *)(lapic_virt + reg)) = val;
}


static inline uint32_t lapic_mmio_read(uint32_t reg)
{
    return *((volatile uint32_t *)(lapic_virt + reg));
}


static inline void pit_delay_port80(void)
{
    outb(0x80, 0);
}


static uint32_t lapic_calibrate_one_pass(int timer_irq, uint16_t pit_count)
{
    uint8_t p61;
    uint32_t cur;

    // divider = 16
    lapic_mmio_write(LAPIC_REG_DIVIDE_CONFIG, 3);

    // one-shot mode, masked during calibration so timer IRQ doesn't fire mid-measure
    lapic_mmio_write(LAPIC_REG_LVT_TIMER, (uint32_t)timer_irq | APIC_LVT_MASKED);

    // ensure PIT Channel 2 gate is low (bit 0 = 0) and speaker output is off (bit 1 = 0)
    p61 = inb(0x61);
    outb(0x61, (uint8_t)(p61 & ~0x03));
    pit_delay_port80();

    // channel 2, lobyte/hibyte, Mode 0 (interrupt on terminal count), binary
    outb(0x43, 0xB0);
    pit_delay_port80();
    outb(0x42, (uint8_t)(pit_count & 0xFF));
    pit_delay_port80();
    outb(0x42, (uint8_t)((pit_count >> 8) & 0xFF));
    pit_delay_port80();

    // load max count into LAPIC timer and assert PIT Channel 2 gate high (bit 0 = 1)
    lapic_mmio_write(LAPIC_REG_INIT_COUNT, 0xFFFFFFFFU);
    p61 = inb(0x61);
    outb(0x61, (uint8_t)((p61 & ~0x02) | 0x01));

    // wait for Channel 2 OUT (bit 5 of port 0x61) to assert
    while((inb(0x61) & 0x20) == 0)
    {
        __asm__ __volatile__("pause" ::: "memory");
    }

    // read current counter before stopping timer
    cur = lapic_mmio_read(LAPIC_REG_CUR_COUNT);
    lapic_mmio_write(LAPIC_REG_LVT_TIMER, APIC_DISABLE);

    // gate Channel 2 low again
    p61 = inb(0x61);
    outb(0x61, (uint8_t)(p61 & ~0x01));

    return 0xFFFFFFFFU - cur;
}

static uint32_t lapic_calibrate_window(int timer_irq, uint16_t pit_count, uint32_t scale_to_10ms_div)
{
    uint64_t sum = 0;
    uint32_t valid = 0;
    uint32_t min_valid = 1600U * scale_to_10ms_div;

    for(int pass = 0; pass < 3; pass++)
    {
        uint32_t delta = lapic_calibrate_one_pass(timer_irq, pit_count);
        printk("lapic: pit=%u pass %d delta = %u\n", pit_count, pass + 1, delta);

        if(delta >= min_valid)
        {
            sum += delta;
            valid++;
        }
    }

    if(valid == 0)
    {
        return 0;
    }

    return (uint32_t)((sum / valid) / scale_to_10ms_div);
}

void lapic_timer_init(int timer_irq)
{
    uint32_t i;
    uint64_t msr;

    if(!lapic_virt)
    {
        printk("apic: lapic_virt is NULL\n");
        return;
    }

    printk("apic: irq %d\n", timer_irq);

    // initialize LAPIC to a well-known state
    lapic_mmio_write(LAPIC_REG_DEST_FORMAT, 0xFFFFFFFFU);
    i = lapic_mmio_read(LAPIC_REG_LOGICAL_DEST);
    i &= 0x00FFFFFFU;
    i |= 1U;
    lapic_mmio_write(LAPIC_REG_LOGICAL_DEST, i);

    lapic_mmio_write(LAPIC_REG_LVT_TIMER, APIC_DISABLE);
    lapic_mmio_write(LAPIC_REG_LVT_PERF_MONITOR, APIC_NMI);
    lapic_mmio_write(LAPIC_REG_LVT_LINT0, APIC_DISABLE);
    lapic_mmio_write(LAPIC_REG_LVT_LINT1, APIC_DISABLE);
    lapic_mmio_write(LAPIC_REG_TASK_PRIO, 0);

    // enable LAPIC globally in MSR
    msr = rdmsr(IA32_APIC_BASE_MSR);
    msr |= IA32_APIC_BASE_ENABLE;
    wrmsr(IA32_APIC_BASE_MSR, msr);

    // software-enable LAPIC and set spurious vector
    lapic_mmio_write(LAPIC_REG_SPURIOUS_INT_VECT, APIC_SW_ENABLE | 0xFFU);

    //uint32_t norm_10ms = lapic_calibrate_window(timer_irq, PIT_COUNT_10MS, 1U);
    //uint32_t norm_20ms = lapic_calibrate_window(timer_irq, PIT_COUNT_20MS, 2U);
    uint32_t norm_50ms = lapic_calibrate_window(timer_irq, PIT_COUNT_50MS, 5U);

    //printk("lapic: normalized 10ms counts -> 10ms=%u, 20ms=%u, 50ms=%u\n",
    //       norm_10ms, norm_20ms, norm_50ms);
    printk("lapic: normalized 10ms counts -> 50ms=%u\n", norm_50ms);

    // pick norm_50ms (or norm_20ms) once verified; fall back if a window returned 0
    if(norm_50ms > 0)
    {
        i = norm_50ms;
    }
    /*
    else if(norm_20ms > 0)
    {
        i = norm_20ms;
    }
    else if(norm_10ms > 0)
    {
        i = norm_10ms;
    }
    */
    else
    {
        printk("lapic: all calibration windows low, using fallback 1600\n");
        i = 1600U;
    }

    if(PIT_FREQUENCY > 0 && PIT_FREQUENCY != 100)
    {
        uint64_t scaled = ((uint64_t)i * 100ULL) / (uint64_t)PIT_FREQUENCY;
        i = (scaled > 0 && scaled <= 0xFFFFFFFFULL) ? (uint32_t)scaled : 1600U;
    }

    printk("lapic: timer reload value = %u ticks\n", i);

    lapic_mmio_write(LAPIC_REG_DIVIDE_CONFIG, 3);
    lapic_mmio_write(LAPIC_REG_LVT_TIMER, (uint32_t)timer_irq | APIC_PERIODIC);
    lapic_mmio_write(LAPIC_REG_INIT_COUNT, i);

    apic_running = 1;
}


int lapic_cur_cpu(void)
{
    if(!lapic_virt)
    {
        return 0;
    }

    return (*((volatile uint32_t *)(lapic_virt + LAPIC_REG_ID))) >> 24;
}


void apic_init(void)
{
    if(!lapic_phys)
    {
        printk("apic: cannot find LAPIC base address..\n");
        return;
    }

    if(!(lapic_virt = mmio_map(lapic_phys, lapic_phys + PAGE_SIZE)))
    {
        printk("apic: failed to map base registers\n");
        return;
    }

    printk("apic: LAPIC at phys " _XPTR_ ", virt " _XPTR_ "\n", 
            lapic_phys, lapic_virt);

    // Register spurious IRQ handler
    register_interrupt_handler(0xFF, &spurious_handler);

    cli();

    pic_disable();

    // Enable symmetric I/O Mode as per MP spec v1.4
    outb(0x22, 0x70);   // select IMCR register
    outb(0x23, 0x01);   // NMIs and 8259 IRQs to go through APIC

    lapic_timer_init(32);

    // we enabled these early on via the PIC, but now that we have APIC 
    // running, we need to redirect and enable them
    //ioapic_enable_irq(IRQ_TIMER, 0);
    ioapic_enable_irq(IRQ_MOUSE, 0);
    ioapic_enable_irq(IRQ_KBD, 0);
    ioapic_enable_irq(9, IOAPIC_LEVEL_TRIGGER|IOAPIC_ACTIVE_LOW);
    ioapic_enable_irq(11, 0);
    ioapic_enable_irq(14, 0);
    ioapic_enable_irq(15, 0);
    //ioapic_redirect_legacy_irqs();

    sti();
}

