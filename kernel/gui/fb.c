/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: fb.c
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
 *  \file fb.c
 *
 *  This file implements the kernel framebuffer, which provides a high level
 *  abstraction to allow user programs to draw to the screen without knowing
 *  much of the low level details of how the screen works or how to interface
 *  with hardware.
 */

#define __USE_XOPEN_EXTENDED

#define KQUEUE_DEFINE_INLINES   1
#define KQUEUE_SIZE             TTY_BUF_SIZE

#include <errno.h>
#include <string.h>
#include <mm/mmap.h>
#include <mm/kheap.h>
#include <kernel/laylaos.h>
#include <kernel/asm.h>
#include <kernel/vga.h>
#include <kernel/tty.h>
#include <kernel/dev.h>
#include <kernel/user.h>
#include <kernel/mouse.h>
#include <kernel/task.h>
#include <gui/vbe.h>
#include <gui/fb.h>

#include "../kernel/tty_inlines.h"
#include "../bin/desktop/include/rect-struct.h"
#include "memops.h"

// get the standard terminal RGB color definitions
#include "rgb_colors.h"
#include "rgb.h"

#include "fb_font_vt100_8x16.h"
#include "fb_font_vt100_8x16_bold.h"

#define char_width          ((uint8_t)mono_char_width)
#define char_height         ((uint8_t)mono_char_height)


unsigned int line_words;

volatile struct task_t *screen_task = NULL;

uint8_t *fb_backbuf_text, *fb_backbuf_gui, *fb_cur_backbuf;

// function prototypes
static void vga_erase_display(struct tty_t *tty, uint32_t width,
                              uint32_t height, unsigned long cmd);
static void vga_erase_line(struct tty_t *tty, unsigned long cmd);
static void vga_delete_chars(struct tty_t *tty, unsigned long count);
static void vga_insert_chars(struct tty_t *tty, unsigned long count);

static void vga_move_cur_8(struct tty_t *tty);
static void vga_move_cur_16(struct tty_t *tty);
static void vga_move_cur_24(struct tty_t *tty);
static void vga_move_cur_32(struct tty_t *tty);

static void vga_hide_cur_8(struct tty_t *tty);
static void vga_hide_cur_16(struct tty_t *tty);
static void vga_hide_cur_24(struct tty_t *tty);
static void vga_hide_cur_32(struct tty_t *tty);

static void vga_enable_cursor_8(struct tty_t *tty, uint8_t cursor_start,
                                                   uint8_t cursor_end);
static void vga_enable_cursor_16(struct tty_t *tty, uint8_t cursor_start,
                                                    uint8_t cursor_end);
static void vga_enable_cursor_24(struct tty_t *tty, uint8_t cursor_start,
                                                    uint8_t cursor_end);
static void vga_enable_cursor_32(struct tty_t *tty, uint8_t cursor_start,
                                                    uint8_t cursor_end);
static void vga_tputchar(struct tty_t *tty, char c);
static void vga_scroll_up(struct tty_t *tty, uint32_t width, 
                          uint32_t screenh, uint32_t row);
static void vga_scroll_down(struct tty_t *tty, uint32_t width, 
                                               uint32_t height);
static void vga_set_attribs(struct tty_t *tty, unsigned long npar,
                                               unsigned long *par);

static inline void fb_update_resolved_colors(struct tty_t *tty);
static inline uint32_t ega_to_vga(struct tty_t *tty, uint8_t color);

static void vga_restore_screen(struct tty_t *tty);

static inline void __tputchar8(struct tty_t *tty, uint8_t *chr, 
                                                  uint32_t fg, uint32_t bg);
static inline void __tputchar16(struct tty_t *tty, uint8_t *chr, 
                                                   uint32_t fg, uint32_t bg);
static inline void __tputchar24(struct tty_t *tty, uint8_t *chr, 
                                                   uint32_t fg, uint32_t bg);
static inline void __tputchar32(struct tty_t *tty, uint8_t *chr, 
                                                   uint32_t fg, uint32_t bg);

void (*__tputchar)(struct tty_t *, uint8_t *, uint32_t, uint32_t) = NULL;


/*
 * Reset framebuffer palette.
 */
void fb_reset_palette(struct tty_t *tty)
{
    tty->fb_palette[0] = RGB_COLOR_BLACK;
    tty->fb_palette[1] = RGB_COLOR_BLUE;
    tty->fb_palette[2] = RGB_COLOR_GREEN;
    tty->fb_palette[3] = RGB_COLOR_CYAN;
    tty->fb_palette[4] = RGB_COLOR_RED;
    tty->fb_palette[5] = RGB_COLOR_MAGENTA;
    tty->fb_palette[6] = RGB_COLOR_BROWN;
    tty->fb_palette[7] = RGB_COLOR_LIGHT_GREY;
    tty->fb_palette[8] = RGB_COLOR_DARK_GREY;
    tty->fb_palette[9] = RGB_COLOR_LIGHT_BLUE;
    tty->fb_palette[10] = RGB_COLOR_LIGHT_GREEN;
    tty->fb_palette[11] = RGB_COLOR_LIGHT_CYAN;
    tty->fb_palette[12] = RGB_COLOR_LIGHT_RED;
    tty->fb_palette[13] = RGB_COLOR_LIGHT_MAGENTA;
    tty->fb_palette[14] = RGB_COLOR_LIGHT_BROWN;
    tty->fb_palette[15] = RGB_COLOR_WHITE;
}

/*
 * Reset framebuffer colors.
 */
void fb_reset_colors(struct tty_t *tty)
{
    tty->fb_fgcolor = fb_default_fgcolor;
    tty->fb_bgcolor = fb_default_bgcolor;
    tty->saved_state.fb_fgcolor = fb_default_fgcolor;
    tty->saved_state.fb_bgcolor = fb_default_bgcolor;
    fb_reset_palette(tty);
    fb_update_resolved_colors(tty);
}

/*
 * Reset framebuffer character sets.
 */
void fb_reset_charsets(struct tty_t *tty)
{
    tty->g[0] = ascii_font_array;
    tty->gbold[0] = ascii_font_array_bold;
    tty->g[1] = supplemental_font_array;
    tty->gbold[1] = supplemental_font_array_bold;

    tty->gl = ascii_font_array;
    tty->glbold = ascii_font_array_bold;
    tty->gr = supplemental_font_array;
    tty->grbold = supplemental_font_array_bold;
}

/*
 * Reset the framebuffer device.
 */
void fb_reset(struct tty_t *tty)
{
    tty->row = 0;
    tty->col = 0;

    tty->attribs = 0;
    tty->cursor_shown = 0;
    tty->cursor_enabled = 0;

    tty->state = 0;

    fb_reset_charsets(tty);
    fb_reset_colors(tty);
    save_tty_state(tty);

    erase_display(tty, tty->vga_width, tty->vga_height, 2);
    enable_cursor(tty, 0, tty->vga_height - 1);
    move_cur(tty);
}


static void get_framebuffer_wh(uint32_t *vgaw, uint32_t *vgah)
{
    if(vbe_framebuffer.type == 0 /* palette-indexed */ ||
       vbe_framebuffer.type == 1 /* RGB */)
    {
        *vgaw = vbe_framebuffer.width / char_width;
        *vgah = vbe_framebuffer.height / char_height;
        vbe_framebuffer.line_height = vbe_framebuffer.pitch * char_height;
    }
    else if(vbe_framebuffer.type == 2 /* EGA-standard text mode */)
    {
        *vgaw = vbe_framebuffer.width;
        *vgah = vbe_framebuffer.height;
        vbe_framebuffer.line_height = vbe_framebuffer.pitch;
    }
}


/*
 * Initialise the framebuffer device.
 */
