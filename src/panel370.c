/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
 */
/* panel370.c: drive a PiDP-8/I front panel from SDL-Hercules (S/370).
 *
 * A Hercules loadable module (HDL).  A sampler thread reads the CPU's
 * PSW and the device blocks many thousand times per second and hands
 * each sample to bridge.c, which counts LED "on" time exactly like
 * set_pidp8i_leds() does under SIMH.  The unmodified pidp8i GPIO
 * thread (gpio-common.c + gpio-ils.c, incandescent lamp simulator)
 * turns those counts into lamp brightness.
 *
 * Nothing here writes to the emulated machine: the module only reads
 * REGS and DEVBLK fields without locks, which can tear a sample now and
 * then -- harmless for lamps.  The panel switches are read, never acted
 * on, except to choose what is displayed.
 *
 * LED map (PiDP-8/I label -> S/370 meaning), see README.md:
 *   PC   PSW instruction address bits 8-19  (24-bit IA, high half)
 *   MA   PSW instruction address bits 20-31 (low half)
 *   MB   DASD activity, 12 slots
 *   AC   connected 3270 terminals (left: dim = connected, bright =
 *        I/O) + tape activity (right, "split" slots)
 *   MQ   PSW bits 0-11: system mask + protection key
 *   AND TAD ISZ DCA   condition code 0 1 2 3 (one-hot)
 *   JMS JMP IOT OPR   program mask: fixed ovfl, dec ovfl, exp unfl, signif.
 *   FETCH supervisor state   EXECUTE problem state   DEFER DAT on
 *   WORD COUNT EC mode       CUR ADDR machine-check mask  BREAK ext. mask
 *   RUN started & not waiting   PAUSE wait state   ION I/O interrupts on
 *   SC   CPU busy bar (one lamp per 20 %)
 *   IF   CPU shown  (IF switches select it)
 *   DF   device page (DF switches select it)
 *   LINK other channel activity (unit record, 3270, CTC, ...)
 */

#include "hstdinc.h"
#include "hercules.h"
#include "bridge.h"

#ifndef PANEL370_VERSION
#define PANEL370_VERSION "dev"
#endif

#include <dirent.h>
#include <pthread.h>
#include <time.h>

/* SDL-Hercules before ~4.4 (e.g. TK5's 4.3.9999 g3df3b2f) */
#if !defined( MAX_CPU_ENGS ) && defined( MAX_CPU_ENGINES )
#define MAX_CPU_ENGS MAX_CPU_ENGINES
#endif

#define P370 "panel370"
#define NSLOT 12
#define MAXLIST 96

/* ---------------------------------------------------------------- */
/* Configuration (written by the command thread, read by sampler)   */
/* ---------------------------------------------------------------- */
static volatile int cfg_sample_us = 100;    /* sampler period          */
static volatile int cfg_hold_ms   = 40;     /* activity afterglow      */
static volatile int cfg_cpu       = -1;     /* -1 = IF switches        */
static volatile int cfg_page      = -1;     /* -1 = DF switches        */
static U16 cfg_list[2][MAXLIST];            /* explicit MB/AC devnums  */
static int cfg_nlist[2] = { -1, -1 };       /* -1 = automatic          */
static volatile int cfg_dirty = 1;          /* rebuild slot table      */
static volatile int cfg_tapes = 6;          /* AC: tape slots (right), rest = terminals (left) */
static pthread_mutex_t cfg_mx = PTHREAD_MUTEX_INITIALIZER;

/* ---------------------------------------------------------------- */
/* Run state                                                        */
/* ---------------------------------------------------------------- */
static pthread_t    smp_tid;
static int          smp_joinable;           /* smp_tid must be joined  */
static volatile int smp_running, smp_stop, gpio_running;
static pthread_mutex_t cmd_mx = PTHREAD_MUTEX_INITIALIZER;  /* commands */
static volatile U64 smp_count;              /* samples taken, total    */
static U64          rate_count;             /* for samples/s           */
static double       rate_t, rate_val;

/* Mirror of what the sampler asked for, for "panel370 show". */
static U64          mir_on[PB_ROWS][PB_COLS];
static U64          mir_n;
static pthread_mutex_t mir_mx = PTHREAD_MUTEX_INITIALIZER;

