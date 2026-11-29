/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: hda2.c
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
 *  \file hda2.c
 *
 *  Intel High Definition Audio (HDA) device driver implementation.
 */

#include <errno.h>
#include <kernel/laylaos.h>
#include <kernel/pci.h>
#include <kernel/clock.h>
#include <kernel/timer.h>
#include <kernel/hda.h>
#include <kernel/pic.h>
#include <kernel/vfs.h>
#include <kernel/task.h>
#include <kernel/pciio.h>
#include <kernel/asm.h>
#include <mm/kheap.h>
#include <mm/kstack.h>
#include <gui/vbe.h>

#define hda_outb(p, c)      pcidev_outb(hda, p, c)
#define hda_outw(p, c)      pcidev_outw(hda, p, c)
#define hda_outl(p, c)      pcidev_outl(hda, p, c)
#define hda_inb(p)          pcidev_inb(hda, p)
#define hda_inw(p)          pcidev_inw(hda, p)
#define hda_inl(p)          pcidev_inl(hda, p)

static int last_unit = 0;
struct hda_dev_t *first_hda = NULL;

int hda_intr(struct regs *r, void *arg);

// device for dummy output
static struct hda_dev_t dummy_hda = { 0, };
static struct hda_out_t dummy_out = { 0, };
static struct hda_in_t  dummy_in  = { 0, };


static int hda_send_verb(volatile struct hda_dev_t *hda, uint32_t verb,
                                                         uint64_t *response)
{
    uint16_t wp = hda_inw(REG_CORBWP);
    uint16_t rp1 = hda_inw(REG_RIRBWP);
    uint16_t rp2;
    int timeout;

    wp = (wp + 1) % hda->ncorb;

    hda->corb[wp] = verb;
    hda_outw(REG_CORBWP, wp);

    // wait 200 msecs (20 ticks at a rate of 100 ticks per sec)
    timeout = 200;
    rp2 = hda_inw(REG_RIRBWP);

    while((rp2 == rp1) && timeout--)
    {
        tick_delay(2);
        rp2 = hda_inw(REG_RIRBWP);
    }

    if(timeout <= 0)
    {
        printk("hda: timeout waiting for verb response\n");
        return 1;
    }

    *response = hda->rirb[(rp1 + 1) % hda->nrirb];

    return 0;
}


static inline uint32_t hda_make_verb(uint32_t codec, uint32_t node,
                                     uint32_t payload)
{
    return ((codec & 0xf) << 28) | 
           ((node & 0xff) << 20) | 
           (payload & 0xfffff);
}


static inline uint32_t hda_get_codec_param(volatile struct hda_dev_t *hda,
                                           uint32_t codec, uint32_t node,
                                           uint32_t param)
{
    uint64_t response = 0;

    int res = hda_send_verb(hda, 
                            hda_make_verb(codec, node, 
                                          VERB_GET_PARAMETER | param), 
                            &response);

    if(res)
    {
        return 0xffffffff;
    }

    uint32_t dword = response >> 32;

    if((dword & 0xf) != codec)
    {
        return 0xffffffff;
    }

    return response & 0xffffffff;
}


static inline uint32_t hda_get_verb_response(volatile struct hda_dev_t *hda,
                                             uint32_t codec, uint32_t node,
                                             uint32_t payload)
{
    uint64_t response = 0;

    int res = hda_send_verb(hda, 
                            hda_make_verb(codec, node, payload), 
                            &response);

    if(res)
    {
        return 0xffffffff;
    }

    uint32_t dword = response >> 32;

    if((dword & 0xf) != codec)
    {
        return 0xffffffff;
    }

    return response & 0xffffffff;
}


static inline void hda_set_output_format(volatile struct hda_dev_t *hda,
                                         struct hda_out_t *out)
{
    uint64_t qword;
    uint16_t word;

    /*
     * See the spec: pages 49 and 60.
     */
    word = out->sample_format | out->sample_rate | (out->nchan - 1);
    hda_send_verb(hda, hda_make_verb(out->codec, out->node,
                                     VERB_SET_FORMAT | word), &qword);
    hda_outw(out->base_port + REG_OFFSET_OUT_FMT, word);
}


static void hda_set_input_format(volatile struct hda_dev_t *hda, struct hda_in_t *in)
{
    uint64_t qword;
    uint16_t word;

    word = in->sample_format | in->sample_rate | (in->nchan - 1);
    hda_send_verb(hda, hda_make_verb(in->codec, in->node,
                                     VERB_SET_FORMAT | word), &qword);
    hda_outw(in->base_port + REG_OFFSET_OUT_FMT, word);
}


static int hda_add_codec_output(volatile struct hda_dev_t *hda, int codec, int node)
{
    struct hda_out_t *out;
    uint64_t qword;
    uint32_t dword;
    uint16_t word;
    uint8_t byte;
    size_t i;
    int timeout;

    if(hda->out)
    {
        out = hda->out;
        out->codec = codec;
        out->node = node;
        hda_set_output_format(hda, out);
        hda_send_verb(hda, hda_make_verb(codec, node,
                                         VERB_SET_STREAM_CHANNEL | (1 << 4)), &qword);
        dword = hda_get_codec_param(hda, codec, node, WIDGET_PARAM_OUT_AMP_CAPS);
        out->amp_gain_steps = (dword >> 8) & 0x7f;
        return 0;
    }

    if(!(out = kmalloc(sizeof(struct hda_out_t))))
    {
        return -ENOMEM;
    }

    A_memset(out, 0, sizeof(struct hda_out_t));
    out->codec = codec;
    out->node = node;
    out->sample_format = BITS_16;
    out->sample_rate = SR_48_KHZ;
    out->nchan = 2;

    out->base_port = REG_ISS0_CTL + (hda->nin * 0x20);

    if(!(out->pbdl_base = (uintptr_t)pmmngr_alloc_block()))
    {
        kfree(out);
        return -ENOMEM;
    }

    out->bdl = (struct hda_bdl_entry_t *)mmio_map(out->pbdl_base, out->pbdl_base + PAGE_SIZE);
    A_memset(out->bdl, 0, PAGE_SIZE);

    for(i = 0; i < BDL_ENTRIES; i += 2)
    {
        if(!(out->bdl[i].paddr = (uintptr_t)pmmngr_alloc_block()))
        {
            kfree(out);
            return -ENOMEM;
        }

        out->vbdl[i] = mmio_map(out->bdl[i].paddr, out->bdl[i].paddr + PAGE_SIZE);
        A_memset((void *)out->vbdl[i], 0, PAGE_SIZE);

        out->bdl[i].len = BDL_BUFSZ;
        out->bdl[i].flags = 1;

        out->bdl[i + 1].len = BDL_BUFSZ;
        out->bdl[i + 1].flags = 1;

        out->bdl[i + 1].paddr = out->bdl[i].paddr + (PAGE_SIZE >> 1);
        out->vbdl[i + 1] = out->vbdl[i] + (PAGE_SIZE >> 1);
    }

    // set BDL address
    hda_outl(out->base_port + REG_OFFSET_OUT_BDLPL, 
                    (out->pbdl_base & 0xffffffff));
    hda_outl(out->base_port + REG_OFFSET_OUT_BDLPU, (out->pbdl_base >> 32));

    // exit stream reset
    word = hda_inw(out->base_port + REG_OFFSET_OUT_CTLL);
    hda_outw(out->base_port + REG_OFFSET_OUT_CTLL, word & ~0x1);

    // wait 400 msecs (40 ticks at a rate of 100 ticks per sec)
    timeout = 40;
    word = hda_inw(out->base_port + REG_OFFSET_OUT_CTLL);

    while(((word & 0x1) != 0) && timeout--)
    {
        tick_delay(1);
        word = hda_inw(out->base_port + REG_OFFSET_OUT_CTLL);
    }

    if(timeout <= 0)
    {
        printk("hda: stream reset timeout\n");
        kfree(out);
        return -ETIMEDOUT;
    }

    word = hda_inw(out->base_port + REG_OFFSET_OUT_CTLL);
    // clear reset, run, stripe mask, traffic priority, bidirectional dir, 
    // stream data tag
    word &= ~0x03;

    // enable IRQs
    word |= 0x1c;

    // set stream number (we are using the first output stream)
    byte = (1 << 4);
    hda_outb(out->base_port + REG_OFFSET_OUT_CTLU, byte);

    // clear status bits
    byte = hda_inb(out->base_port + REG_OFFSET_OUT_STS);
    hda_outb(out->base_port + REG_OFFSET_OUT_STS, byte | 0xe);

    hda_outl(out->base_port + REG_OFFSET_OUT_CBL, BDL_ENTRIES * BDL_BUFSZ);

    word = hda_inw(out->base_port + REG_OFFSET_OUT_STLVI);
    word &= ~0xff;
    word |= (BDL_ENTRIES - 1);
    hda_outw(out->base_port + REG_OFFSET_OUT_STLVI, word);

    // set output format
    hda_set_output_format(hda, out);

    // set stream channel (again, we are using the first output stream)
    hda_send_verb(hda, hda_make_verb(codec, node,
                                     VERB_SET_STREAM_CHANNEL | (1 << 4)), &qword);

    dword = hda_get_codec_param(hda, codec, node, WIDGET_PARAM_OUT_AMP_CAPS);
    out->amp_gain_steps = (dword >> 8) & 0x7f;
    printk("hdi: gain steps 0x%x (amp caps 0x%x)\n", out->amp_gain_steps, dword);

    // enable IRQs from this stream
    dword = hda_inl(REG_INTCTL);
    //dword |= (1 << hda->nin);   // output stream bits come after input streams
    dword |= 0xff;
    hda_outl(REG_INTCTL, dword);

    // add to device struct
    out->next = NULL;

    if(hda->out == NULL)
    {
        hda->out = out;
    }
    else
    {
        struct hda_out_t *tmp;

        tmp = hda->out;

        while(tmp->next)
        {
            tmp = tmp->next;
        }

        tmp->next = out;
    }

    return 0;
}