void fb_init(void)
{
    uint32_t vgaw = 80, vgah = 25;
    int i;

    // set our functions
    erase_display = vga_erase_display;
    erase_line = vga_erase_line;
    delete_chars = vga_delete_chars;
    insert_chars = vga_insert_chars;
    tputchar = vga_tputchar;
    scroll_up = vga_scroll_up;
    scroll_down = vga_scroll_down;
    set_attribs = vga_set_attribs;
    //save_state = vga_save_state;
    //restore_state = vga_restore_state;
    
    //save_screen = vga_save_screen;
    restore_screen = vga_restore_screen;
    
    if(vbe_framebuffer.pixel_width == 1)        // 8 bits-per-pixel (indexed)
    {
        __tputchar = __tputchar8;
        move_cur = vga_move_cur_8;
        enable_cursor = vga_enable_cursor_8;
        hide_cur = vga_hide_cur_8;
    }
    else if(vbe_framebuffer.pixel_width == 2)   // 16 bits-per-pixel
    {
        __tputchar = __tputchar16;
        move_cur = vga_move_cur_16;
        enable_cursor = vga_enable_cursor_16;
        hide_cur = vga_hide_cur_16;
    }
    else if(vbe_framebuffer.pixel_width == 3)   // 24 bits-per-pixel
    {
        __tputchar = __tputchar24;
        move_cur = vga_move_cur_24;
        enable_cursor = vga_enable_cursor_24;
        hide_cur = vga_hide_cur_24;
    }
    else                                        // 32 bits-per-pixel
    {
        __tputchar = __tputchar32;
        move_cur = vga_move_cur_32;
        enable_cursor = vga_enable_cursor_32;
        hide_cur = vga_hide_cur_32;
    }
    
    get_framebuffer_wh(&vgaw, &vgah);

    line_words = vbe_framebuffer.pitch / vbe_framebuffer.pixel_width;

    // fix the console device to use our memory now
    ttytab[1].vga_width = vgaw;
    ttytab[1].vga_height = vgah;
    ttytab[1].window.ws_row = vgah;
    ttytab[1].window.ws_col = vgaw;
    ttytab[1].scroll_bottom = vgah;

    max_ttyw = (MAX_VGA_WIDTH / char_width);
    max_ttyh = (MAX_VGA_HEIGHT / char_height);

    // allocate the maximum supported size so we can handle display size
    // change without reallocating buffers
    if((ttytab[1].buf[0] = kmalloc(max_ttyw * max_ttyh * 2)))
    {
        A_memset(ttytab[1].buf[0], 0, max_ttyw * max_ttyh * 2);
    }

    if(!(ttytab[1].cellattribs[0] = kmalloc(max_ttyw * max_ttyh)))
    {
        kpanic("fb: failed to alloc internal buffer\n");
    }

    A_memset(ttytab[1].cellattribs[0], 0, max_ttyw * max_ttyh);

    for(i = 1; i < NTTYS; i++)
    {
        ttytab[i].flags |= TTY_FLAG_FRAMEBUFFER;
    }
    
    fb_reset(&ttytab[1]);
}


void screen_task_func(void *arg)
{
    UNUSED(arg);

    for(;;)
    {
        screen_refresh(NULL);
        //block_task2(&screen_task, PIT_FREQUENCY / 5);
        set_task_waking_signal(this_core->cur_task, 0);
        __sync_and_and_fetch(&this_core->cur_task->properties, ~PROPERTY_SELECT_EVENT);
        block_task_timeout(this_core->cur_task, PIT_FREQUENCY / 5);
    }
}


/*
 * Initialize the framebuffer screen.
 */
void fb_init_screen(void)
{
    if(fb_backbuf_text)
    {
        fb_cur_backbuf = fb_backbuf_text;

        A_memcpy(fb_cur_backbuf,
                    (void *)vbe_framebuffer.virt_addr,
                    vbe_framebuffer.memsize);

        (void)start_kernel_task("screen", screen_task_func, NULL,
                                &screen_task, KERNEL_TASK_ELEVATED_PRIORITY);
    }
}


#define line_height         vbe_framebuffer.line_height
#define total_char_width    (vbe_framebuffer.pixel_width * char_width)


/*
 * Helper function to insert a blank line of the given width.
 */
static inline void blank_line(uint8_t *dest, uint32_t width, uint32_t bgcolor)
{
    uint32_t i, j;

    width *= char_width;

    if(vbe_framebuffer.pixel_width == 1)
    {
        uint8_t bgcol = to_rgb8(bgcolor);
        uint8_t *buf;
        
        for(j = 0; j < char_height; j++)
        {
            buf = (uint8_t *)dest;

            for(i = 0; i < width; i++)
            {
                buf[i] = bgcol;
            }
            
            dest += vbe_framebuffer.pitch;
        }
    }
    else if(vbe_framebuffer.pixel_width == 2)
    {
        uint16_t bgcol = to_rgb16(bgcolor);
        uint16_t *buf;
        
        for(j = 0; j < char_height; j++)
        {
            buf = (uint16_t *)dest;

            for(i = 0; i < width; i++)
            {
                buf[i] = bgcol;
            }
            
            dest += vbe_framebuffer.pitch;
        }
    }
    else if(vbe_framebuffer.pixel_width == 3)
    {
        uint32_t bgcol = to_rgb24(bgcolor);
        uint8_t b1 = bgcol & 0xff;
        uint8_t b2 = (bgcol >> 8) & 0xff;
        uint8_t b3 = (bgcol >> 16) & 0xff;
        uint8_t *buf, *lbuf;
        
        for(j = 0; j < char_height; j++)
        {
            buf = (uint8_t *)dest;
            lbuf = (uint8_t *)(&buf[width * 3]);

            while(buf < lbuf)
            {
                // do it this stupid way because if we read 4-bytes at a
                // time, the last pixel at the bottom right of the screen
                // will probably cause a page fault when we read it
                buf[0] = b1;
                buf[1] = b2;
                buf[2] = b3;
                buf += 3;
            }
            
            dest += vbe_framebuffer.pitch;
        }
    }
    else
    {
        uint32_t bgcol = to_rgb32(bgcolor);
        //uint32_t *buf, *lbuf;
        
        for(j = 0; j < char_height; j++)
        {
            memset32(dest, bgcol, width);
            
            dest += vbe_framebuffer.pitch;
        }
    }
}


/*
 * Erase display, the start and end of erased area depends on cmd:
 *    0 - erase from cursor to end of display
 *    1 - erase from start to cursor
 *    2 - erase whole display
 *    3 - erase whole display, including scroll-back buffer (not implemented)
 */
void vga_erase_display(struct tty_t *tty,
                       uint32_t width, uint32_t height, unsigned long cmd)
{
    uint8_t *location;
    uint32_t i;

    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        ega_erase_display(tty, width, height, cmd);
        return;
    }
    
    switch(cmd)
    {
        case 0:
            // erase the rest of the current line
            location = (uint8_t *)(fb_cur_backbuf +
                                (tty->row * line_height) +
                                (tty->col * total_char_width));
            blank_line(location, width - tty->col, tty->fb_bgcolor);
            
            // erase the remaining lines
            if(tty->row >= height - 1)
            {
                break;
            }

            location = (uint8_t *)(fb_cur_backbuf +
                                   ((tty->row + 1) * line_height));
            
            for(i = tty->row; i < height - 1; i++)
            {
                blank_line(location, width, tty->fb_bgcolor);
                location += line_height;
            }
            break;
            
        case 1:
            // erase the beginning of the current line
            if(tty->col)
            {
                location = fb_cur_backbuf + (tty->row * line_height);
                blank_line(location, tty->col, tty->fb_bgcolor);
            }
#if 0
            if(tty->row && tty->col)
            {
                location = (uint8_t *)(fb_cur_backbuf +
                                    (tty->row * line_height) +
                                    (tty->col * total_char_width));
                blank_line(location, tty->col, tty->fb_bgcolor);
            }
#endif

            // erase the remaining lines
            if(tty->row == 0)
            {
                break;
            }

            location = (uint8_t *)(fb_cur_backbuf);
            
            for(i = 0; i < tty->row; i++)
            {
                blank_line(location, width, tty->fb_bgcolor);
                location += line_height;
            }
            break;
            
        case 2:
        case 3:         // NOTE: this case is not fully implemented!
            location = (uint8_t *)(fb_cur_backbuf);
            
            for(i = 0; i < height /* - 1 */; i++)
            {
                blank_line(location, width, tty->fb_bgcolor);
                location += line_height;
            }
            break;
        
        default:
            return;
    }

    ega_erase_display(tty, width, height, cmd);
}


/*
 * Erase line, the start and end of erased area depends on cmd:
 *    0 - erase from cursor to end of line
 *    1 - erase from start of line to cursor
 *    2 - erase whole line
 */
void vga_erase_line(struct tty_t *tty, unsigned long cmd)
{
    uint8_t *location;
    uint32_t width = tty->window.ws_col;

    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        ega_erase_line(tty, cmd);
        return;
    }
    
    switch(cmd)
    {
        case 0:
            location = (uint8_t *)(fb_cur_backbuf +
                                (tty->row * line_height) +
                                (tty->col * total_char_width));
            blank_line(location, width - tty->col, tty->fb_bgcolor);
            break;
            
        case 1:
            if(tty->row && tty->col)
            {
                location = (uint8_t *)(fb_cur_backbuf +
                                    (tty->row * line_height) +
                                    (tty->col * total_char_width));
                blank_line(location, tty->col, tty->fb_bgcolor);
            }
            break;
            
        case 2:
            location = (uint8_t *)(fb_cur_backbuf +
                                (tty->row * line_height));
            blank_line(location, width, tty->fb_bgcolor);
            break;
        
        default:
            return;
    }

    ega_erase_line(tty, cmd);
}


