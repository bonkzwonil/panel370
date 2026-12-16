/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
 */
/* bridge.c: pidp8i side of panel370.  Feeds pdis_update exactly the way
 * set_pidp8i_leds() in pidp8i's main.c does, so gpio-ils.c sees the
 * same data model as under SIMH. */
#include "pidp8i.h"
#include "bridge.h"
#include <string.h>

/* gpio-common.c expects the simulator to define nothing else; the
 * cpuRun / suppressILS / forceNLS flags live in gpio-common.c. */
extern int cpuRun;

int pb_start(void)
{
    cpuRun = 1;
    return start_pidp8i_gpio_thread(1);
}

void pb_stop(void)
{
    stop_pidp8i_gpio_thread();
    if (pidp8i_gpio_present) turn_off_pidp8i_leds();
}

int pb_gpio_present(void) { return pidp8i_gpio_present; }

void pb_sample(const uint16_t rows[PB_ROWS])
{
    /* Same idea as set_pidp8i_row_leds(): take pdis_update once so a
     * concurrent swap leaves this sample complete on one buffer. */
    display *pd = pdis_update;
    ++pd->cycle_count;
    for (int r = 0; r < NLEDROWS; ++r) {
        uint16_t v = rows[r];
        size_t *prow = pd->on[r];
        pd->curr[r] = v;
        while (v) {
            int c = __builtin_ctz(v);
            if (c >= NCOLS) break;
            ++prow[c];
            v &= v - 1;
        }
    }
}

uint16_t pb_switches(int row)
{
    return (row >= 0 && row < NROWS) ? switchstatus[row] : 0xFFFF;
}

#ifdef PANEL370_VGPIO
extern int  vgpio_snapshot(float out[PB_ROWS][PB_COLS]);
extern void vgpio_set_switches(int row, uint16_t mask);
int  pb_virtual(void) { return 1; }
int  pb_vgpio_snapshot(float o[PB_ROWS][PB_COLS]) { return vgpio_snapshot(o); }
void pb_vgpio_set_switches(int r, uint16_t m) { vgpio_set_switches(r, m); }
#else
int  pb_virtual(void) { return 0; }
int  pb_vgpio_snapshot(float o[PB_ROWS][PB_COLS]) { (void)o; return -1; }
void pb_vgpio_set_switches(int r, uint16_t m) { (void)r; (void)m; }
#endif