static int hda_add_codec_input(volatile struct hda_dev_t *hda, int codec, int node)
{
    struct hda_in_t *in;
    uint64_t qword;
    uint32_t dword;
    uint16_t word;
    uint8_t byte;
    size_t i;
    int timeout;

    if(hda->in)
    {
        in = hda->in;
        in->codec = codec;
        in->node = node;
        hda_set_input_format(hda, in);
        hda_send_verb(hda, hda_make_verb(codec, node,
                                         VERB_SET_STREAM_CHANNEL | (2 << 4)), &qword);
        return 0;
    }

    if(!(in = kmalloc(sizeof(struct hda_in_t))))
    {
        return -ENOMEM;
    }

    A_memset(in, 0, sizeof(struct hda_in_t));
    in->codec = codec;
    in->node = node;
    in->sample_format = BITS_16;
    in->sample_rate = SR_48_KHZ;
    in->nchan = 2;

    in->base_port = REG_ISS0_CTL; 

    if(!(in->pbdl_base = (uintptr_t)pmmngr_alloc_block()))
    {
        kfree(in);
        return -ENOMEM;
    }

    in->bdl = (struct hda_bdl_entry_t *)mmio_map(in->pbdl_base, in->pbdl_base + PAGE_SIZE);
    A_memset(in->bdl, 0, PAGE_SIZE);

    for(i = 0; i < BDL_ENTRIES; i += 2)
    {
        if(!(in->bdl[i].paddr = (uintptr_t)pmmngr_alloc_block()))
        {
            kfree(in);
            return -ENOMEM;
        }

        in->vbdl[i] = mmio_map(in->bdl[i].paddr, in->bdl[i].paddr + PAGE_SIZE);
        A_memset((void *)in->vbdl[i], 0, PAGE_SIZE);

        in->bdl[i].len = BDL_BUFSZ;
        in->bdl[i].flags = 1;

        in->bdl[i + 1].len = BDL_BUFSZ;
        in->bdl[i + 1].flags = 1;

        in->bdl[i + 1].paddr = in->bdl[i].paddr + (PAGE_SIZE >> 1);
        in->vbdl[i + 1] = in->vbdl[i] + (PAGE_SIZE >> 1);
    }

    // set BDL address
    hda_outl(in->base_port + REG_OFFSET_OUT_BDLPL, (in->pbdl_base & 0xffffffff));
    hda_outl(in->base_port + REG_OFFSET_OUT_BDLPU, (in->pbdl_base >> 32));

    // exit stream reset
    word = hda_inw(in->base_port + REG_OFFSET_OUT_CTLL);
    hda_outw(in->base_port + REG_OFFSET_OUT_CTLL, word & ~0x1);

    // wait 400 msecs (40 ticks at a rate of 100 ticks per sec)
    timeout = 40;
    word = hda_inw(in->base_port + REG_OFFSET_OUT_CTLL);

    while(((word & 0x1) != 0) && timeout--)
    {
        tick_delay(1);
        word = hda_inw(in->base_port + REG_OFFSET_OUT_CTLL);
    }

    if(timeout <= 0)
    {
        printk("hda: input stream reset timeout\n");
        kfree(in);
        return -ETIMEDOUT;
    }

    word = hda_inw(in->base_port + REG_OFFSET_OUT_CTLL);

    // clear reset, run, stripe mask, traffic priority, bidirectional dir, 
    // stream data tag
    word &= ~0x03;

    // enable IRQs
    word |= 0x1c;

    // set stream number (we are using stream 2 as the first input stream)
    byte = (2 << 4);
    hda_outb(in->base_port + REG_OFFSET_OUT_CTLU, byte);

    // clear status bits
    byte = hda_inb(in->base_port + REG_OFFSET_OUT_STS);
    hda_outb(in->base_port + REG_OFFSET_OUT_STS, byte | 0xe);

    hda_outl(in->base_port + REG_OFFSET_OUT_CBL, BDL_ENTRIES * BDL_BUFSZ);

    word = hda_inw(in->base_port + REG_OFFSET_OUT_STLVI);
    word &= ~0xff;
    word |= (BDL_ENTRIES - 1);
    hda_outw(in->base_port + REG_OFFSET_OUT_STLVI, word);

    // set input format
    hda_set_input_format(hda, in);

    // set stream channel (again, we are using stream 2 as the first input stream)
    hda_send_verb(hda, hda_make_verb(codec, node, VERB_SET_STREAM_CHANNEL | (2 << 4)), &qword);

    // enable IRQs from this stream
    dword = hda_inl(REG_INTCTL);
    dword |= 0xff;
    hda_outl(REG_INTCTL, dword);

    // add to device struct
    in->next = NULL;

    if(hda->in == NULL)
    {
        hda->in = in;
    }
    else
    {
        struct hda_in_t *tmp = hda->in;

        while(tmp->next)
        {
            tmp = tmp->next;
        }

        tmp->next = in;
    }

    return 0;
}


static inline void free_path_segments(struct path_segment_t *seg)
{
    struct path_segment_t *next;

    while(seg)
    {
        next = seg->next;
        kfree(seg);
        seg = next;
    }
}


static inline
struct path_segment_t *alloc_path_segment(struct hda_dev_t *hda, int codec, int node, 
                                          uint8_t type, uint8_t is_input)
{
    struct path_segment_t *seg;

    if(!(seg = kmalloc(sizeof(struct path_segment_t))))
    {
        kpanic("hda: failed to allocate memory for path segment\n");
    }

    seg->type = type;
    seg->codec = codec;
    seg->node = node;
    seg->next_index = 0;
    seg->next = NULL;
    seg->is_input = is_input;

    if(type == WIDGET_PIN)           // pin complex
    {
        seg->pin_config = hda_get_verb_response(hda, codec, node, VERB_GET_CONFIG_DEFAULT);
        seg->pin_sense = hda_get_verb_response(hda, codec, node, VERB_GET_PIN_SENSE);
    }
    else
    {
        seg->pin_config = 0;
    }

    return seg;
}


