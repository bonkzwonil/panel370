# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
# panel370 - PiDP-8/I front panel for SDL-Hercules
#
#   make HERC_SRC=/path/to/hyperion                  real GPIO (Raspberry Pi)
#   make HERC_SRC=/path/to/hyperion VGPIO=1          virtual panel (tests)
#
# HERC_SRC is a *configured* SDL-Hercules source tree (./autogen.sh &&
# ./configure; no make needed) checked out at the exact version of the
# Hercules that will load the module: HDL compares the version string and
# sizeof(SYSBLK), sizeof(REGS), sizeof(DEVBLK) at ldmod time.
#
# HERC_LIB (optional) is a directory with libherc.so, libhercs.so and
# libhercu.so to link against. Without it the module is linked with
# undefined Hercules symbols, which Hercules itself resolves at ldmod.

HERC_SRC ?= ../hyperion
HERC_LIB ?= $(wildcard $(HERC_SRC)/.libs)
VGPIO    ?= 0
CC       ?= gcc
OUT      ?= build
PANEL370_VERSION ?= $(shell git describe --tags --always --dirty 2>/dev/null || echo dev)

ifneq ($(MAKECMDGOALS),clean)
ifeq ($(wildcard $(HERC_SRC)/config.h),)
  $(error HERC_SRC=$(HERC_SRC) is not a configured SDL-Hercules tree (no config.h))
endif
endif

# Version numbers exactly as the Hercules build computes them.
DV   = $(HERC_SRC)/_dynamic_version $(HERC_SRC)
HVER := $(foreach v,MAJ INT MIN BLD,-DVERS_$(v)=$(shell $(DV) VERS_$(v) 2>/dev/null))
HDYN := $(shell $(DV) VERSION 2>/dev/null)

COMMON_CFLAGS = -O2 -g -fPIC -pthread -D_GNU_SOURCE -Wall $(EXTRA_CFLAGS)

# pidp8i side: own include path (its config.h is not Hercules' config.h)
P8_CFLAGS = $(COMMON_CFLAGS) -fvisibility=hidden -DPIDP8I -DNDEBUG \
            -Ishim -Ivendor -Ivendor/pidp8i -Ivendor/pinctrl -Isrc

# Hercules side: same defines/includes as Hercules' own modules
HC_CFLAGS = $(COMMON_CFLAGS) -DHAVE_CONFIG_H $(HVER) \
            -DDYNAMIC_VERSION=\"$(HDYN)\" \
            -DPANEL370_VERSION=\"$(PANEL370_VERSION)\" \
            -I$(HERC_SRC) -I$(HERC_SRC)/crypto/include \
            -I$(HERC_SRC)/decNumber/include -I$(HERC_SRC)/SoftFloat/include \
            -I$(HERC_SRC)/telnet/include -Isrc -Wno-unused-parameter

HERC_LIBS = $(if $(HERC_LIB),-L$(HERC_LIB) -lherc -lhercs -lhercu)

P8_SRC = vendor/pidp8i/gpio-common.c vendor/pidp8i/gpio-ils.c src/bridge.c src/pin.c
ifeq ($(VGPIO),1)
  P8_SRC   += src/vgpio.c
  P8_CFLAGS += -DPANEL370_VGPIO
else
  P8_SRC += vendor/pinctrl/gpiolib.c vendor/pinctrl/gpiochip_bcm2835.c \
            vendor/pinctrl/gpiochip_bcm2712.c vendor/pinctrl/gpiochip_rp1.c \
            vendor/pinctrl/util.c
endif

P8_OBJ = $(patsubst %.c,$(OUT)/%.o,$(P8_SRC))
HC_OBJ = $(OUT)/src/panel370.o

all: $(OUT)/panel370.so

$(OUT)/panel370.so: $(P8_OBJ) $(HC_OBJ)
	$(CC) -shared -pthread -Wl,-Bsymbolic -o $@ $^ $(HERC_LIBS) -ldl -lm

$(OUT)/src/panel370.o: src/panel370.c src/bridge.h
	@mkdir -p $(dir $@)
	$(CC) $(HC_CFLAGS) -c -o $@ $<

$(OUT)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(P8_CFLAGS) -c -o $@ $<

clean:
	rm -rf $(OUT)

.PHONY: all clean