static inline void get_cell_colors(struct tty_t *tty,
                                   uint32_t *fg_out, uint32_t *bg_out)
{
    uint16_t *egabuf = ACTIVE_BUF(tty);

    if(egabuf && tty->vga_width > 0)
    {
        uint32_t idx = (tty->row * tty->vga_width) + tty->col;
        uint16_t entry = egabuf[idx];
        uint8_t color = (uint8_t)(entry >> 8);
        uint32_t fg = ega_to_vga(tty, color & 0x0f);
        uint32_t bg = ega_to_vga(tty, (color >> 4) & 0x0f);

        uint8_t *attribbuf = ACTIVE_CELLATTRIBS(tty);

        if(attribbuf)
        {
            uint8_t flags = attribbuf[idx];

            if(flags & CELL_FLAG_BRIGHT_FG)
            {
                fg = brighten(fg);
            }

            if(flags & (CELL_FLAG_UNDERLINE | CELL_FLAG_BRIGHT_BG))
            {
                bg = brighten(bg);
            }
        }

        *fg_out = fg;
        *bg_out = bg;
        return;
    }

    *fg_out = tty->fb_fgcolor;
    *bg_out = tty->fb_bgcolor;
}


void invert_8(struct tty_t *tty)
{
    uint32_t fg_raw, bg_raw;

    get_cell_colors(tty, &fg_raw, &bg_raw);

    uint8_t xor_mask = to_rgb8(fg_raw) ^ to_rgb8(bg_raw);
    uint32_t pitch = vbe_framebuffer.pitch;
    uint8_t ch = char_height;
    uint8_t cw = char_width;
    uint8_t *buf = fb_cur_backbuf +
                   (tty->col * total_char_width) +
                   (tty->row * line_height);

    for(uint8_t l = 0; l < ch; l++, buf += pitch)
    {
        for(uint8_t x = 0; x < cw; x++)
        {
            buf[x] ^= xor_mask;
        }
    }
}


void invert_16(struct tty_t *tty)
{
    uint32_t fg_raw, bg_raw;

    get_cell_colors(tty, &fg_raw, &bg_raw);

    uint16_t xor_mask = to_rgb16(fg_raw) ^ to_rgb16(bg_raw);
    uint32_t stride = line_words;
    uint8_t ch = char_height;
    uint8_t cw = char_width;
    uint16_t *buf = (uint16_t *)(fb_cur_backbuf +
                                 (tty->col * total_char_width) +
                                 (tty->row * line_height));

    for(uint8_t l = 0; l < ch; l++, buf += stride)
    {
        for(uint8_t x = 0; x < cw; x++)
        {
            buf[x] ^= xor_mask;
        }
    }
}


void invert_24(struct tty_t *tty)
{
    uint32_t fg_raw, bg_raw;

    get_cell_colors(tty, &fg_raw, &bg_raw);

    uint32_t xor_mask = to_rgb24(fg_raw) ^ to_rgb24(bg_raw);
    uint8_t x0 = xor_mask & 0xff;
    uint8_t x1 = (xor_mask >> 8) & 0xff;
    uint8_t x2 = (xor_mask >> 16) & 0xff;

    uint32_t pitch = vbe_framebuffer.pitch;
    uint8_t ch = char_height;
    uint8_t cw = char_width;
    uint8_t *buf = fb_cur_backbuf +
                   (tty->col * total_char_width) +
                   (tty->row * line_height);

    for(uint8_t l = 0; l < ch; l++, buf += pitch)
    {
        uint8_t *p = buf;

        for(uint8_t x = 0; x < cw; x++, p += 3)
        {
            p[0] ^= x0;
            p[1] ^= x1;
            p[2] ^= x2;
        }
    }
}


void invert_32(struct tty_t *tty)
{
    uint32_t fg_raw, bg_raw;

    get_cell_colors(tty, &fg_raw, &bg_raw);

    uint32_t xor_mask = to_rgb32(fg_raw) ^ to_rgb32(bg_raw);
    uint32_t stride = line_words;
    uint8_t ch = char_height;
    uint8_t cw = char_width;
    uint32_t *buf = (uint32_t *)(fb_cur_backbuf +
                                 (tty->col * total_char_width) +
                                 (tty->row * line_height));

    for(uint8_t l = 0; l < ch; l++, buf += stride)
    {
        for(uint8_t x = 0; x < cw; x++)
        {
            buf[x] ^= xor_mask;
        }
    }
}

#if 0

void invert_8(struct tty_t *tty)
{
    /*
     * Assume every cell on the screen can have only 2 colors: fg & bg.
     * Assume the pixel at the top-left corner is always bg.
     * Then, the first pixel that doesn't match this color must be fg.
     */
    uint8_t fgcol;
    uint8_t bgcol;
    int l, i, found;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint8_t *buf = (uint8_t *)(fb_cur_backbuf + where);
    uint8_t *buf2;
    
    bgcol = *buf;
    fgcol = to_rgb8(tty->cursor_shown ? tty->fb_bgcolor : tty->fb_fgcolor);

    for(found = 0, l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            if(*buf2 != bgcol)
            {
                fgcol = *buf2;
                found = 1;
                break;
            }

            buf2++;
        }
        
        if(found)
        {
            break;
        }

        buf += vbe_framebuffer.pitch;
    }

    buf = (uint8_t *)(fb_cur_backbuf + where);

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            *buf2 = (*buf2 == bgcol) ? fgcol : bgcol;
            buf2++;
        }

        buf += vbe_framebuffer.pitch;
    }
}


void invert_16(struct tty_t *tty)
{
    /*
     * Assume every cell on the screen can have only 2 colors: fg & bg.
     * Assume the pixel at the top-left corner is always bg.
     * Then, the first pixel that doesn't match this color must be fg.
     */
    uint16_t fgcol;
    uint16_t bgcol;
    int l, i, found;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint16_t *buf = (uint16_t *)(fb_cur_backbuf + where);
    uint16_t *buf2;
    
    bgcol = *buf;
    fgcol = to_rgb16(tty->cursor_shown ? tty->fb_bgcolor : tty->fb_fgcolor);

    for(found = 0, l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            if(*buf2 != bgcol)
            {
                fgcol = *buf2;
                found = 1;
                break;
            }

            buf2++;
        }
        
        if(found)
        {
            break;
        }

        buf += line_words;
    }

    buf = (uint16_t *)(fb_cur_backbuf + where);

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            *buf2 = (*buf2 == bgcol) ? fgcol : bgcol;
            buf2++;
        }

        buf += line_words;
    }
}


void invert_24(struct tty_t *tty)
{
    /*
     * Assume every cell on the screen can have only 2 colors: fg & bg.
     * Assume the pixel at the top-left corner is always bg.
     * Then, the first pixel that doesn't match this color must be fg.
     */
    uint32_t fgcol;
    uint32_t bgcol;
    int l, i, found;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint8_t *buf = (uint8_t *)(fb_cur_backbuf + where), *buf2;
    uint32_t c;
    
    bgcol = (uint32_t)buf[0] |
            ((uint32_t)buf[1]) << 8 |
            ((uint32_t)buf[2]) << 16;
    fgcol = to_rgb24(tty->cursor_shown ? tty->fb_bgcolor : tty->fb_fgcolor);
    
    for(found = 0, l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            c = (uint32_t)buf2[0] |
                ((uint32_t)buf2[1]) << 8 |
                ((uint32_t)buf2[2]) << 16;

            if(c != bgcol)
            {
                fgcol = c;
                found = 1;
                break;
            }

            buf2 += 3;
        }
        
        if(found)
        {
            break;
        }

        buf += vbe_framebuffer.pitch;
    }
    
    buf = (uint8_t *)(fb_cur_backbuf + where);

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            c = (uint32_t)buf2[0] |
                ((uint32_t)buf2[1]) << 8 |
                ((uint32_t)buf2[2]) << 16;

            if(c == bgcol)
            {
                buf2[0] = fgcol & 0xff;
                buf2[1] = (fgcol >> 8) & 0xff;
                buf2[2] = (fgcol >> 16) & 0xff;
            }
            else
            {
                buf2[0] = bgcol & 0xff;
                buf2[1] = (bgcol >> 8) & 0xff;
                buf2[2] = (bgcol >> 16) & 0xff;
            }

            buf2 += 3;
        }

        buf += vbe_framebuffer.pitch;
    }
}