static struct path_segment_t *next_path_segment(struct hda_dev_t *hda,
                                                int codec, int node,
                                                int min_node, int max_node,
                                                uint8_t is_input)
{
    struct path_segment_t *seg, *next;
    struct path_segment_t *best_fallback = NULL;
    uint32_t cap;
    uint8_t type;
    uint32_t n, conn;
    int i, index, shift;

    if(node < min_node || node > max_node)
    {
        return NULL;
    }

    cap = hda_get_codec_param(hda, codec, node, WIDGET_PARAM_WIDGET_CAPS);

    if(cap == 0xffffffff || cap == 0)
    {
        return NULL;
    }

    type = ((cap >> 20) & 0xf);
    //printk("next_path_segment: cap 0x%x, type 0x%x\n", cap, type);

    n = hda_get_codec_param(hda, codec, node, WIDGET_PARAM_CONNLIST_LEN);
    //printk("next_path_segment: n %d\n", n);

    if(n == 0)
    {
        uint8_t expected = is_input ? WIDGET_PIN : WIDGET_OUTPUT;
        //printk("next_path_segment: type %d, expected %d\n", type, expected);

        if(type != expected)
        {
            return NULL;
        }

        if(is_input && type == WIDGET_PIN)
        {
            uint32_t cfg = hda_get_verb_response(hda, codec, node, VERB_GET_CONFIG_DEFAULT);

            if(CONF_PORT_CONN(cfg) == 0x1)
            {
                return NULL;
            }
        }

        return alloc_path_segment(hda, codec, node, type, is_input);
    }

    for(i = 0; i < (int)(n & 0x7f); i++)
    {
        if(n & 0x80)        // long form node ids
        {
            index = i & ~1;
            shift = 16 * (i & 1);
        }
        else                // short form node ids
        {
            index = i & ~3;
            shift = 8 * (i & 3);
        }

        conn = hda_get_verb_response(hda, codec, node, VERB_GET_CONN_LIST | index);
        conn >>= shift;

        if(n & 0x80)
        {
            conn &= 0x7fff;
        }
        else
        {
            conn &= 0x7f;
        }

        if((next = next_path_segment(hda, codec, conn, min_node, max_node, is_input)))
        {
            struct path_segment_t *tail = next;
            struct path_segment_t *leaf = next;

            while(tail->next)
            {
                tail = tail->next;
            }

            while(leaf->next)
            {
                leaf = leaf->next;
            }

            seg = alloc_path_segment(hda, codec, node, type, is_input);
            seg->next_index = i;
            tail->next = seg;

            if(is_input && leaf->type == WIDGET_PIN &&
               (CONF_PORT_CONN(leaf->pin_config) == 0x2 ||
                CONF_PORT_CONN(leaf->pin_config) == 0x3))
            {
                return next;
            }

            if(!best_fallback)
            {
                best_fallback = next;
            }
            else
            {
                free_path_segments(next);
            }
        }
    }

    return best_fallback;
}


static void print_path_segment(struct path_segment_t *seg, int level)
{
    static char *widget_types[] = { "audio output", "input", "mixer", "selector",
                                    "pin complex", "power", "volume knob",
                                    "beep generator" };
    static char *pin_conn_types[] = { "jack", "no conn", "fixed dev", "jack/fixed dev" };
    static char *pin_dev_types[] = { "line out", "speaker", "headphones", "CD", "SPDIF out",
                                     "other digital out", "modem line", "modem handset",
                                     "line in", "aux", "mic in", "telephony",
                                     "SPDIF in", "other digital in", "reserved", "other" };
    char *typestr;
    int i = level;

    if(seg->type <= 7)
    {
        typestr = widget_types[seg->type];
    }
    else if(seg->type == 15)
    {
        typestr = "vendor-defined";
    }
    else
    {
        typestr = "unknown";
    }

    while(i--)
    {
        printk("  ");
    }

    printk("%d %s (", seg->node, typestr);

    if(seg->type == WIDGET_PIN)
    {
        uint8_t devtype = (seg->pin_config >> 20) & 0x0f;
        uint8_t portconn = (seg->pin_config >> 30) & 0x03;
        uint8_t sense = (seg->pin_sense >> 31) & 0x01;

        printk("%s, %s, %s", pin_conn_types[portconn], 
                             pin_dev_types[devtype],
                             sense ? "sense" : "no sense");
    }

    printk(")%s", seg->next ? " ->\n" : "\n");

    if(seg->next)
    {
        print_path_segment(seg->next, level + 1);
    }
}


/*
 * Helper function to check if a headphone is connected.
 */
static int hda_is_jack_plugged(volatile struct hda_dev_t *hda, struct path_segment_t *seg)
{
    if(seg->type == WIDGET_PIN)
    {
        uint32_t response = hda_get_verb_response(hda, seg->codec, seg->node, VERB_GET_PIN_SENSE);
        return (response & (1ULL << 31)) != 0;
    }

    return seg->next ? hda_is_jack_plugged(hda, seg->next) : 0;
}


/*
 * Helper function to enable detection of headphones (hot plugging).
 */
static void hda_enable_jack_detection(struct hda_dev_t *hda, struct path_segment_t *seg, uint8_t tag)
{
    if(seg->type == WIDGET_PIN)
    {
        uint64_t qword;

        /*
         * Payload Layout for Unsolicited Enable:
         * Bit 7: Enable Bit (1 = Active)
         * Bits 3:0: Tag (A unique identifier code)
         */
        uint8_t payload = (1 << 7) | tag; 

        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node, 
                                         VERB_SET_UNSOLICITED_ENABLE | payload), &qword);
        return;
    }

    if(seg->next)
    {
        hda_enable_jack_detection(hda, seg->next, tag);
    }
}


static uint8_t hda_calc_default_gain(uint32_t amp_caps)
{
    uint8_t num_steps = (amp_caps >> 8) & 0x7f;
    uint8_t offset = amp_caps & 0x7f;
    uint8_t gain;

    if(num_steps == 0)
    {
        return 0;
    }

    // Use offset (unity/0 dB) if within range, otherwise ~50% of steps
    if(offset > 0 && offset <= num_steps)
    {
        gain = offset;
    }
    else
    {
        gain = num_steps / 2;
    }

    if(gain > num_steps)
    {
        gain = num_steps;
    }

    return gain & 0x7f; // bit 7 = 0 (unmuted)
}


static void activate_path(volatile struct hda_dev_t *hda, struct path_segment_t *seg)
{
    uint32_t eapd_btl;
    uint64_t qword;

    if(seg->next)
    {
        activate_path(hda, seg->next);
    }

    hda_send_verb(hda, hda_make_verb(seg->codec, seg->node, VERB_SET_POWER_STATE | 0), &qword);
    tick_delay(5);

    if(seg->type == WIDGET_PIN)
    {
        uint32_t ctrl;

        ctrl = hda_get_verb_response(hda, seg->codec, seg->node, VERB_GET_PIN_CONTROL);

        if(seg->is_input)
        {
            uint32_t pin_caps = hda_get_codec_param(hda, seg->codec, seg->node,
                                                    WIDGET_PARAM_PIN_CAPS);
            uint32_t vref = 0;

            ctrl |= 0x20;       // enable input
            ctrl &= ~0x40;      // disable output

            if(pin_caps != 0xffffffff)
            {
                if(pin_caps & (1u << 10))       // 80% VREF supported
                {
                    vref = 0x5u;
                }
                else if(pin_caps & (1u << 9))   // 50% VREF supported
                {
                    vref = 0x4u;
                }
                else if(pin_caps & (1u << 8))   // Grounded VREF supported
                {
                    vref = 0x1u;
                }
            }

            if(vref != 0)
            {
                ctrl = (ctrl & ~0x7u) | vref;
            }
        }
        else
        {
            ctrl |= 0x40;       // enable output
            ctrl &= ~0x20;      // disable input
        }

        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node, 
                                                VERB_SET_PIN_CONTROL | ctrl), &qword);

        // EAPD applies only to external amplifiers/speakers, but won't hurt to enable
        eapd_btl = hda_get_verb_response(hda, seg->codec, seg->node, VERB_GET_EAPD_BTL);
        eapd_btl |= 0x02;
        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node, 
                                            VERB_SET_EAPD_BTL | eapd_btl), &qword);

        // Unmute the Pin's capabilities
        // Input pins often use input amps (0x7000), output pins use output amps (0xb000)
        uint16_t amp_verb = seg->is_input ? 0x707f : 0xb07f;
        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node,
                                            VERB_SET_AMP_GAIN_MUTE | amp_verb), &qword);
    }
    else if(seg->type == WIDGET_MIXER)
    {
        uint16_t amp_verb = seg->is_input ? 0x707f : 0xb07f;
        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node,
                                            VERB_SET_AMP_GAIN_MUTE | amp_verb), &qword);
    }
    else if(seg->type == WIDGET_OUTPUT)
    {
        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node,
                                            VERB_SET_AMP_GAIN_MUTE | 0xb07f), &qword);

        hda_add_codec_output(hda, seg->codec, seg->node);
    }
    else if(seg->type == WIDGET_INPUT)
    {
        // ADCs use Input Amplifiers (0x7000) to control recording volume
        // Unmute it
        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node, 
                                            VERB_SET_AMP_GAIN_MUTE | 0x707f), &qword);

        hda_add_codec_input(hda, seg->codec, seg->node); 
    }
    else if(seg->type == WIDGET_SELECTOR)
    {
        uint32_t out_caps = hda_get_codec_param(hda, seg->codec, seg->node,
                                                WIDGET_PARAM_OUT_AMP_CAPS);

        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node,
                                         VERB_SET_CONN_SELECT | seg->next_index), &qword);

        if(out_caps != 0xffffffff && (((out_caps >> 8) & 0x7f) > 0))
        {
            uint8_t gain = hda_calc_default_gain(out_caps);
            hda_send_verb(hda, hda_make_verb(seg->codec, seg->node,
                                             VERB_SET_AMP_GAIN_MUTE | 0xb000 | gain), &qword);
        }

        uint16_t amp_dir = seg->is_input ? 0x7000 : 0xb000;

        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node,
                                         VERB_SET_AMP_GAIN_MUTE | amp_dir |
                                         (seg->next_index << 8)), &qword);
    }
}


