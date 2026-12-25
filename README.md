# panel370 – a PiDP-8/I front panel for Hercules (S/370)

panel370 is a [Hercules](https://github.com/SDL-Hercules-390/hyperion)
loadable module that turns the front panel of a
[PiDP-8/I](https://obsolescence.dev/pidp8) into a System/370 console.
It drives the lamps and reads the switches with the PiDP-8/I's own GPIO
code, including its incandescent lamp simulator. The lamps glow and fade
like the real thing, but they show what a 370 is doing: the 24-bit PSW
instruction address, DASD and tape activity, connected terminals, and
the PSW state bits.

![The PiDP-8/I panel labelled with what each lamp shows under S/370](docs/panel-map.png)

An interactive version of this map, with lamps that light up, is in
[`docs/panel-map.html`](docs/panel-map.html).

## Lamp map

| Panel label | S/370 meaning |
|---|---|
| PROGRAM COUNTER | PSW instruction address bits 8–19 (high half of the 24-bit address) |
| MEMORY ADDRESS | PSW instruction address bits 20–31 (low half) |
| MEMORY BUFFER | DASD activity, 12 slots (leftmost = slot 0) |
| ACCUMULATOR | left: connected 3270 terminals (dim = connected, bright = I/O); right: tape activity (`panel370 split <n>` = tape slots, default 6) |
| MULTIPLIER QUOTIENT | PSW bits 0–11: system mask (8) and protection key (4) |
| AND TAD ISZ DCA | condition code 0 1 2 3 (one lamp) |
| JMS JMP IOT OPR | program mask: fixed-point overflow, decimal overflow, exponent underflow, significance |
| FETCH / EXECUTE | supervisor state / problem state |
| DEFER | DAT on |
| WORD COUNT | EC mode |
| CURRENT ADDRESS | machine-check mask |
| BREAK | external interrupt mask |
| ION | I/O interrupts enabled |
| PAUSE | wait state |
| RUN | CPU started and not waiting |
| STEP COUNTER | CPU busy bar, one lamp per 20 % |
| INSTRUCTION FIELD | number of the CPU shown |
| DATA FIELD | device page shown |
| LINK | any other channel activity (reader, printer, punch, 3270, CTC, …) |

Brightness is the share of samples in which a bit was set. An address
bit that is set half the time glows at half brightness, and a busy disk
glows steadily.

A device counts as active while it is busy or has a start pending, or
when its EXCP count changed. An afterglow (`hold`, default 40 ms) keeps
short cached CCKD I/Os visible. The slots fill with the DASD and tape
devices in device-number order, or with an explicit list. With more than
12 disks or more tape devices than tape slots, the DF switches select the
page.

The left part of the ACCUMULATOR shows 3270 terminals that have a TN3270
client connected, packed from the left in device-number order. Hercules
knows about the connection, not about the VTAM or TSO logon, so a
terminal showing the logon screen counts too. An idle connected terminal
glows dimly (a quarter of the samples); each screen I/O lights it fully,
with the same afterglow as the disks.

### Switches

The switches are **only read**. Nothing on the panel can stop, start,
IPL or otherwise touch the emulated machine.

- IF switches: which CPU's PSW is shown (falls back to CPU 0)
- DF switches: device page (wraps around)
- all other switches: ignored (shown in `panel370 status`)

## Quick start

1. **Stop the PiDP-8/I simulator.** Only one program may drive the panel
   (see [below](#never-two-masters-on-one-panel)).
2. Get a `panel370.so` that matches your Hercules: either from the
   [releases](../../releases) or [build it](#building).
3. At the Hercules console:

   ```
   ldmod /full/path/to/panel370.so
   panel370 start
   ```

To load it at every start, put both lines into your Hercules `.rc` file.
The user running Hercules must be able to open `/dev/gpiomem`; on
Raspberry Pi OS that means membership in the `gpio` group.

### Prebuilt modules

Every release has modules for Raspberry Pi OS (bullseye or later),
32-bit (`armhf`) and 64-bit (`arm64`). Tagged releases are fixed
versions; the pre-release [`latest`](../../releases/tag/latest) is
rebuilt from `main` after every successful CI run.

| Hercules | release file |
|---|---|
| 4.3.9999 (g3df3b2f), the one shipped with [TK5](https://www.prince-webdesign.nl/tk5) | `panel370-*-hercules-4.3.9999-tk5-<arch>.so` |
| SDL-Hercules 4.9.1, built with plain `./configure` | `panel370-*-hercules-4.9.1-<arch>.so` |

The Hercules console command `version` shows which Hercules you run.
If `ldmod` refuses the module ("HHC01509E HDL: dependency check failed"),
your Hercules was built differently; build the module yourself. Hercules
checks before it runs any module code, so a mismatch never crashes it.

## Console command

```
panel370 start [force]   start sampler + panel (refuses while pidp8i runs)
panel370 stop            stop, lamps dark, GPIO released
panel370 status          version, samples/s, switches, slot assignment
panel370 show            ASCII view of the lamps since the last 'show'
panel370 rate <us>       sampler period, 10..5000 (default 100)
panel370 hold <ms>       activity afterglow, 0..1000 (default 40)
panel370 cpu <n>|sw      CPU shown (sw = IF switches)
panel370 page <n>|sw     device page (sw = DF switches)
panel370 mb auto|<list>  DASD slots, e.g. 0130-0137,0240
panel370 ac auto|<list>  tape slots, e.g. 0480-0483
panel370 split <n>       AC: n tape slots right (default 6), rest = 3270s left
panel370 vsw <row> <oct> virtual-panel build only: close switches
```

`ldmod` only loads the module; nothing touches the GPIO until `panel370
start`. `panel370 stop` darkens the lamps and releases the pins.
`rmmod /full/path/to/panel370.so` stops the panel and unloads the module,
so you can replace it without restarting Hercules: rebuild with `make`,
then `ldmod` and `panel370 start` again. Install a new file by replacing
it (`make`, or `cp` to a temporary name and `mv`), never by copying over
the loaded file in place: that rewrites code Hercules is running.

The command reaches the module through its own command hook, so the
module pins itself in memory (`RTLD_NODELETE`): HDL's `dlclose()` then
cannot pull the code out from under that stack frame. A rebuilt file
loads as a fresh copy next to the old, stopped one. At Hercules shutdown
a shutdown hook stops the sampler before CPUs and devices are released.

## Never two masters on one panel

The PiDP-8/I GPIO code has no lock, so two programs multiplexing the
same pins garble the panel. `panel370 start` therefore refuses to run
while a process named `pidp8i-sim`, `pdp8`, `scanswitch` or
`pidp8i-test` exists, or while any process has `/dev/gpiomem*` or
`/dev/mem` mapped. `force` overrides this; don't use it.

If the PiDP-8/I simulator runs as the `pidp8i` service, keep in mind
that `pidp8i stop` and `systemctl stop pidp8i` also end the `screen`
session the simulator runs in, along with anything else inside it.

## Building

The module has to be compiled against the source of **the same Hercules
version, configured the same way** as the Hercules that loads it. At
`ldmod` time Hercules compares its version (major.intermediate.minor)
and the sizes of its SYSBLK, REGS and DEVBLK structures with the
module's.

A configured source tree is enough; Hercules itself does not need to be
built. On Raspberry Pi OS:

```sh
sudo apt install build-essential git autoconf automake libtool libltdl-dev m4 cmake zlib1g-dev libbz2-dev

# Hercules source at the version you run
git clone https://github.com/SDL-Hercules-390/hyperion.git
cd hyperion
git checkout Release_4.9.1          # TK5: git checkout 3df3b2f7ad65604cdbc7cfe845f1eacc432f8468
./autogen.sh
./configure                         # TK5: ./configure --enable-multi-cpu=64
cd ..

# the module
git clone https://github.com/bonkzwonil/panel370.git
cd panel370
make HERC_SRC=../hyperion
# result: build/panel370.so
```

`ci/build-module.sh <ref> <name> [configure options]` does the same in
one step; the release builds use it.

Use the `configure` options your Hercules was built with. A different
maximum number of CPUs (`--enable-multi-cpu`) changes the structure
sizes, and the module will then be refused.

Build variables: `HERC_SRC` (configured Hercules tree, default
`../hyperion`), `HERC_LIB` (optional directory with `libherc*.so` to link
against), `VGPIO=1` (virtual panel, see below), `OUT` (build directory).

## How it works

```
 Hercules CPU threads             panel370.so
 ┌──────────────┐  read only   ┌─────────────────────┐   pdis_update    ┌───────────────────┐
 │ REGS (PSW)   │─────────────▶│ sampler thread      │─────────────────▶│ pidp8i GPIO thread│──▶ LEDs
 │ DEVBLK chain │  ~9k/s       │ (panel370.c)        │  on-counts per   │ gpio-ils.c (ILS)  │◀── switches
 └──────────────┘              └─────────────────────┘  LED, swapped    └───────────────────┘
```

Under SIMH, the PDP-8 CPU loop calls `set_pidp8i_leds()` every few
instructions. panel370 leaves Hercules' CPU loop alone. Instead a sampler
thread reads the CPU's PSW and the device blocks every 100 µs and counts
"on" samples per LED into the same double-buffered `display` structure.
The lamp simulator thread turns those counts into brightness.

The lamp code is the PiDP-8/I's own. `gpio-common.c` (multiplexing,
switch scanning, debouncing) and `gpio-ils.c` (Ian Schofield's
incandescent lamp simulator) are vendored from
[tangentsoft/pidp8i](https://github.com/tangentsoft/pidp8i); see
`vendor/UPSTREAM`. Every local change is marked `PANEL370`.

Two compilation units keep the code bases apart: `src/bridge.c` sees only
pidp8i headers, `src/panel370.c` only Hercules headers.

### Safety inside Hercules

- REGS is read under `try_obtain_lock(&sysblk.cpulock[cpu])`. If the lock
  is busy, the sample is skipped.
- Hercules never frees DEVBLKs, so the device chain is walked without
  locks, and `allocated` is checked again.
- The GPIO is mapped once per process and kept across stop/start, because
  pinctrl asserts on re-initialisation. The vendored code is built with
  `NDEBUG`, so no assert can abort Hercules.
- Console commands are serialised; no signal handlers are installed.

## Testing without a panel

`make HERC_SRC=… VGPIO=1` replaces the Raspberry Pi GPIO library with
`src/vgpio.c`, an electrical model of the LED matrix. An LED counts as lit
while its row pin drives HIGH and its column pin LOW, and the lit time is
integrated. `panel370 show` then prints what the sampler asked for and
what the lamp simulator produced, side by side:

```
panel370:  IR/state  [@       @   ]  [%       %   ]
```

- `smoke/run-smoke.sh build/panel370.so [hercules-prefix]` loads the
  module into a throw-away Hercules, starts and stops it, and checks the
  log. CI runs it on every push.
- `test/` holds a small S/370 workload with DASD and tape I/O at
  different rates, for a lively panel. See `test/README-test.md`.

## Upstream issues found while vendoring

- `gpio-common.c` printed an `int` with `%s` on the "another PiDP-8/I
  program runs" path: harmless in SIMH's exit path, a crash inside
  Hercules. Fixed here.
- `gpio-ils.c` parses `PIDP8I_ILS_RAMP` with `%d` into `uint64_t` slots
  (the upper halves stay garbage), and `sleep_ns()` puts values of 1 s
  or more into `tv_nsec` (EINVAL, so the real-time thread would spin).
  Both fixed.

## License

Copyright © 2026 Mathias Menzel-Nielsen

panel370 is released under the BSD 2-Clause License, see [LICENSE](LICENSE).

The vendored PiDP-8/I code (`vendor/pidp8i`, SIMH license) and Raspberry
Pi pinctrl code (`vendor/pinctrl`, BSD 3-clause) keep their own licenses;
see `vendor/UPSTREAM`.

PiDP-8/I is a project by Oscar Vermeulen. PDP-8 is a trademark of Hewlett
Packard Enterprise; System/370 is a trademark of IBM. panel370 is not
affiliated with either.