void invert_32(struct tty_t *tty)
{
    /*
     * Assume every cell on the screen can have only 2 colors: fg & bg.
     * Assume the pixel at the top-left corner is always bg.
     * Then, the first pixel that doesn't match this color must be fg.
     */
    uint32_t fgcol;
    uint32_t bgcol;
    int l, i, found;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint32_t *buf = (uint32_t *)(fb_cur_backbuf + where);
    uint32_t *buf2;
    
    bgcol = *buf;
    fgcol = to_rgb32(tty->cursor_shown ? tty->fb_bgcolor : tty->fb_fgcolor);
    
    for(found = 0, l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            if(*buf2 != bgcol)
            {
                fgcol = *buf2;
                found = 1;
                break;
            }

            buf2++;
        }
        
        if(found)
        {
            break;
        }

        buf += line_words;
    }
    
    buf = (uint32_t *)(fb_cur_backbuf + where);

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            *buf2 = (*buf2 == bgcol) ? fgcol : bgcol;
            buf2++;
        }

        buf += line_words;
    }
}

#endif


static inline void do_hide_cur(struct tty_t *tty,
                               void (*func)(struct tty_t *))
{
    if(tty->cursor_enabled && tty->cursor_shown)
    {
        if(tty->flags & TTY_FLAG_ACTIVE)
        {
            func(tty);
        }

        tty->cursor_shown = 0;
    }
}

void vga_hide_cur_8(struct tty_t *tty)
{
    do_hide_cur(tty, invert_8);
}

void vga_hide_cur_16(struct tty_t *tty)
{
    do_hide_cur(tty, invert_16);
}

void vga_hide_cur_24(struct tty_t *tty)
{
    do_hide_cur(tty, invert_24);
}

void vga_hide_cur_32(struct tty_t *tty)
{
    do_hide_cur(tty, invert_32);
}

static inline void do_move_cur(struct tty_t *tty,
                               void (*func)(struct tty_t *))
{
    if(tty->cursor_enabled && !tty->cursor_shown)
    {
        if(tty->flags & TTY_FLAG_ACTIVE)
        {
            func(tty);
        }

        tty->cursor_shown = 1;
        //screen_refresh();
    }
}

void vga_move_cur_8(struct tty_t *tty)
{
    do_move_cur(tty, invert_8);
}

void vga_move_cur_16(struct tty_t *tty)
{
    do_move_cur(tty, invert_16);
}

void vga_move_cur_24(struct tty_t *tty)
{
    do_move_cur(tty, invert_24);
}

void vga_move_cur_32(struct tty_t *tty)
{
    do_move_cur(tty, invert_32);
}

static inline void do_enable_cur(struct tty_t *tty,
                                 void (*func)(struct tty_t *))
{
	tty->cursor_enabled = 1;
    
    if(!tty->cursor_shown)
    {
        if(tty->flags & TTY_FLAG_ACTIVE)
        {
            func(tty);
        }

        tty->cursor_shown = 1;
        //screen_refresh();
    }
}

void vga_enable_cursor_8(struct tty_t *tty, uint8_t cursor_start, 
                                            uint8_t cursor_end)
{
    UNUSED(cursor_start);
    UNUSED(cursor_end);
    do_enable_cur(tty, invert_8);
}

void vga_enable_cursor_16(struct tty_t *tty, uint8_t cursor_start, 
                                             uint8_t cursor_end)
{
    UNUSED(cursor_start);
    UNUSED(cursor_end);
    do_enable_cur(tty, invert_16);
}

void vga_enable_cursor_24(struct tty_t *tty, uint8_t cursor_start, 
                                             uint8_t cursor_end)
{
    UNUSED(cursor_start);
    UNUSED(cursor_end);
    do_enable_cur(tty, invert_24);
}

void vga_enable_cursor_32(struct tty_t *tty, uint8_t cursor_start, 
                                             uint8_t cursor_end)
{
    UNUSED(cursor_start);
    UNUSED(cursor_end);
    do_enable_cur(tty, invert_32);
}


/*
 * Scroll the screen up by copying each line to the line before it, starting at
 * the given row (if row == 0, the whole screen is scrolled up).
 */
void vga_scroll_up(struct tty_t *tty, uint32_t width,
                                      uint32_t height, uint32_t row)
{
    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        ega_scroll_up(tty, width, height, row);
        return;
    }

    uint8_t *dest = (uint8_t *)(fb_cur_backbuf +
                                (row * line_height));
    uint8_t *src = (uint8_t *)(dest + line_height);
    uint8_t *end = (uint8_t *)(fb_cur_backbuf +
                                ((height - 1) * line_height));

    uintptr_t i = int_off();
    
    A_memcpy(dest, src, end - src + line_height);
    dest = end;
    blank_line(dest, width, tty->fb_bgcolor);
    
    int_on(i);

    ega_scroll_up(tty, width, height, row);
}


/*
 * Scroll the screen down by copying each line to the line below it, ending at
 * the the current row (if row == 0, the whole screen is scrolled down).
 */
void vga_scroll_down(struct tty_t *tty, uint32_t width, uint32_t height)
{
    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        ega_scroll_down(tty, width, height);
        return;
    }

    if(height > tty->row + 1)
    {
        uint32_t lh = line_height;
        uint8_t *src = fb_cur_backbuf + (tty->row * lh);
        uint8_t *dest = src + lh;
        size_t bytes = (height - 1 - tty->row) * lh;

        A_memmove(dest, src, bytes);
    }
    
    // reset last line to spaces
    blank_line(fb_cur_backbuf + (tty->row * line_height), width, tty->fb_bgcolor);

    ega_scroll_down(tty, width, height);
}

#if 0
void vga_scroll_down(struct tty_t *tty, uint32_t width, uint32_t height)
{
    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        ega_scroll_down(tty, width, height);
        return;
    }

    uint8_t *dest = (uint8_t *)(fb_cur_backbuf +
                                ((height - 1) * line_height));
    uint8_t *src = (uint8_t *)(dest - line_height);
    uint8_t *end = (uint8_t *)(fb_cur_backbuf +
                                (tty->row * line_height));
    uint32_t count = line_height;
    
    for( ; dest > end; src -= line_height, dest -= line_height)
    {
        A_memcpy(dest, src, count);
    }
    
    // reset last line to spaces
    blank_line(dest, width, tty->fb_bgcolor);

    ega_scroll_down(tty, width, height);
}
#endif


static inline void vga_copy_char(struct tty_t *tty, unsigned dest_col, 
                                                    unsigned src_col)
{
    unsigned swhere = (src_col * total_char_width) +
                      (tty->row * line_height);
    unsigned dwhere = (dest_col * total_char_width) +
                      (tty->row * line_height);
    uint8_t *sbuf = (uint8_t *)(fb_cur_backbuf + swhere);
    uint8_t *dbuf = (uint8_t *)(fb_cur_backbuf + dwhere);
    uint32_t j;

    for(j = 0; j < char_height; j++)
    {
        A_memcpy(dbuf, sbuf, total_char_width);
        sbuf += vbe_framebuffer.pitch;
        dbuf += vbe_framebuffer.pitch;
    }
}


/*
 * Delete count chars from the cursor's position.
 */
void vga_delete_chars(struct tty_t *tty, unsigned long count)
{
    uint32_t width = tty->window.ws_col;

    if(tty->col + count >= width)
    {
        count = width - tty->col - 1;
    }

    if(count == 0 || tty->col >= width - 1)
    {
        return;
    }
    
    ega_delete_chars(tty, count);

    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        return;
    }

    uint32_t char_w_bytes = total_char_width;
    uint32_t pitch = vbe_framebuffer.pitch;
    uint8_t ch = char_height;
    uint32_t cols_to_move = width - (tty->col + count);
    size_t span_bytes = cols_to_move * char_w_bytes;

    uint8_t *row_base = fb_cur_backbuf + (tty->row * line_height);
    uint8_t *dbuf = row_base + (tty->col * char_w_bytes);
    uint8_t *sbuf = row_base + ((tty->col + count) * char_w_bytes);

    for(uint8_t j = 0; j < ch; j++)
    {
        A_memcpy(dbuf, sbuf, span_bytes);
        dbuf += pitch;
        sbuf += pitch;
    }

    // erase the vacated characters at the end of the current line
    uint8_t *location = row_base + ((width - count) * char_w_bytes);
    blank_line(location, count, tty->fb_bgcolor);
}