static void deactivate_path(volatile struct hda_dev_t *hda, struct path_segment_t *seg)
{
    uint64_t qword;
    uint32_t ctrl;

    // We only modify the first segment in the chain (the physical Pin Complex)
    if(seg->type == WIDGET_PIN)
    {
        ctrl = hda_get_verb_response(hda, seg->codec, seg->node, VERB_GET_PIN_CONTROL);

        // Shut off the transmission circuits
        // Deactivate Bit 6 (Out-Enable) and Bit 5 (In-Enable) 
        ctrl &= ~(0x40 | 0x20); 
        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node, 
                                         VERB_SET_PIN_CONTROL | ctrl), &qword);

        // Mute the Amplifier
        // Payload: 0xb080 -> Mute = 1, Gain Index = 0
        hda_send_verb(hda, hda_make_verb(seg->codec, seg->node,
                                         VERB_SET_AMP_GAIN_MUTE | 0xb080), &qword);

        // Force the node into a low-power D3 state to conserve power
        // hda_send_verb(hda, hda_make_verb(seg->codec, seg->node, VERB_SET_POWER_STATE | 3), &qword);
    }
    else if(seg->next)
    {
        deactivate_path(hda, seg->next);
    }
}


static void deactivate_output_paths(volatile struct hda_dev_t *hda)
{
    int j;

    for(j = 0; j < hda->headphone_count; j++)
    {
        deactivate_path(hda, hda->headphone_path[j]);
    }

    for(j = 0; j < hda->speaker_count; j++)
    {
        deactivate_path(hda, hda->speaker_path[j]);
    }

    for(j = 0; j < hda->lineout_count; j++)
    {
        deactivate_path(hda, hda->lineout_path[j]);
    }
}


static void activate_output_path(volatile struct hda_dev_t *hda, int print_paths)
{
    if(hda->selected_output_path)
    {
        if(print_paths)
        {
            printk("hda: activating output path:\n");
            print_path_segment(hda->selected_output_path, 1);
        }

        activate_path(hda, hda->selected_output_path);
    }
    else if(print_paths)
    {
        printk("hda: could not find an output path\n");
    }
}


static void hda_select_output_path(volatile struct hda_dev_t *hda, int print_paths)
{
    int j;

    hda->selected_output_path = NULL;

    for(j = 0; j < hda->headphone_count; j++)
    {
        if(print_paths)
        {
            printk("hda: found headphone path:\n");
            print_path_segment(hda->headphone_path[j], 1);
        }

        // if jack is connected, prioritise this output
        if(hda_is_jack_plugged(hda, hda->headphone_path[j]))
        {
            hda->selected_output_path = hda->headphone_path[j];
        }
    }

    for(j = 0; j < hda->speaker_count; j++)
    {
        if(print_paths)
        {
            printk("hda: found speaker path:\n");
            print_path_segment(hda->speaker_path[j], 1);
        }

        if(!hda->selected_output_path)
        {
            hda->selected_output_path = hda->speaker_path[j];
        }
    }

    for(j = 0; j < hda->lineout_count; j++)
    {
        if(print_paths)
        {
            printk("hda: found line out path:\n");
            print_path_segment(hda->lineout_path[j], 1);
        }

        if(!hda->selected_output_path)
        {
            hda->selected_output_path = hda->lineout_path[j];
        }
    }
}


static void hda_enum_widgets(struct hda_dev_t *hda, int codec)
{
    uint64_t qword;
    uint32_t vendor, revision, subnodes, widgets;
    int first_widget, widget_count, last_widget;
    int first_node, node_count, i, j;
    int in_path_count = 0;
    struct path_segment_t *out_path;
    struct path_segment_t *chosen_in_path = NULL, *in_paths[32];

    if((vendor = hda_get_codec_param(hda, codec, 0, 
                                     WIDGET_PARAM_VENDOR_ID)) == 0xffffffff)
    {
        printk("hda: ignoring device with vendor id 0x%x\n", vendor);
        screen_refresh(NULL);
        return;
    }

    revision = hda_get_codec_param(hda, codec, 0, WIDGET_PARAM_REVISION_ID);
    subnodes = hda_get_codec_param(hda, codec, 0, WIDGET_PARAM_SUBNODE_COUNT);

    first_node = (subnodes >> 16) & 0xff;
    node_count = (subnodes & 0xff);

    printk("hda: codec %d - vendorid 0x%x, revid 0x%x, %d func groups "
           "starting at %d\n",
            codec, vendor, revision, node_count, first_node);
    //screen_refresh(NULL);

    for(i = first_node; i < first_node + node_count; i++)
    {
        uint32_t f = hda_get_codec_param(hda, codec, i, 
                                         WIDGET_PARAM_FUNC_GROUP_TYPE);

        widgets = hda_get_codec_param(hda, codec, i, WIDGET_PARAM_SUBNODE_COUNT);
        first_widget = (widgets >> 16) & 0xff;
        widget_count = (widgets & 0xff);
        last_widget = first_widget + widget_count - 1;

        printk("hda: func group type 0x%x (codec %d, node %d) - widgets %d - %d\n", 
               (f & 0xff), codec, i, first_widget, first_widget + widget_count - 1);

        if((f & 0xff) != FN_GROUP_AUDIO)
        {
            // not an audio function group
            continue;
        }

        hda_send_verb(hda, hda_make_verb(codec, i, VERB_SET_POWER_STATE | 0), &qword);
        tick_delay(5);

        for(j = first_widget; j < first_widget + widget_count; j++)
        {
            uint32_t cap;
            uint8_t type;

            cap = hda_get_codec_param(hda, codec, j, WIDGET_PARAM_WIDGET_CAPS);
            type = ((cap >> 20) & 0xf);
            //printk("hda_enum_widgets: cap 0x%x, type 0x%x\n", cap, type);

            // collect the paths of all pin widgets
            if(type == WIDGET_PIN)
            {
                if((out_path = next_path_segment(hda, codec, j, first_widget, last_widget, 0)))
                //if((out_paths[out_path_count] = next_path_segment(hda, codec, j, 0)))
                {
                    uint32_t config = hda_get_verb_response(hda, codec, j, VERB_GET_CONFIG_DEFAULT);
                    //uint32_t config = out_path->pin_config;
                    //printk("hda_enum_widgets: pin config 0x%x, conn 0x%x\n", config, CONF_PORT_CONN(config));

                    if(CONF_PORT_CONN(config) == 0x1)   // no device connected
                    {
                        free_path_segments(out_path);
                    }
                    else
                    {
                        uint8_t dev_type = CONF_DEVICE(config);
                        //uint8_t assoc = CONF_ASSOC(config);
                        //uint8_t seq = CONF_SEQUENCE(config);
                        //printk("hda_enum_widgets: pin dev_type 0x%x, seq 0x%x\n", dev_type, seq);

                        if(dev_type == 0x2)         // headphones
                        {
                            if(hda->headphone_count >= HDA_MAX_HEADPHONES)
                            {
                                free_path_segments(out_path);
                            }
                            else
                            {
                                hda->headphone_path[hda->headphone_count++] = out_path;
                            }
                        }
                        else if(dev_type == 0x1)    // speaker
                        {
                            if(hda->speaker_count >= HDA_MAX_SPEAKERS)
                            {
                                free_path_segments(out_path);
                            }
                            else
                            {
                                hda->speaker_path[hda->speaker_count++] = out_path;
                            }
                        }
                        else if(dev_type == 0x0)    // line out
                        {
                            if(hda->lineout_count >= HDA_MAX_LINE_OUTS)
                            {
                                free_path_segments(out_path);
                            }
                            else
                            {
                                hda->lineout_path[hda->lineout_count++] = out_path;
                            }
                        }
                        else
                        {
                            free_path_segments(out_path);
                        }
                    }
                }
            }
            else if(type == WIDGET_INPUT)
            {
                if((in_paths[in_path_count] = next_path_segment(hda, codec, j, first_widget, last_widget, 1)))
                {
                    in_path_count++;
                }
            }
        }
    }

    for(j = 0; j < hda->headphone_count; j++)
    {
        // enable hot plugging detection
        // use path index + 1 as a tag
        hda_enable_jack_detection(hda, hda->headphone_path[j], j + 1);
    }

    hda_select_output_path(hda, 1);
    deactivate_output_paths(hda);
    activate_output_path(hda, 1);

    int best_in_score = 0;

    for(j = 0; j < in_path_count; j++)
    {
        struct path_segment_t *cur = in_paths[j];
        int score = 0;

        printk("hda: found input path:\n");
        print_path_segment(in_paths[j], 1);

        while(cur)
        {
            if(cur->type == WIDGET_PIN)
            {
                uint8_t portconn = CONF_PORT_CONN(cur->pin_config);
                uint8_t devtype = CONF_DEVICE(cur->pin_config);

                if(portconn != 0x1 && (devtype == 0x8 || devtype == 0xa))
                {
                    // Prefer fixed/internal (2 or 3) over jack (0)
                    score = (portconn == 0x2 || portconn == 0x3) ? 2 : 1;
                }
            }
            cur = cur->next;
        }

        if(score > best_in_score)
        {
            best_in_score = score;
            chosen_in_path = in_paths[j];
        }
    }

    if(!chosen_in_path && in_path_count > 0)
    {
        chosen_in_path = in_paths[0];
    }

    if(chosen_in_path)
    {
        printk("hda: activating input path:\n");
        print_path_segment(chosen_in_path, 1);
        activate_path(hda, chosen_in_path);
    }

    // free temp memory
    for(j = 0; j < in_path_count; j++)
    {
        free_path_segments(in_paths[j]);
    }
}