/* Device slots.  Row 0 = DASD (MB), row 1 = tape (AC). */
typedef struct {
    DEVBLK *dev;
    U16     devnum;
    int     wanted;                         /* listed, maybe missing   */
    U64     excps;
    double  t_act;                          /* last seen active        */
} SLOT;
static SLOT   slot[2][NSLOT];
static int    nclass[2];                    /* devices in class (auto) */
static int    cur_page = -1, cur_cpu = -1;
static double t_other;                      /* LINK afterglow          */

/* AC left part: connected 3270 terminals (TN3270 client attached),
 * packed from the left in device-number order. */
typedef struct {
    DEVBLK *dev;
    U64     excps;
    double  t_act;
} TERM;
static TERM     term[NSLOT];
static int      nterm;                      /* entries in term[]       */
static int      nterm_conn;                 /* connected, all          */
static uint16_t ac_dim;                     /* idle terminals: dim     */
static U64    other_excps;

/* ---------------------------------------------------------------- */
static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* 0 = DASD, 1 = tape, 2 = other channel device, -1 = ignore */
static int dev_class(U16 t)
{
    switch (t) {
    case 0x2305: case 0x2311: case 0x2314: case 0x3330: case 0x3340:
    case 0x3350: case 0x3375: case 0x3380: case 0x3390: case 0x9345:
    case 0x0671: case 0x3310: case 0x3370: case 0x9313: case 0x9332:
    case 0x9335: case 0x9336:
        return 0;
    case 0x3410: case 0x3411: case 0x3420: case 0x3422: case 0x3430:
    case 0x3480: case 0x3490: case 0x3590: case 0x8809: case 0x9347:
    case 0x9348:
        return 1;
    default:
        return 2;
    }
}

static int read_if_sw(void) { return (~pb_switches(1) >> 6) & 7; }
static int read_df_sw(void) { return (~pb_switches(1) >> 9) & 7; }

/* Sort helper for automatic slot assignment. */
static int cmp_dev(const void *a, const void *b)
{
    const DEVBLK *x = *(DEVBLK * const *)a, *y = *(DEVBLK * const *)b;
    return (int)x->devnum - (int)y->devnum;
}

static DEVBLK *find_dev(U16 devnum)
{
    for (DEVBLK *d = sysblk.firstdev; d; d = d->nextdev)
        if (d->allocated && d->devnum == devnum) return d;
    return NULL;
}

/* (Re)assign the 12 MB and 12 AC slots.  DEVBLKs are never freed by
 * Hercules (detach only clears 'allocated'), so walking the chain
 * without sysblk locks is safe; a device attached mid-walk is simply
 * picked up on the next rebuild. */
static void build_slots(int page)
{
    DEVBLK *cls[2][256];
    int n[2] = { 0, 0 };

    for (DEVBLK *d = sysblk.firstdev; d; d = d->nextdev) {
        if (!d->allocated) continue;
        int c = dev_class(d->devtype);
        if (c >= 0 && c < 2 && n[c] < 256) cls[c][n[c]++] = d;
    }
    int ntape = cfg_tapes;
    pthread_mutex_lock(&cfg_mx);
    for (int r = 0; r < 2; r++) {
        int psize = r ? ntape : NSLOT;          /* slots shown in row  */
        nclass[r] = n[r];
        qsort(cls[r], n[r], sizeof(DEVBLK *), cmp_dev);
        for (int s = 0; s < NSLOT; s++) {
            SLOT *sl = &slot[r][s];
            DEVBLK *d = NULL;
            int wanted = 0;
            U16 want = 0;
            int cnt = cfg_nlist[r] >= 0 ? cfg_nlist[r] : n[r];
            if (cnt > 0 && s < psize) {
                int pages = (cnt + psize - 1) / psize;   /* page wraps   */
                int i = (page % pages) * psize + s;
                if (i < cnt && cfg_nlist[r] >= 0) {          /* list         */
                    want = cfg_list[r][i];
                    wanted = 1;
                    d = find_dev(want);
                } else if (i < cnt)                          /* auto         */
                    d = cls[r][i];
            }
            sl->wanted = wanted;
            if (sl->dev != d) {
                sl->dev = d;
                sl->excps = d ? d->excps : 0;
                sl->t_act = 0;
            }
            sl->devnum = d ? d->devnum : want;
        }
    }
    pthread_mutex_unlock(&cfg_mx);
}

/* Poll device activity (about once per millisecond).
 * Returns the 12-bit MB and AC rows and the LINK bit. */