#if 0
void vga_delete_chars(struct tty_t *tty, unsigned long count)
{
    uint32_t width = tty->window.ws_col;

    if(tty->col + count >= width)
    {
        count = width - tty->col - 1;
    }

    if(count == 0)
    {
        return;
    }
    
    if(tty->col >= width - 1)
    {
        return;
    }
    
    ega_delete_chars(tty, count);

    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        return;
    }

    uint32_t dest_col = tty->col;
    uint32_t src_col = tty->col + count;

    while(src_col < width)
    {
        vga_copy_char(tty, dest_col, src_col);
        dest_col++;
        src_col++;
    }

    // erase the rest of the current line
    uint8_t *location = (uint8_t *)(fb_cur_backbuf +
                                    (tty->row * line_height) +
                                    (dest_col * total_char_width));
    blank_line(location, width - dest_col, tty->fb_bgcolor);
}
#endif


/*
 * Insert count blank chars at the cursor's position.
 */
void vga_insert_chars(struct tty_t *tty, unsigned long count)
{
    uint32_t width = tty->window.ws_col;

    if(tty->col + count >= width)
    {
        count = width - tty->col - 1;
    }

    if(count == 0 || tty->col >= width - 1)
    {
        return;
    }
    
    ega_insert_chars(tty, count);

    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        return;
    }

    uint32_t char_w_bytes = total_char_width;
    uint32_t pitch = vbe_framebuffer.pitch;
    uint8_t ch = char_height;
    uint32_t cols_to_move = width - tty->col - count;
    size_t span_bytes = cols_to_move * char_w_bytes;

    uint8_t *row_base = fb_cur_backbuf + (tty->row * line_height);
    uint8_t *sbuf = row_base + (tty->col * char_w_bytes);
    uint8_t *dbuf = row_base + ((tty->col + count) * char_w_bytes);

    for(uint8_t j = 0; j < ch; j++)
    {
        A_memmove(dbuf, sbuf, span_bytes);
        dbuf += pitch;
        sbuf += pitch;
    }

    // erase the newly opened gap at the cursor
    blank_line(sbuf - (ch * pitch), count, tty->fb_bgcolor);
}

#if 0
void vga_insert_chars(struct tty_t *tty, unsigned long count)
{
    uint32_t width = tty->window.ws_col;

    if(tty->col + count >= width)
    {
        count = width - tty->col - 1;
    }

    if(count == 0)
    {
        return;
    }
    
    if(tty->col >= width - 1)
    {
        return;
    }
    
    ega_insert_chars(tty, count);

    // don't update the backbuffer if this is not the foreground tty
    if(!(tty->flags & TTY_FLAG_ACTIVE))
    {
        return;
    }

    uint32_t dest_col = width - 1;
    uint32_t src_col = dest_col - count;

    while(src_col >= tty->col)
    {
        vga_copy_char(tty, dest_col, src_col);
        dest_col--;
        src_col--;
    }

    // erase the rest of the current line
    uint8_t *location = (uint8_t *)(fb_cur_backbuf +
                                    (tty->row * line_height) +
                                    (tty->col * total_char_width));
    blank_line(location, count, tty->fb_bgcolor);
}
#endif


static inline uint32_t fb_to_vbe_color(uint32_t c)
{
    switch(vbe_framebuffer.pixel_width)
    {
        case 1:
            return to_rgb8(c);
            break;

        case 2:
            return to_rgb16(c);
            break;

        case 3:
            return to_rgb24(c);
            break;

        default:
            return to_rgb32(c);
            break;
    }
}


static inline void fb_update_resolved_colors(struct tty_t *tty)
{
    uint32_t fg, bg;

    if(tty->flags & TTY_FLAG_REVERSE_VIDEO)
    {
        fg = tty->fb_bgcolor;
        bg = tty->fb_fgcolor;
    }
    else
    {
        fg = tty->fb_fgcolor;
        bg = tty->fb_bgcolor;
    }

    if(tty->attribs & ATTRIB_BRIGHT_FG)
    {
        fg = brighten(fg);
    }

    if((tty->attribs & ATTRIB_UNDERLINE) ||
       (tty->attribs & ATTRIB_BRIGHT_BG))
    {
        bg = brighten(bg);
    }

    tty->fb_resolved_fg = fb_to_vbe_color(fg);
    tty->fb_resolved_bg = fb_to_vbe_color(bg);
}


/*
 * Set the terminal's graphics attributes.
 *
 * For more info, see:
 *     https://man7.org/linux/man-pages/man4/console_codes.4.html
 */
void vga_set_attribs(struct tty_t *tty, unsigned long npar,
                                        unsigned long *par)
{
    unsigned long i;
    
    // Here we only set/unset the attribs and flags specific to the 
    // framebuffer. Most of the tty flags are set/unset in the
    // ega_set_attribs() call after the loop.

    for(i = 0; i < npar; i++)
    {
        switch(par[i])
        {
            case 0:         // reset to default
                tty->fb_fgcolor = fb_default_fgcolor;
                tty->fb_bgcolor = fb_default_bgcolor;
                tty->attribs &= ~ATTRIB_BOLD;
                tty->attribs &= ~ATTRIB_BRIGHT_FG;
                tty->attribs &= ~ATTRIB_BRIGHT_BG;
                tty->attribs &= ~ATTRIB_UNDERLINE;
                break;

            case 30:        // set black foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_BLACK];
                break;

            case 31:        // set red foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_RED];
                break;

            case 32:        // set green foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_GREEN];
                break;

            case 33:        // set brown foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_BROWN];
                break;

            case 34:        // set blue foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_BLUE];
                break;

            case 35:        // set magenta foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_MAGENTA];
                break;

            case 36:        // set cyan foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_CYAN];
                break;

            case 37:        // set white foreground
                tty->fb_fgcolor = tty->fb_palette[COLOR_WHITE];
                break;

            case 38:
            case 39:        // set default foreground color
                tty->fb_fgcolor = fb_default_fgcolor;
                break;

            case 40:        // set black background
            case 100:
                tty->fb_bgcolor = tty->fb_palette[COLOR_BLACK];
                break;

            case 41:        // set red background
            case 101:
                tty->fb_bgcolor = tty->fb_palette[COLOR_RED];
                break;

            case 42:        // set green background
            case 102:
                tty->fb_bgcolor = tty->fb_palette[COLOR_GREEN];
                break;

            case 43:        // set brown background
            case 103:
                tty->fb_bgcolor = tty->fb_palette[COLOR_BROWN];
                break;

            case 44:        // set blue background
            case 104:
                tty->fb_bgcolor = tty->fb_palette[COLOR_BLUE];
                break;

            case 45:        // set magenta background
            case 105:
                tty->fb_bgcolor = tty->fb_palette[COLOR_MAGENTA];
                break;

            case 46:        // set cyan background
            case 106:
                tty->fb_bgcolor = tty->fb_palette[COLOR_CYAN];
                break;

            case 47:        // set white background
            case 107:
                tty->fb_bgcolor = tty->fb_palette[COLOR_WHITE];
                break;

            case 48:
            case 49:        // set default background color
                tty->fb_bgcolor = fb_default_bgcolor;
                break;
        }
    }
    
    ega_set_attribs(tty, npar, par);
    fb_update_resolved_colors(tty);
}


static inline void __tputchar8(struct tty_t *tty, uint8_t *chr, 
                               uint32_t fg, uint32_t bg)
{
    uint8_t fgcol = (uint8_t)fg;
    uint8_t bgcol = (uint8_t)bg;
    uint32_t pitch = vbe_framebuffer.pitch;
    uint8_t ch = char_height;
    uint8_t cw = char_width;
    uint8_t *buf = fb_cur_backbuf +
                   (tty->col * total_char_width) +
                   (tty->row * line_height);

    for(uint8_t l = 0; l < ch; l++, buf += pitch)
    {
        uint8_t mask = chr[l];

        for(uint8_t x = 0; x < cw; x++)
        {
            buf[x] = (mask & (0x80 >> x)) ? fgcol : bgcol;
        }
    }

#if 0
    uint8_t fgcol = to_rgb8(fg);
    uint8_t bgcol = to_rgb8(bg);
    int l, i;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint8_t *buf = (uint8_t *)(fb_cur_backbuf + where);
    uint8_t *buf2;

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            *buf2++ = (chr[l] & i) ? fgcol : bgcol;
        }

        buf += vbe_framebuffer.pitch;
    }
#endif
}