int hda_init(struct pci_dev_t *pci)
{
    struct hda_dev_t *hda;
    uintptr_t bar0;
    int timeout;
    uint32_t dword;
    uint16_t word, i;
    uint8_t byte;
    int res = 0;
    char buf[8];
    
    if(!(hda = kmalloc(sizeof(struct hda_dev_t))))
    {
        printk("hda: insufficient memory to init device\n");
        return -ENOMEM;
    }
    
    A_memset(hda, 0, sizeof(struct hda_dev_t));
    
    printk("hda: found intel high definition audio (HDA) device\n");
    //printk("bar0 0x%x\n", pci->bar[0]);
    hda->iosize = pci_get_io_size(pci, 0);

    // check whether I/O is memory-mapped or normal I/O
    if((pci->bar[0] & 0x1))
    {
        // I/O
        hda->iobase = pci->bar[0] & ~0x3;
    }
    else
    {
        // MMIO
        bar0 = pci_get_bar_addr(pci, 0);
        bar0 &= ~0xf;
        hda->iobase = mmio_map(bar0, bar0 + hda->iosize);
        hda->mmio = 1;
    }

    pci->unit = last_unit++;
    hda->devid = TO_DEVID(14, pci->unit);
    hda->pci = pci;

    if(!first_hda)
    {
        first_hda = hda;
    }
    else
    {
        struct hda_dev_t *tmp = first_hda;

        while(tmp->next)
        {
            tmp = tmp->next;
        }

        tmp->next = hda;
    }

    // register IRQ handler
    ksprintf(buf, 8, "hda%d", pci->unit);
    pci_register_irq_handler(pci, hda_intr, buf);

    pci_enable_busmastering(pci);
    pci_enable_interrupts(pci);
    pci_enable_memoryspace(pci);

    // alloc memory for RIRB & CORB buffers
    if(!(hda->pcorb = (uintptr_t)pmmngr_alloc_block()))
    {
        res = -ENOMEM;
        goto err;
    }

    hda->corb = (uint32_t *)mmio_map(hda->pcorb, hda->pcorb + PAGE_SIZE);
    A_memset(hda->corb, 0, PAGE_SIZE);

    if(!(hda->prirb = (uintptr_t)pmmngr_alloc_block()))
    {
        res = -ENOMEM;
        goto err;
    }

    hda->rirb = (uint64_t *)mmio_map(hda->prirb, hda->prirb + PAGE_SIZE);
    A_memset((void *)hda->rirb, 0, PAGE_SIZE);

    // reset
    hda_outl(REG_GLOBCTL, 1);

    // wait 200 msecs (20 ticks at a rate of 100 ticks per sec)
    timeout = 20;

    while((hda_inl(REG_GLOBCTL) & 0x1) == 0 && timeout--)
    {
        tick_delay(1);
    }

    if(timeout <= 0)
    {
        printk("hda: device reset timeout\n");
        res = -ETIMEDOUT;
        goto err;
    }

    // disable ints
    hda_outl(REG_INTCTL, 0);

    // stop CORB/RIRB
    hda_outb(REG_CORBCTL, 0);
    hda_outb(REG_RIRBCTL, 0);

    // wait 200 msecs (20 ticks at a rate of 100 ticks per sec)
    timeout = 20;

    while(((hda_inl(REG_CORBCTL) & 0x2) ||
          (hda_inl(REG_RIRBCTL) & 0x2)) && timeout--)
    {
        tick_delay(1);
    }

    if(timeout <= 0)
    {
        printk("hda: device reset timeout\n");
        res = -ETIMEDOUT;
        goto err;
    }

    // get number of I/O ports
    word = hda_inw(REG_GLOBCAP);
    hda->nout = (word >> 12) & 0x0f;
    hda->nin = (word >> 8) & 0x0f;
    hda->nbi = (word >> 3) & 0x0f;

    printk("hda: iobase " _XPTR_ " (%s), sz 0x%x, cap 0x%x, "
           "nin 0x%x, nout 0x%x, nbi 0x%x\n",
            hda->iobase, hda->mmio ? "MMIO" : "IO", hda->iosize,
            word, hda->nin, hda->nout, hda->nbi);

    // turn DMA off
    hda_outl(REG_DPLBASE, 0);

    // setup CORB
    byte = hda_inb(REG_CORBSIZE);

    // if more than one size is supported, make sure we choose the
    // largest one and set it
    if(byte & (1 << 6))
    {
        byte = (byte & ~0x3) | 0x2;
        hda->ncorb = 256;
    }
    else if(byte & (1 << 5))
    {
        byte = (byte & ~0x3) | 0x1;
        hda->ncorb = 16;
    }
    else if(byte & (1 << 4))
    {
        hda->ncorb = 2;
    }
    else
    {
        printk("hda: unknown CORB size!\n");
        res = -EINVAL;
        goto err;
    }

    hda_outb(REG_CORBSIZE, byte);

    // setup RIRB
    byte = hda_inb(REG_RIRBSIZE);

    // if more than one size is supported, make sure we choose the
    // largest one and set it
    if(byte & (1 << 6))
    {
        byte = (byte & ~0x3) | 0x2;
        hda->nrirb = 256;
    }
    else if(byte & (1 << 5))
    {
        byte = (byte & ~0x3) | 0x1;
        hda->nrirb = 16;
    }
    else if(byte & (1 << 4))
    {
        hda->nrirb = 2;
    }
    else
    {
        printk("hda: unknown RIRB size!\n");
        res = -EINVAL;
        goto err;
    }

    hda_outb(REG_RIRBSIZE, byte);

    // setup CORB/RIRB base addresses
    hda_outl(REG_CORBLBASE, hda->pcorb & 0xffffffff);
    hda_outl(REG_CORBUBASE, hda->pcorb >> 32);
    hda_outl(REG_RIRBLBASE, hda->prirb & 0xffffffff);
    hda_outl(REG_RIRBUBASE, hda->prirb >> 32);

    // reset CORB/RIRB pointers
    hda_outw(REG_CORBWP, 0);
    hda_outw(REG_CORBRP, 0x8000);
    hda_outw(REG_RIRBWP, 0x8000);
    
    printk("hda: CORB sz %d, RIRB sz %d\n", hda->ncorb, hda->nrirb);

    /*
     * The standard says about bit 15 in the CORBRP register:
     *     Software writes a 1 to this bit to reset the CORB Read Pointer to 0
     *     and clear any residual pre-fetched commands in the CORB hardware 
     *     buffer within the controller. The hardware will physically update
     *     this bit to 1 when the CORB pointer reset is complete. Software must
     *     read a 1 to verify that the reset completed correctly. Software must
     *     clear this bit back to 0, by writing a 0, and then read back the 0 
     *     to verify that the clear completed correctly. The CORB DMA engine 
     *     must be stopped prior to resetting the Read Pointer or else DMA
     *     transfer may be corrupted.
     */
    timeout = 20;

    // read until bit 15 is set
    while(!(hda_inw(REG_CORBRP) & 0x8000) && timeout--)
    {
        tick_delay(1);
    }

    if(timeout <= 0)
    {
        printk("hda: CORBRP reset timeout (1)\n");
        res = -ETIMEDOUT;
        goto err;
    }

    // reset bit 15
    hda_outw(REG_CORBRP, 0);
    timeout = 20;

    // ensure we read back 0 in bit 15
    while((hda_inw(REG_CORBRP) & 0x8000) && timeout--)
    {
        tick_delay(1);
    }

    if(timeout <= 0)
    {
        printk("hda: CORBRP reset timeout (2)\n");
        res = -ETIMEDOUT;
        goto err;
    }

    if(timeout <= 0)
    {
        printk("hda: CORB/RIRB reset timeout (0x%x, 0x%x)\n", 
               hda_inw(REG_CORBRP), hda_inw(REG_RIRBWP));
        res = -ETIMEDOUT;
        goto err;
    }

    // disable wake IRQs
    word = hda_inw(REG_WAKEEN);
    hda_outw(REG_WAKEEN, word & ~0x7fU);
    //hda_outw(REG_WAKEEN, 0xffff);

    // enable IRQs and unsolicited responses
    dword = hda_inl(REG_GLOBCTL);
    hda_outl(REG_GLOBCTL, dword | 0x100);
    hda_outl(REG_INTCTL, 0xC0000000);
    hda_outw(REG_RINTCNT, 1);

    // start RIRB/CORB
    byte = hda_inb(REG_CORBCTL);
    hda_outb(REG_CORBCTL, byte | 0x03);
    byte = hda_inb(REG_RIRBCTL);
    hda_outb(REG_RIRBCTL, byte | 0x03);

    // wait at least 521 usecs to ensure codecs reset and registered
    tick_delay(10);

    word = hda_inw(REG_STATESTS);
    printk("hda: device status 0x%x\n", word);

    for(i = 0; i < 16; i++)
    {
        //printk("i %d,", i);

        if((word & (1 << i)))
        {
            printk("hda: found device at index %d\n", i);
            //screen_refresh(NULL);

            hda_enum_widgets(hda, i);
            //for(;;);
        }
    }

    hda_set_volume(hda, 255, 1);

    printk("hda: done\n");
    //screen_refresh(NULL);
    //for(;;);

    return 0;


err:

    if(hda->mmio)
    {
        vmmngr_free_pages(hda->iobase, hda->iosize);
        hda->iobase = 0;
        hda->iosize = 0;
    }

    if(hda->pcorb)
    {
        vmmngr_free_pages((virtual_addr)hda->corb, PAGE_SIZE);
        hda->pcorb = 0;
        hda->corb = 0;
    }

    if(hda->prirb)
    {
        vmmngr_free_pages((virtual_addr)hda->rirb, PAGE_SIZE);
        hda->prirb = 0;
        hda->rirb = 0;
    }

    //kfree(hda);
    return res;
}