static void poll_devices(double t, uint16_t *mb, uint16_t *ac, int *link)
{
    static double t_chain;
    double hold = cfg_hold_ms / 1000.0;
    uint16_t rows[2] = { 0, 0 };
    int ntape = cfg_tapes;

    for (int r = 0; r < 2; r++)
        for (int s = 0; s < NSLOT; s++) {
            int pos = r ? NSLOT - ntape + s : s;  /* tapes sit on the right */
            if (pos >= NSLOT) break;
            SLOT *sl = &slot[r][s];
            DEVBLK *d = sl->dev;
            if (!d || !d->allocated) continue;      /* detached meanwhile */
            U64 x = d->excps;
            if (d->busy || d->startpending || x != sl->excps) {
                sl->t_act = t;
                sl->excps = x;
            }
            /* slot 0 = leftmost lamp = PDP-8 bit 0 = column 11 */
            if (sl->t_act > 0 && t - sl->t_act < hold)
                rows[r] |= 1 << (NSLOT - 1 - pos);
        }

    if (t - t_chain >= 0.010) {                 /* whole chain: 100/s  */
        U64 ox = 0;
        int obusy = 0;
        DEVBLK *conn[256];
        int nc = 0;
        t_chain = t;
        for (DEVBLK *d = sysblk.firstdev; d; d = d->nextdev)
            if (d->allocated && dev_class(d->devtype) == 2) {
                ox += d->excps;
                obusy |= d->busy;
                if (d->devtype == 0x3270 && d->connected && nc < 256)
                    conn[nc++] = d;
            }
        if (obusy || ox != other_excps) { t_other = t; other_excps = ox; }

        /* re-pack connected terminals, keeping each one's history */
        qsort(conn, nc, sizeof(DEVBLK *), cmp_dev);
        int room = NSLOT - ntape;
        if (room < 0) room = 0;
        TERM nt[NSLOT];
        int k = 0;
        for (int i = 0; i < nc && k < room; i++, k++) {
            nt[k].dev = conn[i]; nt[k].excps = conn[i]->excps; nt[k].t_act = 0;
            for (int j = 0; j < nterm; j++)
                if (term[j].dev == conn[i]) { nt[k] = term[j]; break; }
        }
        memcpy(term, nt, k * sizeof(TERM));
        nterm = k;
        nterm_conn = nc;
    }

    /* terminals: bright while I/O (with afterglow), dim while idle */
    uint16_t dim = 0;
    for (int i = 0; i < nterm; i++) {
        TERM *tm = &term[i];
        DEVBLK *d = tm->dev;
        int s = i;
        if (s >= NSLOT - ntape || !d->allocated || !d->connected) continue;
        U64 x = d->excps;
        if (d->busy || d->startpending || x != tm->excps) {
            tm->t_act = t;
            tm->excps = x;
        }
        if (tm->t_act > 0 && t - tm->t_act < hold)
            rows[1] |= 1 << (NSLOT - 1 - s);
        else
            dim |= 1 << (NSLOT - 1 - s);
    }
    ac_dim = dim;

    *mb = rows[0];
    *ac = rows[1];
    *link = t_other > 0 && t - t_other < hold;
}