static inline void __tputchar16(struct tty_t *tty, uint8_t *chr, 
                                uint32_t fg, uint32_t bg)
{
    uint16_t fgcol = (uint16_t)fg;
    uint16_t bgcol = (uint16_t)bg;
    uint32_t stride = line_words;
    uint8_t ch = char_height;
    uint8_t cw = char_width;
    uint16_t *buf = (uint16_t *)(fb_cur_backbuf +
                                 (tty->col * total_char_width) +
                                 (tty->row * line_height));

    if(cw == 8)
    {
        uint64_t fg64 = ((uint64_t)fgcol << 48) | ((uint64_t)fgcol << 32) |
                        ((uint64_t)fgcol << 16) | fgcol;
        uint64_t bg64 = ((uint64_t)bgcol << 48) | ((uint64_t)bgcol << 32) |
                        ((uint64_t)bgcol << 16) | bgcol;

        for(uint8_t l = 0; l < ch; l++, buf += stride)
        {
            uint8_t mask = chr[l];
            uint64_t *p64 = (uint64_t *)buf;

            if(mask == 0x00)
            {
                p64[0] = bg64;
                p64[1] = bg64;
            }
            else if(mask == 0xFF)
            {
                p64[0] = fg64;
                p64[1] = fg64;
            }
            else
            {
                buf[0] = (mask & 0x80) ? fgcol : bgcol;
                buf[1] = (mask & 0x40) ? fgcol : bgcol;
                buf[2] = (mask & 0x20) ? fgcol : bgcol;
                buf[3] = (mask & 0x10) ? fgcol : bgcol;
                buf[4] = (mask & 0x08) ? fgcol : bgcol;
                buf[5] = (mask & 0x04) ? fgcol : bgcol;
                buf[6] = (mask & 0x02) ? fgcol : bgcol;
                buf[7] = (mask & 0x01) ? fgcol : bgcol;
            }
        }

        return;
    }

    for(uint8_t l = 0; l < ch; l++, buf += stride)
    {
        uint8_t mask = chr[l];

        for(uint8_t x = 0; x < cw; x++)
        {
            buf[x] = (mask & (0x80 >> x)) ? fgcol : bgcol;
        }
    }

#if 0
    uint16_t fgcol = to_rgb16(fg);
    uint16_t bgcol = to_rgb16(bg);
    int l, i;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint16_t *buf = (uint16_t *)(fb_cur_backbuf + where);
    uint16_t *buf2;

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            *buf2++ = (chr[l] & i) ? fgcol : bgcol;
        }

        buf += line_words;
    }
#endif
}


static inline void __tputchar24(struct tty_t *tty, uint8_t *chr, 
                                uint32_t fg, uint32_t bg)
{
    int l, i;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint8_t *buf = (uint8_t *)(fb_cur_backbuf + where);
    uint8_t *buf2;

#if 0
    fg = to_rgb24(fg);
    bg = to_rgb24(bg);
#endif

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            if(chr[l] & i)
            {
                buf2[0] = fg & 0xff;
                buf2[1] = (fg >> 8) & 0xff;
                buf2[2] = (fg >> 16) & 0xff;
            }
            else
            {
                buf2[0] = bg & 0xff;
                buf2[1] = (bg >> 8) & 0xff;
                buf2[2] = (bg >> 16) & 0xff;
            }
            
            buf2 += 3;
        }

        buf += vbe_framebuffer.pitch;
    }
}


static inline void __tputchar32(struct tty_t *tty, uint8_t *chr, 
                                uint32_t fg, uint32_t bg)
{
    uint32_t stride = line_words;
    uint8_t ch = char_height;
    uint8_t cw = char_width;
    uint32_t *buf = (uint32_t *)(fb_cur_backbuf +
                                 (tty->col * total_char_width) +
                                 (tty->row * line_height));

    if(cw == 8)
    {
        uint64_t fg64 = ((uint64_t)fg << 32) | fg;
        uint64_t bg64 = ((uint64_t)bg << 32) | bg;

        for(uint8_t l = 0; l < ch; l++, buf += stride)
        {
            uint8_t mask = chr[l];
            uint64_t *p64 = (uint64_t *)buf;

            if(mask == 0x00)
            {
                p64[0] = bg64;
                p64[1] = bg64;
                p64[2] = bg64;
                p64[3] = bg64;
            }
            else if(mask == 0xFF)
            {
                p64[0] = fg64;
                p64[1] = fg64;
                p64[2] = fg64;
                p64[3] = fg64;
            }
            else
            {
                buf[0] = (mask & 0x80) ? fg : bg;
                buf[1] = (mask & 0x40) ? fg : bg;
                buf[2] = (mask & 0x20) ? fg : bg;
                buf[3] = (mask & 0x10) ? fg : bg;
                buf[4] = (mask & 0x08) ? fg : bg;
                buf[5] = (mask & 0x04) ? fg : bg;
                buf[6] = (mask & 0x02) ? fg : bg;
                buf[7] = (mask & 0x01) ? fg : bg;
            }
        }

        return;
    }

    for(uint8_t l = 0; l < ch; l++, buf += stride)
    {
        uint8_t mask = chr[l];

        for(uint8_t x = 0; x < cw; x++)
        {
            buf[x] = (mask & (0x80 >> x)) ? fg : bg;
        }
    }

#if 0
    int l, i;
    unsigned where = (tty->col * total_char_width) +
                     (tty->row * line_height);
    uint32_t *buf = (uint32_t *)(fb_cur_backbuf + where);
    uint32_t *buf2;
    
    fg = to_rgb32(fg);
    bg = to_rgb32(bg);

    for(l = 0; l < char_height; l++)
    {
        buf2 = buf;
        
        for(i = (1 << (char_width - 1)); i >= 1; i >>= 1)
        {
            *buf2++ = (chr[l] & i) ? fg : bg;
        }

        buf += line_words;
    }
#endif
}


static inline void __ega_tputchar(struct tty_t *tty, char c,
                                  uint8_t flags, uint8_t color)
{
    int i = tty->row * tty->vga_width + tty->col;

    ACTIVE_BUF(tty)[i] = vga_entry(c, color);
    ACTIVE_CELLATTRIBS(tty)[i] = flags;
}


static inline uint8_t charset_to_flag(struct tty_t *tty, char c)
{
    // We have GR fixed at the supplemental charset
    if(c & 0x80)
    {
        return CELL_FLAG_CHARSET_SUPPL;
    }

    // Check which GL is in use
    return (tty->gl == ascii_font_array) ? CELL_FLAG_CHARSET_LATIN :
                                           CELL_FLAG_CHARSET_VT100;
}


static void vga_tputchar(struct tty_t *tty, char c)
{
    uint32_t fg, bg;

    uint8_t color = (tty->flags & TTY_FLAG_REVERSE_VIDEO) ?
                        INVERT_COLOR(tty->color) : tty->color;

    // See the long comment at the beginning of ega_tputchar() in the 
    // kernel/console.c source file for details.
    uint8_t flags = (tty->attribs & 0xf) | charset_to_flag(tty, c);
    //uint8_t flags = ((tty->attribs & ATTRIB_BOLD) ? CELL_FLAG_BOLD : 0) |
    //                 charset_to_flag(tty, c);

    uint8_t *font_data;

    if(c & 0x80)
    {
        font_data = (tty->attribs & ATTRIB_BOLD) ? tty->grbold : tty->gr;
    }
    else
    {
        font_data = (tty->attribs & ATTRIB_BOLD) ? tty->glbold : tty->gl;
    }

    fg = tty->fb_resolved_fg;
    bg = tty->fb_resolved_bg;
#if 0
    if(tty->flags & TTY_FLAG_REVERSE_VIDEO)
    {
        fg = tty->fb_bgcolor;
        bg = tty->fb_fgcolor;
    }
    else
    {
        fg = tty->fb_fgcolor;
        bg = tty->fb_bgcolor;
    }

    if(/* (tty->attribs & ATTRIB_BOLD) || */
       (tty->attribs & ATTRIB_BRIGHT_FG))
    {
        fg = brighten(fg);
    }

    if((tty->attribs & ATTRIB_UNDERLINE) ||
       (tty->attribs & ATTRIB_BRIGHT_BG))
    {
        bg = brighten(bg);
    }
#endif

    // line feed, vertical tab, and form feed
    if(c == LF || c == VT || c == FF)
    {
        tty->col = 0;
        tty->row++;
    }
    else if(c == '\a')
    {
        ;
    }
    else if(c == '\b')
    {
        tremove_last_char(tty);
    }
    else if(c == CR)
    {
        tty->col = 0;
    }
    else if(c == '\t')
    {
        size_t new_col = (tty->col + 8) & ~(8 - 1);
        
        for( ; tty->col < new_col; tty->col++)
        {
            // don't update the backbuffer if this is not the foreground tty
            if(tty->flags & TTY_FLAG_ACTIVE)
            {
        	    __tputchar(tty, &font_data[' ' * char_height], fg, bg);
            }

    	    __ega_tputchar(tty, ' ', flags, color);
    	}
    }
    else if(c == '\033' /* '\e' */)
    {
        // print ESC as ^[

        // don't update the backbuffer if this is not the foreground tty
        if(tty->flags & TTY_FLAG_ACTIVE)
        {
            __tputchar(tty, &font_data['^' * char_height], fg, bg);
        }

        __ega_tputchar(tty, '^', flags, color);
        tty->col++;
        tty_adjust_indices(tty);

        if(tty->flags & TTY_FLAG_ACTIVE)
        {
            __tputchar(tty, &font_data['[' * char_height], fg, bg);
        }

        __ega_tputchar(tty, '[', flags, color);
        tty->col++;
    }
    else
    {
        if(tty->flags & TTY_FLAG_ACTIVE)
        {
            __tputchar(tty, &font_data[c * char_height], fg, bg);
        }

        __ega_tputchar(tty, c, flags, color);
        tty->col++;
    }
    
    tty_adjust_indices(tty);
}