/*
 * Intel HDA IRQ callback function.
 */
int hda_intr(struct regs *r, void *arg)
{
    UNUSED(r);

    //printk("hda_intr:\n");
    //screen_refresh(NULL);
    //__asm__ __volatile__("xchg %%bx, %%bx"::);

    struct pci_dev_t *pci = arg;
    volatile struct hda_dev_t *hda = first_hda;
    struct hda_out_t *out;
    struct hda_in_t *in;
    volatile uint32_t isr;
    volatile uint8_t sts;
    int claimed = 0;

    while(hda)
    {
        if(hda->pci == pci)
        {
            break;
        }

        hda = hda->next;
    }

    if(!hda)
    {
        //printk("hda_intr: not from here\n");
        return 0;
    }

    sts = hda_inb(REG_RIRBSTS);

    if(sts & 0x5)
    {
        // check for unsolicited responses
        uint16_t rp1 = hda_inw(REG_RIRBWP);
        // loop from last read pointer up to rp1
        uint64_t raw_response = hda->rirb[(rp1) % hda->nrirb];

        /*
         * HDA Spec Section 4.4.2: Unsolicited Response Format
         * Bit 63: Response Type (1 = Unsolicited Response)
         * Bits 61:56: Tag value assigned by software
         */
        if((raw_response & (1ULL << 63)) != 0) 
        {
            uint8_t fired_tag = (raw_response >> 56) & 0x3F;
            //printk("hda_intr: fired_tag 0x%x\n", fired_tag);

            if(fired_tag < hda->headphone_count) 
            {
                hda_select_output_path(hda, 0);
                deactivate_output_paths(hda);
                activate_output_path(hda, 0);
            }
        }

        /*
        if(sts & 0x4)
        {
            printk("hda: RIRB overrun\n");
        }
        */

        // clear the overrun and IRQ flags
        hda_outb(REG_RIRBSTS, sts | 0x5);
        claimed = 1;
    }

    out = hda->out;

    while(out)
    {
        uint8_t outsts;
        
        outsts = hda_inb(out->base_port + REG_OFFSET_OUT_STS);

        if(outsts == 0)
        {
            out = out->next;
            continue;
        }
        
        // buffer completed?
        if(outsts & 0x4)
        {
            // if the read pointer has moved past the last written buffer,
            // stop playing -- decision is made based on 3 vars: last link
            // position, new link position, and current circular buffer position
            volatile uint32_t new_linkpos = hda_inl(out->base_port + REG_OFFSET_OUT_LPIB);

            if((out->last_linkpos < out->bufpos && out->bufpos < new_linkpos) ||
               (new_linkpos < out->last_linkpos && out->last_linkpos < out->bufpos) ||
               (out->bufpos < new_linkpos && new_linkpos < out->last_linkpos))
            {
                hda_play_stop(hda, 0);
            }

            /*
            switch_tty(1);
            printk("*** link pos %x, %x\n", out->last_linkpos, new_linkpos);
            */

            out->last_linkpos = new_linkpos;
        }
        
        hda_outb(out->base_port + REG_OFFSET_OUT_STS, outsts);
        claimed = 1;
        out = out->next;
    }

    in = hda->in;

    while(in)
    {
        uint8_t insts = hda_inb(in->base_port + REG_OFFSET_OUT_STS);

        if(insts == 0)
        {
            in = in->next;
            continue;
        }

        // buffer completed?
        if(insts & 0x4)
        {
            volatile uint32_t new_linkpos = hda_inl(in->base_port + REG_OFFSET_OUT_LPIB);
            in->last_linkpos = new_linkpos;
        }

        hda_outb(in->base_port + REG_OFFSET_OUT_STS, insts);
        claimed = 1;
        in = in->next;
    }

    isr = hda_inl(REG_INTSTS);

    if(isr != 0)
    {
        hda_outl(REG_INTSTS, isr);
    }

    return claimed;
}