/* Build one sample of all eight LED rows from CPU 'cpu'. */
static void cpu_rows(REGS *regs, uint16_t row[PB_ROWS])
{
    BYTE states   = regs->psw.states;
    BYTE sysmask  = regs->psw.sysmask;
    BYTE pkey     = regs->psw.pkey;
    BYTE cc       = regs->psw.cc;
    BYTE progmask = regs->psw.progmask;
    int  ec       = (states & BIT(PSW_EC_BIT)) != 0;
    int  wait     = (states & BIT(PSW_WAIT_BIT)) != 0;
    int  prob     = (states & BIT(PSW_PROB_BIT)) != 0;
    U32  ia;

    /* Same rule as MAYBE_SET_PSW_IA_FROM_IP(): while instruction
     * fetching runs from a cached page (aie valid), psw.IA is stale and
     * the live address is derived from 'ip'.  Pointers are read once;
     * no storage is touched. */
    BYTE *aie = regs->aie, *ip = regs->ip, *aip = regs->aip;
    if (aie != NULL)
        ia = (U32)(regs->AIV_L + ((uintptr_t)ip - (uintptr_t)aip));
    else
        ia = regs->psw.IA_L;
    ia &= 0x00FFFFFF;

    row[0] = (ia >> 12) & 07777;
    row[1] = ia & 07777;
    row[4] = ((uint16_t)sysmask << 4) | (pkey >> 4);

    uint16_t r5 = 0;
    r5 |= 1 << (11 - (cc & 3));                 /* AND TAD ISZ DCA     */
    r5 |= (progmask & 0x0F) << 4;               /* JMS JMP IOT OPR     */
    if (!prob)              r5 |= 1 << 3;       /* FETCH               */
    if (prob)               r5 |= 1 << 2;       /* EXECUTE             */
    if (ec && (sysmask & PSW_DATMODE)) r5 |= 1 << 1;   /* DEFER        */
    if (ec)                 r5 |= 1 << 0;       /* WORD COUNT          */
    row[5] = r5;

    int started = regs->cpustate == CPUSTATE_STARTED;
    int ion = ec ? (sysmask & PSW_IOMASK) != 0 : (sysmask & 0xFE) != 0;
    int pct = regs->cpupct;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int bar = (pct + 10) / 20;                  /* 0..5 lamps          */

    uint16_t r6 = 0;
    for (int i = 0; i < bar; i++) r6 |= 1 << (6 - i);  /* SC from left */
    if (started && !wait) r6 |= 1 << 7;         /* RUN                 */
    if (wait)             r6 |= 1 << 8;         /* PAUSE               */
    if (ion)              r6 |= 1 << 9;         /* ION                 */
    if (states & BIT(PSW_MACH_BIT)) r6 |= 1 << 0;   /* CUR ADDR        */
    if (ec ? (sysmask & PSW_EXTMASK) : (sysmask & 0x01)) r6 |= 1 << 1; /* BREAK */
    row[6] = r6;
}

static void *sampler(void *arg)
{
    (void)arg;
    uint16_t row[PB_ROWS] = { 0 };
    uint16_t mb = 0, ac = 0;
    int link = 0;
    double t_dev = 0, t_rescan = 0;

    rate_t = now_s();
    rate_count = smp_count;

    while (!smp_stop && !sysblk.shutdown) {
        double t = now_s();

        /* Which CPU and page?  Switches unless overridden. */
        /* Read each setting exactly once: a concurrent "cpu sw" must
         * not turn a checked value into -1 between two reads. */
        int ccpu = cfg_cpu, cpage = cfg_page;
        int cpu  = ccpu  >= 0 ? ccpu  : read_if_sw();
        int page = cpage >= 0 ? cpage : read_df_sw();
        int maxcpu = sysblk.maxcpu;
        if (maxcpu > MAX_CPU_ENGS) maxcpu = MAX_CPU_ENGS;
        if (page < 0) page = 0;
        if (cpu < 0 || cpu >= maxcpu || !sysblk.regs[cpu]) {
            cpu = 0;
            while (cpu < maxcpu && !sysblk.regs[cpu]) cpu++;
        }
        if (page != cur_page || cfg_dirty || t - t_rescan > 2.0) {
            cfg_dirty = 0;
            cur_page = page;
            t_rescan = t;
            build_slots(page);
        }
        cur_cpu = cpu;

        if (t - t_dev >= 0.001) {
            t_dev = t;
            poll_devices(t, &mb, &ac, &link);
        }

        /* cpu_uninit() NULLs sysblk.regs[cpu] under cpulock and frees
         * REGS after releasing it, so reading under the lock is safe.
         * The CPU thread does not hold it while executing (the timer
         * thread takes it every tick); if it is busy, keep last sample. */
        if (cpu < maxcpu && try_obtain_lock(&sysblk.cpulock[cpu]) == 0) {
            REGS *regs = sysblk.regs[cpu];
            if (regs)
                cpu_rows(regs, row);
            else
                row[0] = row[1] = row[4] = row[5] = row[6] = 0;
            release_lock(&sysblk.cpulock[cpu]);
        } else if (cpu >= maxcpu)
            row[0] = row[1] = row[4] = row[5] = row[6] = 0;

        row[2] = mb;
        row[3] = ac | ((smp_count & 3) == 0 ? ac_dim : 0);  /* dim = 25 % */
        row[7] = ((uint16_t)(page & 7) << 9) | ((uint16_t)(cpu & 7) << 6)
               | (link ? 1 << 5 : 0);

        if (gpio_running) pb_sample(row);       /* nobody swaps otherwise */
        smp_count++;

        if (pthread_mutex_trylock(&mir_mx) == 0) {
            mir_n++;
            for (int r = 0; r < PB_ROWS; r++)
                for (uint16_t v = row[r]; v; v &= v - 1)
                    mir_on[r][__builtin_ctz(v)]++;
            pthread_mutex_unlock(&mir_mx);
        }

        if (t - rate_t >= 1.0) {
            rate_val = (smp_count - rate_count) / (t - rate_t);
            rate_count = smp_count;
            rate_t = t;
        }

        struct timespec ts = { 0, (long)cfg_sample_us * 1000L };
        nanosleep(&ts, NULL);
    }
    smp_running = 0;
    return NULL;
}

