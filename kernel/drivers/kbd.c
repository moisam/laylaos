/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2021, 2022, 2023, 2024, 2025, 2026 (c)
 * 
 *    file: kbd.c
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
 *  \file kbd.c
 *
 *  PS/2 Keyboard device driver implementation.
 */

//#define __DEBUG

#define KQUEUE_DEFINE_INLINES   1
#define KQUEUE_SIZE             KEY_BUF_SIZE

#include <kernel/laylaos.h>
#include <kernel/kbd.h>
#include <kernel/kqueue.h>
#include <kernel/mouse.h>
#include <kernel/io.h>
#include <kernel/irq.h>
#include <kernel/asm.h>
#include <kernel/tty.h>
#include <kernel/pic.h>
#include <kernel/keycodes.h>
#include <kernel/mutex.h>
#include <string.h>

uint16_t keybuf[KEY_BUF_SIZE];
struct kqueue_t kbd_queue;

volatile struct task_t *kbd_task = NULL;
volatile struct kernel_mutex_t kbd_lock = { 0, };

// modifier keys, indexed by PS2_KBD_MOD_* macros in kbd.h
volatile uint8_t _ps2_mods;

extern char xt_keycodes[];
extern char xt_esc_keycodes[];


static inline
void scancode_to_keycode(int scancode, int ext)
{
    // test if this is a break code (Original XT Scan Code Set specific)
    volatile int brk = (scancode & 0x80) << 8;
    char code;
    
    scancode &= ~KEYCODE_BREAK_MASK;

    code = ext ? xt_esc_keycodes[scancode] : xt_keycodes[scancode];
    
    if(code == 0)
    {
        return;
    }

#define LSTATE(bit)             (_ps2_mods & (1 << (PS2_KBD_MOD_ ## bit)))

    /*
     * Handle LED switching and modifiers here. We used to do this in the
     * process_key() call below, but now that we support USB keyboards
     * we cannot do this anymore, as USB keyboards handle their
     * own LED logic and modifier key states.
     */
    switch(code & 0xff)
    {
        case KEYCODE_CAPS:
            if(!brk)
            {
                kbd_set_leds(LSTATE(NUM), !LSTATE(CAPS), LSTATE(SCROLL));
                _ps2_mods ^= (1 << PS2_KBD_MOD_CAPS);
            }
            break;

        case KEYCODE_NUM:
            if(!brk)
            {
                kbd_set_leds(!LSTATE(NUM), LSTATE(CAPS), LSTATE(SCROLL));
                _ps2_mods ^= (1 << PS2_KBD_MOD_NUM);
            }
            break;

        case KEYCODE_SCROLL:
            if(!brk)
            {
                kbd_set_leds(LSTATE(NUM), LSTATE(CAPS), !LSTATE(SCROLL));
                _ps2_mods ^= (1 << PS2_KBD_MOD_SCROLL);
            }
            break;

        case KEYCODE_LCTRL:
        case KEYCODE_RCTRL:
            if(brk)
            {
                _ps2_mods &= ~(1 << PS2_KBD_MOD_CTRL);
            }
            else
            {
                _ps2_mods |= (1 << PS2_KBD_MOD_CTRL);
            }
            break;

        case KEYCODE_LSHIFT:
        case KEYCODE_RSHIFT:
            if(brk)
            {
                _ps2_mods &= ~(1 << PS2_KBD_MOD_SHIFT);
            }
            else
            {
                _ps2_mods |= (1 << PS2_KBD_MOD_SHIFT);
            }
            break;

        case KEYCODE_LALT:
        case KEYCODE_RALT:
            if(brk)
            {
                _ps2_mods &= ~(1 << PS2_KBD_MOD_ALT);
            }
            else
            {
                _ps2_mods |= (1 << PS2_KBD_MOD_ALT);
            }
            break;
    }

    // we still need to enqueue the key as GUI needs to keep track of all keys
    kbdbuf_enqueue(&kbd_queue, code | ((uint16_t)_ps2_mods << 8) | brk);

#undef LSTATE
}


void kbd_handle_code(int code)
{
    static int  _extended = 0;
    volatile int unblock = 0;
    
    // is this an extended code? If so, set it and return
    if(code == 0xE0 || code == 0xE1)
    {
        _extended = 1;
    }
    else
    {
        scancode_to_keycode((code & 0xff), _extended);
        _extended = 0;
        unblock = 1;
    }

    if(unblock)
    {
        unblock_kernel_task(kbd_task);
    }
}


/*
 * Keyboard task function.
 */
void kbd_task_func(void *arg)
{
    UNUSED(arg);

    volatile int code;
    volatile int has_keys;

    for(;;)
    {
        volatile struct tty_t *tty = &ttytab[cur_tty];
        has_keys = 0;

        //KDEBUG("kbd_task_func: checking\n");

        while(!kbdbuf_is_empty(&kbd_queue))
        {
            code = kbdbuf_dequeue(&kbd_queue) & 0xffff;
            tty->process_key((struct tty_t *)tty, code);
            has_keys = 1;
        }

        if(has_keys)
        {
            tty->copy_to_buf((struct tty_t *)tty);
        }

        // check no new keys since we spent some time copying keys and waking
        // up tasks in copy_to_buf() above
        if(kbdbuf_is_empty(&kbd_queue))
        {
            /*
            //block_task(&kbd_queue, 0);
            block_task2(&kbd_queue, PIT_FREQUENCY);
            */
            set_task_waitchan(this_core->cur_task, &kbd_queue);
            set_task_state(this_core->cur_task, TASK_SLEEPING);
            scheduler();
        }
    }
}