static inline uint32_t ega_to_vga(struct tty_t *tty, uint8_t color)
{
    switch(color)
    {
        case COLOR_BLACK         : return tty->fb_palette[COLOR_BLACK];
        case COLOR_BLUE          : return tty->fb_palette[COLOR_BLUE];
        case COLOR_GREEN         : return tty->fb_palette[COLOR_GREEN];
        case COLOR_CYAN          : return tty->fb_palette[COLOR_CYAN];
        case COLOR_RED           : return tty->fb_palette[COLOR_RED];
        case COLOR_MAGENTA       : return tty->fb_palette[COLOR_MAGENTA];
        case COLOR_BROWN         : return tty->fb_palette[COLOR_BROWN];
        case COLOR_WHITE         : return tty->fb_palette[COLOR_WHITE];
        case COLOR_LIGHT_GREY    : return tty->fb_palette[COLOR_LIGHT_GREY];
        case COLOR_DARK_GREY     : return tty->fb_palette[COLOR_DARK_GREY];
        case COLOR_LIGHT_BLUE    : return tty->fb_palette[COLOR_LIGHT_BLUE];
        case COLOR_LIGHT_GREEN   : return tty->fb_palette[COLOR_LIGHT_GREEN];
        case COLOR_LIGHT_CYAN    : return tty->fb_palette[COLOR_LIGHT_CYAN];
        case COLOR_LIGHT_RED     : return tty->fb_palette[COLOR_LIGHT_RED];
        case COLOR_LIGHT_MAGENTA : return tty->fb_palette[COLOR_LIGHT_MAGENTA];
        case COLOR_LIGHT_BROWN   : return tty->fb_palette[COLOR_LIGHT_BROWN];
        default                  : return tty->fb_palette[COLOR_WHITE];
    }
}


static void force_screen_refresh(void)
{
    volatile int save_repaint_screen = repaint_screen;

    // force screen update
    repaint_screen = 1;
    screen_refresh(NULL);
    repaint_screen = save_repaint_screen;
}


void vga_restore_screen(struct tty_t *tty)
{
    fb_update_resolved_colors(tty);

    if(!(tty->flags & TTY_FLAG_NO_TEXT))
    {
        fb_cur_backbuf = fb_backbuf_text;

        if(!ACTIVE_BUF(tty))
        {
            return;
        }

        uint16_t *egabuf = ACTIVE_BUF(tty);
        uint8_t *attribbuf = ACTIVE_CELLATTRIBS(tty);
        uint32_t save_row = tty->row, save_col = tty->col;
        int was_stopped = (tty->flags & TTY_FLAG_STOPPED);

        // stop the tty so no one can write to it and mess with us while we
        // restore the screen
        tty->flags |= TTY_FLAG_STOPPED;

        ega_restore_screen(tty);

        for(tty->row = 0; tty->row < tty->vga_height; tty->row++)
        {
            for(tty->col = 0; tty->col < tty->vga_width; tty->col++)
            {
                uint8_t c, color, *font_data;

                c = egabuf[tty->col] & 0xff;
                color = (egabuf[tty->col] >> 8) & 0xff;

                if(attribbuf[tty->col] & CELL_FLAG_CHARSET_VT100)
                {
                    font_data = (attribbuf[tty->col] & CELL_FLAG_BOLD) ?
                                    vt100_font_array_bold : vt100_font_array;
                }
                else if(attribbuf[tty->col] & CELL_FLAG_CHARSET_SUPPL)
                {
                    font_data = (attribbuf[tty->col] & CELL_FLAG_BOLD) ?
                                    supplemental_font_array_bold : 
                                    supplemental_font_array;
                }
                else
                {
                    font_data = (attribbuf[tty->col] & CELL_FLAG_BOLD) ?
                                    ascii_font_array_bold : ascii_font_array;
                }

                __tputchar(tty, &font_data[(c & 0x7f) * char_height],
                              fb_to_vbe_color(ega_to_vga(tty, color & 0xf)),
                              fb_to_vbe_color(ega_to_vga(tty, (color >> 4) & 0xf)));
            }
            
            egabuf += tty->vga_width;
            attribbuf += tty->vga_width;
        }

        tty->row = save_row;
        tty->col = save_col;
        move_cur(tty);

        // if the tty was not stopped, restart it and awake anyone who might
        // have slept while we were restoring the screen
        if(!was_stopped && system_state == SYSTEM_STATE_RUNNING)
        {
            tty->flags &= ~TTY_FLAG_STOPPED;
            unblock_tasks(tty);
        }

        force_screen_refresh();
    }
    else
    {
        fb_cur_backbuf = fb_backbuf_gui;

        erase_display(tty, tty->vga_width, tty->vga_height, 2);
        move_cur(tty);
        force_screen_refresh();
        tty_send_signal(tty->pgid, SIGWINCH);
    }

    //printk("buf %lx, %lx, %lx\n", fb_cur_backbuf, fb_backbuf_text, fb_backbuf_gui);
}


int vga_resize_display(uint32_t neww, uint32_t newh)
{
    uint16_t *tmpbuf;
    uint8_t *tmpattribs;
    volatile int i, j;
    uint32_t k;
    uint32_t vgaw = ttytab[1].vga_width;
    uint32_t vgah = ttytab[1].vga_height;
    uint32_t new_vgaw, new_vgah;

    // get the new w & h in characters, not pixels
    new_vgaw = (neww / char_width);
    new_vgah = (newh / char_height);

    // alloc temp buffers
    if(!(tmpbuf = kmalloc(new_vgaw * new_vgah * 2)))
    {
        kpanic("fb: failed allocate ega buffer\n");
    }

    if(!(tmpattribs = kmalloc(new_vgaw * new_vgah)))
    {
        kpanic("fb: failed allocate attribs buffer\n");
    }

    // set global info
    vbe_framebuffer.width = neww;
    vbe_framebuffer.height = newh;
    vbe_framebuffer.pitch = neww * vbe_framebuffer.pixel_width;
    vbe_framebuffer.memsize = vbe_framebuffer.pitch *
                                    vbe_framebuffer.height;
    line_words = neww;

    get_framebuffer_wh(&vgaw, &vgah);

    // loop through ttys and expand/shrink their buffers to fit the new 
    // display size
    for(i = 1; i < NTTYS; i++)
    {
        struct tty_t *tty = &ttytab[i];
        uint32_t w = (new_vgaw < tty->vga_width) ? new_vgaw : tty->vga_width;
        uint32_t h = (new_vgah < tty->vga_height) ? new_vgah : tty->vga_height;
        int was_stopped = (tty->flags & TTY_FLAG_STOPPED);

        // stop the tty so no one can write to it and mess with us while we
        // restore the screen
        tty->flags |= TTY_FLAG_STOPPED;

        if(!(tty->flags & TTY_FLAG_NO_TEXT))
        {
            // text-based tty
            // walk through both the primary and secondary buffers
            for(j = 0; j < 2; j++)
            {
                uint16_t *egabuf = tty->buf[j];
                uint8_t *attribbuf = tty->cellattribs[j];
                uint16_t *dest = tmpbuf;
                uint8_t *destattrib = tmpattribs;

                if(!egabuf)
                {
                    continue;
                }

                // zero out temp buffers
                A_memset(dest, 0, new_vgaw * new_vgah * 2);
                A_memset(destattrib, 0, new_vgaw * new_vgah);

                // copy chars and their attribs to the temp buffers
                for(k = 0; k < h; k++)
                {
                    A_memcpy(dest, egabuf, w * 2);
                    A_memcpy(destattrib, attribbuf, w);

                    egabuf += tty->vga_width;
                    attribbuf += tty->vga_width;
                    dest += new_vgaw;
                    destattrib += new_vgaw;
                }

                // and copy them back to the tty buffers
                A_memcpy(tty->buf[j], tmpbuf, new_vgah * new_vgaw * 2);
                A_memcpy(tty->cellattribs[j], tmpattribs, new_vgah * new_vgaw);
            }
        }
        else
        {
            // gui-based tty
            A_memset(tty->buf[0], 0, new_vgah * new_vgaw * 2);
            A_memset(tty->cellattribs[0], 0, new_vgah * new_vgaw);
        }

        // fix the tty device to use the new specs
        tty->vga_width = vgaw;
        tty->vga_height = vgah;
        tty->window.ws_row = vgah;
        tty->window.ws_col = vgaw;
        tty->scroll_bottom = vgah;

        // if the tty was not stopped, restart it and awake anyone who might
        // have slept while we were restoring the screen
        if(!was_stopped)
        {
            tty->flags &= ~TTY_FLAG_STOPPED;
            unblock_tasks(tty);
        }

        // if this is not the gui tty, send a SIGWINCH signal to the 
        // foreground process group (we handle active tty with gui below)
        if(!(tty->flags & TTY_FLAG_NO_TEXT))
        {
            tty_send_signal(tty->pgid, SIGWINCH);
        }
    }

    // free temp memory
    kfree(tmpbuf);
    kfree(tmpattribs);

    // lastly update the screen
    hide_cur(&ttytab[cur_tty]);
    repaint_screen = 1;
    restore_screen(&ttytab[cur_tty]);

    return 0;
}


