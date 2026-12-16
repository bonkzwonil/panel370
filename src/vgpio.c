/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
 */
/* vgpio.c: a virtual PiDP-8/I board behind the pinctrl gpiolib API.
 *
 * Replaces vendor/pinctrl for local tests on a machine without the
 * panel.  It models the matrix electrically: an LED is lit while its
 * row pin (ledrows[], GPIO 20-27) is an output driven HIGH and its
 * column pin is an output driven LOW.  Lit time is integrated per LED,
 * so vgpio_snapshot() returns what a viewer would actually perceive
 * from gpio-ils.c's PWM, not what the sampler intended.
 *
 * Switch rows (GPIO 16-18) work the same way: a closed switch pulls
 * its column LOW while its row pin is driven LOW. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "gpiolib.h"
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define NPINS 54
static const uint8_t v_ledrows[8] = {20, 21, 22, 23, 24, 25, 26, 27};
static const uint8_t v_swrows[3]  = {16, 17, 18};
static const uint8_t v_cols[12]   = {13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 15, 14};

static int      fsel[NPINS];
static int      drive[NPINS];
static double   lit[8][12];        /* seconds lit since last snapshot */
static double   t_last, t_snap;
static uint16_t sw_closed[3];
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int is_out(unsigned p) { return fsel[p] == GPIO_FSEL_OUTPUT; }

/* Credit the time since the last pin change to every LED lit now. */
static void integrate(void)
{
    double t = now_s(), dt = t - t_last;
    t_last = t;
    if (dt <= 0) return;
    for (int r = 0; r < 8; r++) {
        unsigned rp = v_ledrows[r];
        if (!(is_out(rp) && drive[rp] == DRIVE_HIGH)) continue;
        for (int c = 0; c < 12; c++) {
            unsigned cp = v_cols[c];
            if (is_out(cp) && drive[cp] == DRIVE_LOW) lit[r][c] += dt;
        }
    }
}

int gpiolib_init(void)
{
    t_last = t_snap = now_s();
    for (int i = 0; i < NPINS; i++) { fsel[i] = GPIO_FSEL_INPUT; drive[i] = DRIVE_HIGH; }
    return 1;
}
int gpiolib_mmap(void) { return 0; }

static void set_fsel_locked(unsigned g, int f) { integrate(); fsel[g] = f; }

void gpio_set_fsel(unsigned g, const GPIO_FSEL_T f)
{
    if (g >= NPINS) return;
    pthread_mutex_lock(&mx); set_fsel_locked(g, f); pthread_mutex_unlock(&mx);
}
void gpio_set_dir(unsigned g, GPIO_DIR_T d)
{
    if (g >= NPINS) return;
    pthread_mutex_lock(&mx);
    set_fsel_locked(g, d == DIR_OUTPUT ? GPIO_FSEL_OUTPUT : GPIO_FSEL_INPUT);
    pthread_mutex_unlock(&mx);
}
void gpio_set_drive(unsigned g, GPIO_DRIVE_T d)
{
    if (g >= NPINS) return;
    pthread_mutex_lock(&mx); integrate(); drive[g] = d; pthread_mutex_unlock(&mx);
}
void gpio_set_pull(unsigned g, GPIO_PULL_T p) { (void)g; (void)p; }

int gpio_get_level(unsigned g)
{
    int col = -1;
    for (int c = 0; c < 12; c++) if (v_cols[c] == g) col = c;
    if (col < 0) return 1;
    int level = 1;                                  /* pull-up */
    pthread_mutex_lock(&mx);
    for (int r = 0; r < 3; r++) {
        unsigned rp = v_swrows[r];
        if (is_out(rp) && drive[rp] == DRIVE_LOW && (sw_closed[r] >> col & 1))
            level = 0;
    }
    pthread_mutex_unlock(&mx);
    return level;
}

/* Fraction of wall time each LED was lit, scaled by the 8-row
 * multiplex so that "lit in its whole row slot" reads as 1.0. */
int vgpio_snapshot(float out[8][12])
{
    pthread_mutex_lock(&mx);
    integrate();
    double span = t_last - t_snap;
    for (int r = 0; r < 8; r++)
        for (int c = 0; c < 12; c++) {
            double v = span > 0 ? lit[r][c] / span * 8.0 : 0;
            out[r][c] = v > 1 ? 1 : (float)v;
            lit[r][c] = 0;
        }
    t_snap = t_last;
    pthread_mutex_unlock(&mx);
    return 0;
}

void vgpio_set_switches(int row, uint16_t mask)
{
    if (row >= 0 && row < 3) sw_closed[row] = mask & 07777;
}