static void wait_for_buffer(struct hda_dev_t *hda, uint32_t bufindex)
{
    volatile int playing = (hda->flags & HDA_FLAG_PLAYING);
    uint32_t read_bufindex;

    while(playing)
    {
        hda->out->last_linkpos = hda_inl(hda->out->base_port + REG_OFFSET_OUT_LPIB);
        read_bufindex = hda->out->last_linkpos / BDL_BUFSZ;

        if(read_bufindex != bufindex)
        {
            return;
        }

        //scheduler();
        //__asm__ __volatile__("pause":::);
        set_task_waking_signal(this_core->cur_task, 0);
        __sync_and_and_fetch(&this_core->cur_task->properties, ~PROPERTY_SELECT_EVENT);
        block_task_timeout(this_core->cur_task, 1);

        playing = (hda->flags & HDA_FLAG_PLAYING);
    }
}


static long write_into_buffer(struct hda_dev_t *hda, char *buf, size_t len, size_t bufoff)
{
    char *dest;
    long bufindex = hda->out->bufpos / BDL_BUFSZ;

    wait_for_buffer(hda, bufindex);

    if(bufindex >= BDL_ENTRIES)
    {
        return -EAGAIN;
    }

    dest = (char *)(hda->out->vbdl[bufindex] + bufoff);
    A_memcpy(dest, buf, len);

    hda->out->bufpos += len;

    if(hda->out->bufpos >= (BDL_BUFSZ * BDL_ENTRIES))
    {
        hda->out->bufpos = 0;
    }

    return bufindex;
}


ssize_t hda_write_buf(struct hda_dev_t *hda, char *buf, size_t len)
{
    size_t towrite, remaining = len;
    size_t bufoff;
    long last_buf_index = 0;
    char *src = buf;

    while(remaining > 0)
    {
        bufoff = hda->out->bufpos % BDL_BUFSZ;
        towrite = MIN(remaining, BDL_BUFSZ - bufoff);
        last_buf_index = write_into_buffer(hda, src, towrite, bufoff);
        src += towrite;
        remaining -= towrite;
    }

    // there must be at least 2 valid entries in the buffer descriptor
    // list before DMA can work
    if(!(hda->flags & HDA_FLAG_PLAYING) && last_buf_index >= 2)
    {
        hda_play_stop(hda, 1);
    }

    hda->bytes_played += len;

    return len;
}


static void wait_for_input_buffer(struct hda_dev_t *hda, uint32_t bufindex)
{
    volatile int recording = (hda->flags & HDA_FLAG_RECORDING);
    uint32_t read_bufindex;

    while(recording)
    {
        hda->in->last_linkpos = hda_inl(hda->in->base_port + REG_OFFSET_OUT_LPIB);
        read_bufindex = hda->in->last_linkpos / BDL_BUFSZ;

        if(read_bufindex != bufindex)
        {
            return;
        }

        set_task_waking_signal(this_core->cur_task, 0);
        __sync_and_and_fetch(&this_core->cur_task->properties, ~PROPERTY_SELECT_EVENT);
        block_task_timeout(this_core->cur_task, 1);

        recording = (hda->flags & HDA_FLAG_RECORDING);
    }
}


ssize_t hda_read_buf(struct hda_dev_t *hda, char *buf, size_t len)
{
    size_t remaining = len;
    size_t toread;
    size_t bufoff;
    char *dest = buf;
    char *src;
    long bufindex;

    if(!(hda->flags & HDA_FLAG_RECORDING))
    {
        hda_capture_stop(hda, 1);
    }

    while(remaining > 0)
    {
        bufoff = hda->in->bufpos % BDL_BUFSZ;
        toread = MIN(remaining, BDL_BUFSZ - bufoff);
        bufindex = hda->in->bufpos / BDL_BUFSZ;

        wait_for_input_buffer(hda, bufindex);

        if(bufindex >= BDL_ENTRIES)
        {
            return (len - remaining) > 0 ? (len - remaining) : (size_t)-EAGAIN;
        }

        src = (char *)(hda->in->vbdl[bufindex] + bufoff);
        A_memcpy(dest, src, toread);

        dest += toread;
        remaining -= toread;
        hda->in->bufpos += toread;

        if(hda->in->bufpos >= (BDL_BUFSZ * BDL_ENTRIES))
        {
            hda->in->bufpos = 0;
        }
    }

    hda->bytes_recorded += len;

    return len;
}


/*
 * Set HDA device volume.
 */
void hda_set_volume(struct hda_dev_t *hda, uint8_t vol, int overwrite)
{
    struct hda_out_t *out = hda->out;
    int meta = 0xb000;      // output amp, left & right
    uint8_t rvol;
    uint64_t response;

    while(out)
    {
        if(!vol)
        {
            rvol = 0x80;         // set the mute bit
            hda->flags |= HDA_FLAG_MUTED;
        }
        else
        {
            // scale to the gain steps
            uint8_t steps = out->amp_gain_steps ? out->amp_gain_steps : 127;

            rvol = (vol * steps) / 255;

            if(rvol > steps)
            {
                rvol = steps;
            }

            rvol &= 0x7f;       // ensure mute bit (bit 7) is clear

            hda->flags &= ~HDA_FLAG_MUTED;
            //printk("rvol %x, vol %x, steps %x\n", rvol, vol, hda->out->amp_gain_steps);
            //kpanic("^^^^^^\n");
        }

        if(overwrite)
        {
            out->vol = vol;
        }

        if(!(hda->flags & HDA_FLAG_DUMMY))
        {
            hda_send_verb(hda, hda_make_verb(out->codec, out->node,
                                             VERB_SET_AMP_GAIN_MUTE | meta | /* 127 */ rvol),
                                                  &response);
        }

        out = out->next;
    }
}


/*
 * Set HDA device output channels.
 */
int hda_set_channels(struct hda_dev_t *hda, int nchan)
{
    struct hda_out_t *out = hda->out;

    // nothing to do
    if(nchan == 0)
    {
        return 0;
    }

    // channels can be 1-16
    if(nchan > 16)
    {
        return -EINVAL;
    }

    while(out)
    {
        // only change settings if needed
        if(out->nchan != nchan)
        {
            out->nchan = nchan;

            if(!(hda->flags & HDA_FLAG_DUMMY))
            {
                hda_set_output_format(hda, out);
            }
        }

        out = out->next;
    }

    return 0;
}


/*
 * Set HDA device input channels.
 */
int hda_in_set_channels(struct hda_dev_t *hda, int nchan)
{
    struct hda_in_t *in = hda->in;

    // nothing to do
    if(nchan == 0)
    {
        return 0;
    }

    // channels can be 1-16
    if(nchan > 16)
    {
        return -EINVAL;
    }

    while(in)
    {
        // only change settings if needed
        if(in->nchan != nchan)
        {
            in->nchan = nchan;

            if(!(hda->flags & HDA_FLAG_DUMMY))
            {
                hda_set_input_format(hda, in);
            }
        }

        in = in->next;
    }

    return 0;
}


/*
 * Set HDA device input & output sample rate.
 */
