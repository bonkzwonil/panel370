/* SPDX-License-Identifier: BSD-2-Clause
 * Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
 */
/* pin.c: keep panel370.so mapped after HDL's dlclose().
 *
 * Separate from panel370.c on purpose: with HDL_USE_LIBTOOL, Hercules'
 * hdl.h redefines dlopen()/dlclose()/dlerror() as libltdl macros, which
 * clash with <dlfcn.h>.  This file sees no Hercules header. */
#include <dlfcn.h>
#include <stddef.h>
#include "bridge.h"

int pb_pin_self(void)
{
    Dl_info di;
    if (!dladdr((void *)&pb_pin_self, &di) || !di.dli_fname)
        return 0;
    /* extra reference, never released; NODELETE keeps the code mapped
     * even if the reference count ever reaches zero */
    return dlopen(di.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE) != NULL;
}