/* ---------------------------------------------------------------- */
/* Guard: never share the panel with a running PiDP-8/I simulator.  */
/* ---------------------------------------------------------------- */
static int other_gpio_user(char *who, size_t wlen)
{
    static const char *names[] = { "pidp8i-sim", "pidp8i-sim-ils", "pdp8",
                                   "scanswitch", "pidp8i-test", NULL };
    DIR *dp = opendir("/proc");
    struct dirent *de;
    pid_t self = getpid();
    int found = 0;

    if (!dp) return 0;
    while (!found && (de = readdir(dp)) != NULL) {
        char path[300], buf[512];
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 0 || pid == self) continue;

        snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
        FILE *f = fopen(path, "r");
        if (f) {
            if (fgets(buf, sizeof buf, f)) {
                buf[strcspn(buf, "\n")] = 0;
                for (int i = 0; names[i]; i++)
                    if (!strcmp(buf, names[i])) {
                        snprintf(who, wlen, "%.64s (pid %d)", buf, (int)pid);
                        found = 1;
                    }
            }
            fclose(f);
        }
        if (found) break;

        /* Any process with the GPIO block mapped also counts. */
        snprintf(path, sizeof path, "/proc/%d/maps", (int)pid);
        f = fopen(path, "r");
        if (f) {
            while (fgets(buf, sizeof buf, f))
                if (strstr(buf, "/dev/gpiomem") || strstr(buf, " /dev/mem")) {
                    snprintf(who, wlen, "pid %d maps %s", (int)pid,
                             strstr(buf, "/dev/"));
                    who[strcspn(who, "\n")] = 0;
                    found = 1;
                    break;
                }
            fclose(f);
        }
    }
    closedir(dp);
    return found;
}

/* ---------------------------------------------------------------- */
/* Start / stop                                                     */
/* ---------------------------------------------------------------- */
static int p370_start(int force)
{
    char who[200];

    if (smp_running) { logmsg(P370 ": already running\n"); return 0; }
    if (!pb_virtual() && other_gpio_user(who, sizeof who)) {
        if (!force) {
            logmsg(P370 ": NOT started - the panel is in use by %s.\n"
                   P370 ": stop that program first (or 'panel370 start force').\n", who);
            return -1;
        }
        logmsg(P370 ": WARNING forcing start although %s uses the panel\n", who);
    }
    if (pb_start() != 0 || !pb_gpio_present()) {
        logmsg(P370 ": GPIO not available - sampling only (see 'panel370 show')\n");
        gpio_running = 0;
    } else
        gpio_running = 1;

    if (smp_joinable) {                         /* exited by itself    */
        pthread_join(smp_tid, NULL);
        smp_joinable = 0;
    }
    smp_stop = 0;
    smp_running = 1;
    cfg_dirty = 1;
    if (pthread_create(&smp_tid, NULL, sampler, NULL) == 0)
        smp_joinable = 1;
    else {
        smp_running = 0;
        if (gpio_running) { pb_stop(); gpio_running = 0; }
        logmsg(P370 ": cannot create sampler thread\n");
        return -1;
    }
    logmsg(P370 " " PANEL370_VERSION ": started (%s, sample every %d us)\n",
           pb_virtual() ? "virtual GPIO" : gpio_running ? "PiDP-8/I GPIO" : "no GPIO",
           cfg_sample_us);
    return 0;
}

static void p370_stop(void)
{
    if (smp_joinable) {
        smp_stop = 1;
        pthread_join(smp_tid, NULL);
        smp_joinable = 0;
        smp_running = 0;
    }
    if (gpio_running) {
        pb_stop();
        gpio_running = 0;
    }
}

