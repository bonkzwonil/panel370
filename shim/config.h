/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
 */
/* panel370: minimal stand-in for the autosetup config.h of pidp8i */
#define HAVE_TIME_H 1
#define HAVE_CLOCK_NANOSLEEP 1
#define HAVE_SCHED_YIELD 1
#define HAVE_SIGHANDLER_T 1
#include <sched.h>