int hda_set_sample_rate(struct hda_dev_t *hda, unsigned int sample_rate)
{
    struct hda_out_t *out = hda->out;
    struct hda_in_t *in = hda->in;

    switch(sample_rate)
    {
        case 0:
            return 0;

        case 48000:     // 48 kHz
            sample_rate = SR_48_KHZ;
            break;

        case 44100:     // 44.1 kHz
            sample_rate = SR_44_KHZ;
            break;

        case 96000:     // 96 kHz
            sample_rate = SR_96_KHZ;
            break;

        case 88200:     // 88.2 kHz
            sample_rate = SR_88_KHZ;
            break;

        case 144000:    // 144 kHz
            sample_rate = SR_144_KHZ;
            break;

        case 192000:    // 192 kHz
            sample_rate = SR_192_KHZ;
            break;

        case 176400:    // 176.4 kHz
            sample_rate = SR_176_KHZ;
            break;

        case 24000:     // 24 kHz
            sample_rate = SR_24_KHZ;
            break;

        case 22050:     // 22.05 kHz
            sample_rate = SR_22_KHZ;
            break;

        case 16000:     // 16 kHz
            sample_rate = SR_16_KHZ;
            break;

        case 14000:     // 14 kHz
            sample_rate = SR_14_KHZ;
            break;

        case 11025:     // 11.025 kHz
            sample_rate = SR_11_KHZ;
            break;

        case 9000:      // 9 kHz
            sample_rate = SR_9_KHZ;
            break;

        case 8000:      // 8 kHz
            sample_rate = SR_8_KHZ;
            break;

        case 6000:      // 6 kHz
            sample_rate = SR_6_KHZ;
            break;

        default:
            return -EINVAL;
    }

    while(out)
    {
        // only change settings if needed
        if(out->sample_rate != sample_rate)
        {
            out->sample_rate = sample_rate;

            if(!(hda->flags & HDA_FLAG_DUMMY))
            {
                hda_set_output_format(hda, out);
            }
        }
        
        out = out->next;
    }

    while(in)
    {
        // only change settings if needed
        if(in->sample_rate != sample_rate)
        {
            in->sample_rate = sample_rate;

            if(!(hda->flags & HDA_FLAG_DUMMY))
            {
                hda_set_input_format(hda, in);
            }
        }

        in = in->next;
    }

    return 0;
}


/*
 * Set HDA device input & output bits per sample.
 */
int hda_set_bits_per_sample(struct hda_dev_t *hda, int bits)
{
    struct hda_out_t *out = hda->out;
    struct hda_in_t *in = hda->in;

    switch(bits)
    {
        case 0:
            return 0;

        case 8:
            bits = BITS_8;
            break;

        case 16:
            bits = BITS_16;
            break;

        case 20:
            bits = BITS_20;
            break;

        case 24:
            bits = BITS_24;
            break;

        case 32:
            bits = BITS_32;
            break;

        default:
            return -EINVAL;
    }

    while(out)
    {
        // only change settings if needed
        if(out->sample_format != bits)
        {
            out->sample_format = bits;

            if(!(hda->flags & HDA_FLAG_DUMMY))
            {
                hda_set_output_format(hda, out);
            }
        }
        
        out = out->next;
    }

    while(in)
    {
        // only change settings if needed
        if(in->sample_format != bits)
        {
            in->sample_format = bits;

            if(!(hda->flags & HDA_FLAG_DUMMY))
            {
                hda_set_input_format(hda, in);
            }
        }
        
        in = in->next;
    }

    return 0;
}


/*
 * Set HDA device block size.
 */
int hda_set_blksz(struct hda_dev_t *hda, unsigned int blksz)
{
    UNUSED(hda);

    if(hda->flags & HDA_FLAG_DUMMY)
    {
        return 0;
    }

    // nothing to do
    if(blksz == 0 || blksz == BDL_BUFSZ)
    {
        return 0;
    }

    /*
     * TODO:
     */

    return -ENOSYS;
}


static inline unsigned int __sample_rate(uint32_t sample_rate)
{
    switch(sample_rate)
    {
        case SR_48_KHZ:     // 48 kHz
            return 48000;

        case SR_44_KHZ:     // 44.1 kHz
            return 44100;

        case SR_96_KHZ:     // 96 kHz
            return 96000;

        case SR_88_KHZ:     // 88.2 kHz
            return 88200;

        case SR_144_KHZ:    // 144 kHz
            return 144000;

        case SR_192_KHZ:    // 192 kHz
            return 192000;

        case SR_176_KHZ:    // 176.4 kHz
            return 176400;

        case SR_24_KHZ:     // 24 kHz
            return 24000;

        case SR_22_KHZ:     // 22.05 kHz
            return 22050;

        case SR_16_KHZ:     // 16 kHz
            return 16000;

        case SR_14_KHZ:     // 14 kHz
            return 14000;

        case SR_11_KHZ:     // 11.025 kHz
            return 11025;

        case SR_9_KHZ:      // 9 kHz
            return 9000;

        case SR_8_KHZ:      // 8 kHz
            return 8000;

        case SR_6_KHZ:      // 6 kHz
            return 6000;

        default:
            return 0;
    }
}


/*
 * Get HDA device input & output sample rate.
 */
unsigned int hda_get_sample_rate(struct hda_dev_t *hda)
{
    if(!hda->out)
    {
        if(!hda->in)
        {
            return 0;
        }

        return __sample_rate(hda->in->sample_rate);
    }

    return __sample_rate(hda->out->sample_rate);
}


static inline int __bits_per_sample(int sample_format)
{
    switch(sample_format)
    {
        case BITS_8:
            return 8;

        case BITS_16:
            return 16;

        case BITS_20:
            return 20;

        case BITS_24:
            return 24;

        case BITS_32:
            return 32;

        default:
            return 0;
    }
}


/*
 * Get HDA device input & output bits per sample.
 */
int hda_get_bits_per_sample(struct hda_dev_t *hda)
{
    if(!hda->out)
    {
        if(!hda->in)
        {
            return 0;
        }

        return __bits_per_sample(hda->in->sample_format);
    }

    return __bits_per_sample(hda->out->sample_format);
}


/*
 * Start/stop HDA device output.
 */
int hda_play_stop(volatile struct hda_dev_t *hda, int cmd)
{
    struct hda_out_t *out = hda->out;
    uint16_t ctl = 0;

    if(hda->flags & HDA_FLAG_DUMMY)
    {
        if(cmd)
        {
            hda->flags |= HDA_FLAG_PLAYING;
        }
        else
        {
            hda->flags &= ~HDA_FLAG_PLAYING;
        }

        return 0;
    }

    // play?
    if(cmd)
    {
        ctl = 0x1e;
    }
    else
    {
        ctl = 0x1c;
    }

    while(out)
    {
        hda_outw(out->base_port + REG_OFFSET_OUT_CTLL, ctl);

        if(!cmd)
        {
            out->bufpos = 0;
        }

        out = out->next;
    }

    if(cmd)
    {
        hda->flags |= HDA_FLAG_PLAYING;
    }
    else
    {
        hda->flags &= ~HDA_FLAG_PLAYING;
        hda->bytes_played = 0;
    }

    return 0;
}


/*
 * Start/stop HDA device input.
 */
int hda_capture_stop(volatile struct hda_dev_t *hda, int cmd)
{
    struct hda_in_t *in = hda->in;
    uint16_t ctl = 0;

    if(hda->flags & HDA_FLAG_DUMMY)
    {
        if(cmd)
        {
            hda->flags |= HDA_FLAG_RECORDING;
        }
        else
        {
            hda->flags &= ~HDA_FLAG_RECORDING;
        }

        return 0;
    }

    if(cmd)
    {
        ctl = 0x1e;
    }
    else
    {
        ctl = 0x1c;
    }

    while(in)
    {
        hda_outw(in->base_port + REG_OFFSET_OUT_CTLL, ctl);

        if(!cmd)
        {
            in->bufpos = 0;
        }

        in = in->next;
    }

    if(cmd)
    {
        hda->flags |= HDA_FLAG_RECORDING;
    }
    else
    {
        hda->flags &= ~HDA_FLAG_RECORDING;
        hda->bytes_recorded = 0;
    }

    return 0;
}


dev_t create_dummy_hda(void)
{
    struct hda_dev_t *hda;
    dev_t devid = TO_DEVID(14, 0);

    if(!first_hda)
    {
        first_hda = &dummy_hda;
    }
    else
    {
        hda = first_hda;

        while(hda->next)
        {
            if(hda->devid > devid)
            {
                devid = TO_DEVID(14, MINOR(hda->devid) + 1);
            }

            hda = hda->next;
        }

        hda->next = &dummy_hda;
    }

    hda = &dummy_hda;
    hda->devid = devid;
    hda->flags = HDA_FLAG_DUMMY;
    hda->next = NULL;

    hda->out = &dummy_out;
    hda->out->nchan = 2;
    hda->out->vol = 255;
    hda->out->sample_rate = 48000;
    hda->out->sample_format = BITS_16;
    hda->out->next = NULL;

    hda->in = &dummy_in;
    hda->in->nchan = 2;
    hda->in->sample_rate = 48000;
    hda->in->sample_format = BITS_16;
    hda->in->next = NULL;

    return devid;
}