/* ---------------------------------------------------------------- */
/* Console command: panel370 ...                                    */
/* ---------------------------------------------------------------- */
static const char *rowname[PB_ROWS] = {
    "PC  IA hi", "MA  IA lo", "MB  DASD ", "AC trm/tp",
    "MQ  sm+key", "IR/state ", "SC/R/P/I ", "DF IF L  "
};

static void show(void)
{
    static const char ramp[] = " .:-=+*#%@";
    U64 on[PB_ROWS][PB_COLS], n;
    float el[PB_ROWS][PB_COLS];
    int have_el = pb_vgpio_snapshot(el) == 0;

    pthread_mutex_lock(&mir_mx);
    memcpy(on, mir_on, sizeof on);
    n = mir_n;
    memset(mir_on, 0, sizeof mir_on);
    mir_n = 0;
    pthread_mutex_unlock(&mir_mx);

    logmsg(P370 ": %llu samples since last show%s\n", (unsigned long long)n,
           have_el ? "  (left: sampled duty, right: lamp after ILS)" : "");
    for (int r = 0; r < PB_ROWS; r++) {
        char a[PB_COLS + 1], b[PB_COLS + 1];
        for (int c = 0; c < PB_COLS; c++) {
            double v = n ? (double)on[r][PB_COLS - 1 - c] / n : 0;
            a[c] = ramp[(int)(v * 9 + 0.5)];
            double e = have_el ? el[r][PB_COLS - 1 - c] : 0;
            b[c] = ramp[(int)(e * 9 + 0.5)];
        }
        a[PB_COLS] = b[PB_COLS] = 0;
        if (have_el)
            logmsg(P370 ":  %s [%s]  [%s]\n", rowname[r], a, b);
        else
            logmsg(P370 ":  %s [%s]\n", rowname[r], a);
    }
}

static void status(void)
{
    uint16_t s0 = pb_switches(0), s1 = pb_switches(1), s2 = pb_switches(2);
    logmsg(P370 " " PANEL370_VERSION ": %s, gpio=%s, %.0f samples/s, period %d us, hold %d ms\n",
           smp_running ? "running" : "stopped",
           pb_virtual() ? "virtual" : gpio_running ? "pidp8i" : "none",
           rate_val, cfg_sample_us, cfg_hold_ms);
    logmsg(P370 ": cpu %d (%s), page %d (%s)\n", cur_cpu,
           cfg_cpu >= 0 ? "fixed" : "IF switches", cur_page,
           cfg_page >= 0 ? "fixed" : "DF switches");
    if (gpio_running || (smp_running && pb_virtual()))
        logmsg(P370 ": switches SR=%04o DF=%o IF=%o ctl=%04o (closed=1)\n",
               ~s0 & 07777, (~s1 >> 9) & 7, (~s1 >> 6) & 7, ~s2 & 07760);
    else
        logmsg(P370 ": switches not read (panel not running)\n");
    for (int r = 0; r < 2; r++) {
        char line[200];
        int k = snprintf(line, sizeof line, "%s %s:", r ? "AC tape (right)" : "MB DASD",
                         cfg_nlist[r] >= 0 ? "(list)" : "(auto)");
        for (int s = 0; s < (r ? cfg_tapes : NSLOT) && k < (int)sizeof line - 7; s++) {
            const SLOT *sl = &slot[r][s];
            if (sl->dev)         k += snprintf(line + k, sizeof line - k, " %04X", sl->devnum);
            else if (sl->wanted) k += snprintf(line + k, sizeof line - k, " %04X?", sl->devnum);
            else                 k += snprintf(line + k, sizeof line - k, " ----");
        }
        logmsg(P370 ": %s  [%d in class]\n", line, nclass[r]);
    }
    {
        char line[200];
        int k = snprintf(line, sizeof line, "AC terminals (lamps 0-%d):", NSLOT - 1 - cfg_tapes);
        for (int i = 0; i < nterm && k < (int)sizeof line - 7; i++)
            k += snprintf(line + k, sizeof line - k, " %04X", term[i].dev->devnum);
        logmsg(P370 ": %s  [%d connected]\n", line, nterm_conn);
    }
}