static int is_hex(char c)
{
    return ((c >= '0' && c <= '9') ||
            (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F'));
}

static uint32_t from_hex(char c)
{
    return (c >= 'A' && c <= 'F') ? (c - 'A' + 10) :
                (c >= 'a' && c <= 'f') ? (c - 'a' + 10) : (c - '0');
}

/*
 * Set a framebuffer palette color. The str is formatted as nrrggbb, which
 * gives us the following information:
 *    n    : color number (0-15)
 *    rr   : red component (0-255)
 *    gg   : green component (0-255)
 *    bb   : blue component (0-255)
 *
 * For more info, see: https://man7.org/linux/man-pages/man4/console_codes.4.html
 */
void fb_set_palette_from_str(struct tty_t *tty, char *str)
{
    int i;
    uint32_t r, g, b;

    // sanity check
    for(i = 0; i < 7; i++)
    {
        if(!is_hex(str[i]))
        {
            // bail out
            return;
        }
    }

    i = from_hex(str[0]);
    r = (from_hex(str[1]) << 4) | from_hex(str[2]);
    g = (from_hex(str[3]) << 4) | from_hex(str[4]);
    b = (from_hex(str[5]) << 4) | from_hex(str[6]);

    tty->fb_palette[i] = (r << 24) | (g << 16) | (b << 8) | 0xff;
}


/*
 * Define the G0 or G1 character sets. The parameter c should be one of:
 *    B   - select default (ISO/IEC 8859-1 mapping)
 *    0   - select VT100 graphics mapping
 *    U   - select null mapping (not currently implemented)
 *    K   - select user mapping (not currently implemented)
 *
 * If param which is 0, G0 is set, otherwie G1 is set. We do not currently
 * handle G2 or G3.
 *
 * For more info, see: https://man7.org/linux/man-pages/man4/console_codes.4.html
 */
void fb_change_charset(struct tty_t *tty, int which, char c)
{
    switch(c)
    {
        case 'B': tty->g[which] = ascii_font_array; break;
        case '0': tty->g[which] = vt100_font_array; break;
    }
}


/*
 * General block device control function.
 */
long fb_ioctl(dev_t dev, unsigned int cmd, char *arg, int kernel)
{
    UNUSED(dev);
    /*
    struct tty_t *tty;

    if(!(tty = get_struct_tty(dev)))
    {
        return -EINVAL;
    }
    */

    switch(cmd)
    {
        case FB_SWITCH_TTY:             // switch active TTY
            if(!arg)
            {
                return -EINVAL;
            }

            return switch_tty((int)(uintptr_t)arg);

        case FB_GET_VBE_BUF:             // get VBE buf info
            if(!arg)
            {
                return -EINVAL;
            }

            if(kernel)
            {
                A_memcpy(arg, &vbe_framebuffer, sizeof(vbe_framebuffer));
                return 0;
            }
            else
            {
                struct framebuffer_t copy;

                A_memcpy(&copy, &vbe_framebuffer, sizeof(vbe_framebuffer));
                copy.back_buffer = 0;

                if(vbe_framebuffer.type == 0)   // palette-indexed
                {
                    copy.palette_virt_addr = NULL;
                    copy.palette_phys_addr = NULL;
                }

                return copy_to_user(arg, &copy, sizeof(vbe_framebuffer));
            }

        case FB_GET_VBE_PALETTE:        // get VBE palette
            if(vbe_framebuffer.type != 0)   // must be palette-indexed
            {
                return -EINVAL;
            }

            // caller should have reserved enough memory by multiplying
            // color count (in the palette_num_colors member field) by 4
            if(!arg)
            {
                return -EINVAL;
            }

            return copy_to_user(arg, vbe_framebuffer.palette_virt_addr,
                                     vbe_framebuffer.palette_num_colors * 4);

        case FB_MAP_VBE_BACKBUF:         // map VBE back buffer
            {
                if(!arg)
                {
                    return -EINVAL;
                }

                int res;
                virtual_addr mapaddr;

                if((res = map_vbe_backbuf(&mapaddr)) < 0)
                {
                    return res;
                }

                if(kernel)
                {
                    A_memcpy(arg, &mapaddr, sizeof(virtual_addr));
                    return 0;
                }
                else
                {
                    return copy_to_user(arg, &mapaddr,
                                             sizeof(virtual_addr));
                }
            }

        /*
        case FB_SET_CURSOR:             // turn the cursor on/off
            if((int)(uintptr_t)arg)
            {
                tty->cursor_enabled = 1;
                move_cur(tty);
                tty->cursor_shown = 1;
            }
            else
            {
                hide_cur(tty);
                tty->cursor_enabled = 0;
                tty->cursor_shown = 0;
            }
            
            return 0;
        */

        case FB_INVALIDATE_AREA:
            if(!arg)
            {
                return -EINVAL;
            }

            if(!(ttytab[cur_tty].flags & TTY_FLAG_NO_TEXT))
            {
                return -EINVAL;
            }

            /*
            if(!(tty->flags & TTY_FLAG_ACTIVE))
            {
                return -EINVAL;
            }
            */
            
            Rect r;
            
            if(kernel)
            {
                A_memcpy(&r, arg, sizeof(Rect));
            }
            else
            {
                COPY_VAL_FROM_USER(&r.left, &(((Rect *)arg)->left));
                COPY_VAL_FROM_USER(&r.top, &(((Rect *)arg)->top));
                COPY_VAL_FROM_USER(&r.right, &(((Rect *)arg)->right));
                COPY_VAL_FROM_USER(&r.bottom, &(((Rect *)arg)->bottom));
            }
            
            //__asm__ __volatile__("xchg %%bx, %%bx"::);
            //printk("(%d,%d)", r.right, r.left);

            if(r.left < 0)
            {
                r.left = 0;
            }

            if(r.top < 0)
            {
                r.top = 0;
            }

            if(r.right >= (int)vbe_framebuffer.width)
            {
                r.right = (int)(vbe_framebuffer.width - 1);
            }

            if(r.bottom >= (int)vbe_framebuffer.height)
            {
                r.bottom = (int)(vbe_framebuffer.height - 1);
            }
            
            /*
            if(r.bottom <= r.top)
            {
                return -EINVAL;
            }
            */

            if(r.right <= r.left)
            {
                return -EINVAL;
            }

            unsigned where = r.left * vbe_framebuffer.pixel_width +
                             r.top * vbe_framebuffer.pitch;
            uint8_t *src = (uint8_t *)(fb_cur_backbuf + where);
            uint8_t *dest = (uint8_t *)(vbe_framebuffer.virt_addr + where);
            int cnt = (r.right - r.left + 1) * vbe_framebuffer.pixel_width;

            for( ; r.top <= r.bottom; r.top++)
            {
                A_memcpy(dest, src, cnt);
                src += vbe_framebuffer.pitch;
                dest += vbe_framebuffer.pitch;
            }

            return 0;
            

        case FB_INVALIDATE_SCREEN:      // force screen update
            repaint_screen = (int)(uintptr_t)arg;
            return 0;

        default:
            return -EINVAL;
    }
}

