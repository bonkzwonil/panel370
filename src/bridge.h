/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
 */
/* bridge.h: the only interface between the Hercules side (panel370.c)
 * and the pidp8i side (gpio-common.c, gpio-ils.c).  Neither side sees
 * the other's headers. */
#ifndef PANEL370_BRIDGE_H
#define PANEL370_BRIDGE_H
#include <stdint.h>

#define PB_ROWS 8
#define PB_COLS 12

int      pb_start(void);                 /* map GPIO, start ILS thread; 0 = ok */
void     pb_stop(void);                  /* stop thread, LEDs dark            */
int      pb_gpio_present(void);
void     pb_sample(const uint16_t rows[PB_ROWS]);  /* one "major state"  */
uint16_t pb_switches(int row);           /* raw, active low (0 = closed)      */
int      pb_virtual(void);               /* 1 = built against vgpio           */
/* vgpio only: electrical duty per LED since last call, 0..1 */
int      pb_vgpio_snapshot(float out[PB_ROWS][PB_COLS]);
void     pb_vgpio_set_switches(int row, uint16_t closed_mask);
/* pin.c: keep this module mapped after dlclose(); 1 = ok */
int pb_pin_self(void);

#endif