/* "0130-0137,0240" -> devnum list; returns count or -1 */
static int parse_list(char *s, U16 *out)
{
    int n = 0;
    char *save = NULL;
    for (char *tok = strtok_r(s, ", ", &save); tok; tok = strtok_r(NULL, ", ", &save)) {
        unsigned a, b;
        if (sscanf(tok, "%x-%x", &a, &b) == 2) {
            if (a > 0xFFFF || b > 0xFFFF || b < a) return -1;
            for (unsigned x = a; x <= b && n < MAXLIST; x++) out[n++] = (U16)x;
        } else if (sscanf(tok, "%x", &a) == 1 && a <= 0xFFFF) {
            if (n < MAXLIST) out[n++] = (U16)a;
        } else
            return -1;
    }
    return n;
}

static void help(void)
{
    logmsg(P370 ": commands:\n"
      "  panel370 start [force]   start sampler + panel (refuses if pidp8i runs)\n"
      "  panel370 stop            stop, lamps dark, GPIO released\n"
      "  panel370 status | show   state / ASCII view of the lamps\n"
      "  panel370 rate <us>       sampler period (10..5000, default 50)\n"
      "  panel370 hold <ms>       device activity afterglow (0..1000, default 40)\n"
      "  panel370 cpu <n>|sw      CPU shown (sw = IF switches)\n"
      "  panel370 page <n>|sw     device page (sw = DF switches)\n"
      "  panel370 mb auto|<list>  DASD slots, e.g. 0130-0137,0240\n"
      "  panel370 ac auto|<list>  tape slots, e.g. 0480-0483\n"
      "  panel370 split <n>       AC: n tape slots right, rest = 3270s left\n");
    if (pb_virtual())
        logmsg("  panel370 vsw <row> <octal>  close virtual switches (row 0 SR, 1 DF/IF, 2 ctl)\n");
}

static void p370_cmd(char *args)
{
    char *save = NULL;
    char *verb = strtok_r(args, " \t", &save);
    char *rest = strtok_r(NULL, "", &save);
    while (rest && (*rest == ' ' || *rest == '\t')) rest++;

    if (!verb || !strcasecmp(verb, "help"))   { help(); return; }
    if (!strcasecmp(verb, "start"))  { p370_start(rest && !strcasecmp(rest, "force")); return; }
    if (!strcasecmp(verb, "stop"))   { p370_stop(); logmsg(P370 ": stopped\n"); return; }
    if (!strcasecmp(verb, "status")) { status(); return; }
    if (!strcasecmp(verb, "show"))   { show(); return; }
    if (!strcasecmp(verb, "rate") && rest) {
        int v = atoi(rest);
        if (v < 10 || v > 5000) { logmsg(P370 ": rate 10..5000\n"); return; }
        cfg_sample_us = v; logmsg(P370 ": rate %d us\n", v); return;
    }
    if (!strcasecmp(verb, "hold") && rest) {
        int v = atoi(rest);
        if (v < 0 || v > 1000) { logmsg(P370 ": hold 0..1000\n"); return; }
        cfg_hold_ms = v; logmsg(P370 ": hold %d ms\n", v); return;
    }
    if ((!strcasecmp(verb, "cpu") || !strcasecmp(verb, "page")) && rest) {
        int v = !strcasecmp(rest, "sw") ? -1 : atoi(rest);
        if (v < -1 || v > 7) { logmsg(P370 ": 0..7 or sw\n"); return; }
        if (*verb == 'c' || *verb == 'C') cfg_cpu = v; else { cfg_page = v; cfg_dirty = 1; }
        logmsg(P370 ": %s %s\n", verb, rest); return;
    }
    if ((!strcasecmp(verb, "mb") || !strcasecmp(verb, "ac")) && rest) {
        int r = (verb[0] | 0x20) == 'a';
        U16 tmp[MAXLIST];
        int n = !strcasecmp(rest, "auto") ? -1 : parse_list(rest, tmp);
        if (n == -1 && strcasecmp(rest, "auto")) { logmsg(P370 ": bad device list\n"); return; }
        pthread_mutex_lock(&cfg_mx);
        if (n > 0) memcpy(cfg_list[r], tmp, n * sizeof(U16));
        cfg_nlist[r] = n;
        pthread_mutex_unlock(&cfg_mx);
        cfg_dirty = 1;
        if (!smp_running)
            build_slots(cur_page < 0 ? 0 : cur_page);
        else                                    /* let the sampler rebuild */
            for (int i = 0; i < 200 && cfg_dirty; i++) usleep(1000);
        logmsg(P370 ": %s %s\n", verb, n < 0 ? "auto" : "list set"); return;
    }
    if (!strcasecmp(verb, "split") && rest) {
        int v = atoi(rest);
        if (v < 0 || v > NSLOT || (v == 0 && *rest != '0')) { logmsg(P370 ": split 0..12 (tape slots in AC)\n"); return; }
        cfg_tapes = v; cfg_dirty = 1;
        logmsg(P370 ": AC = %d tape slots + %d terminal slots\n", v, NSLOT - v); return;
    }
    if (!strcasecmp(verb, "vsw") && rest && pb_virtual()) {
        int row; unsigned m;
        if (sscanf(rest, "%d %o", &row, &m) == 2) { pb_vgpio_set_switches(row, (uint16_t)m); return; }
    }
    help();
}

/* panel_command hook: take "panel370 ..." lines, pass the rest on. */
static void *(*next_cmd)(char *);

static void *p370_panel_command(char *cmd)
{
    char *p = cmd;
    while (*p == ' ' || *p == '\t') p++;
    if (!strncasecmp(p, P370, sizeof P370 - 1)
        && (p[sizeof P370 - 1] == 0 || p[sizeof P370 - 1] == ' '
            || p[sizeof P370 - 1] == '\t')) {
        char buf[512];
        strncpy(buf, p + sizeof P370 - 1, sizeof buf - 1);
        buf[sizeof buf - 1] = 0;
        pthread_mutex_lock(&cmd_mx);            /* script/HTTP/console */
        p370_cmd(buf);
        pthread_mutex_unlock(&cmd_mx);
        return NULL;
    }
    next_cmd = hdl_next(&p370_panel_command);
    return next_cmd ? next_cmd(cmd) : NULL;
}

/* ---------------------------------------------------------------- */
/* HDL sections                                                     */
/* ---------------------------------------------------------------- */
#if defined( HDL_USE_LIBTOOL )
#define hdl_ddev panel370_LTX_hdl_ddev
#define hdl_depc panel370_LTX_hdl_depc
#define hdl_reso panel370_LTX_hdl_reso
#define hdl_init panel370_LTX_hdl_init
#define hdl_fini panel370_LTX_hdl_fini
#endif

HDL_DEPENDENCY_SECTION;
{
    HDL_DEPENDENCY( HERCULES );
    HDL_DEPENDENCY( SYSBLK );
    HDL_DEPENDENCY( REGS );
    HDL_DEPENDENCY( DEVBLK );
}
END_DEPENDENCY_SECTION

/* Runs from hdl_atexit before release_config (shutdown routines run in
 * reverse order of registration), so the sampler is gone before CPUs
 * and devices are released. */
static volatile int in_shutdown;            /* set by the HDL shut hook */

static void p370_shutdown(void *arg)
{
    if (arg) in_shutdown = 1;                   /* called from hdl_atexit  */
    pthread_mutex_lock(&cmd_mx);
    p370_stop();
    pthread_mutex_unlock(&cmd_mx);
}

/* "rmmod panel370" reaches HDL through our own panel_command hook, so
 * HDL's dlclose() would pull the code out from under a live stack
 * frame.  Take an extra reference with RTLD_NODELETE: dlclose() then
 * leaves the code mapped, rmmod returns safely, and a later ldmod of
 * the same file reuses it (a rebuilt file loads as a fresh copy). */
static int pinned;

static void pin_self(void)
{
    if (pinned) return;
    if (pb_pin_self())                          /* src/pin.c           */
        pinned = 1;
    else
        logmsg(P370 ": cannot pin module in memory, rmmod disabled\n");
}

HDL_REGISTER_SECTION;
{
    pin_self();
    HDL_REGISTER( panel_command, p370_panel_command );
    hdl_addshut( P370, p370_shutdown, (void *)1 );
}
END_REGISTER_SECTION

/* rmmod: stop everything.  Unloading is only allowed when pin_self()
 * worked; otherwise stay loaded (like dyngui does).  The shutdown hook
 * is left registered on purpose: its code stays mapped and it is a
 * no-op once stopped (hdl_delshut is unsafe for the last list entry). */
HDL_FINAL_SECTION;
{
    p370_shutdown(NULL);
    if (!sysblk.shutdown && !in_shutdown) {
        if (pinned)
            logmsg(P370 ": stopped and unloaded; ldmod loads it again\n");
        else {
            logmsg(P370 ": stopped; the module stays loaded (use 'panel370 start' to resume)\n");
            rc = 1;
        }
    }
}
END_FINAL_SECTION
