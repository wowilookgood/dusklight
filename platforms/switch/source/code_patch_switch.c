/* Writing to the game's own code on Switch 2 (kaiHEN).
 *
 * This file is part of Funchook and is therefore GPL-2.0, with funchook's
 * linking exception (see funchook_os_switch.c). It is the Switch counterpart of
 * src/dusk/mods/loader/code_patch_macos.cpp.
 *
 * The permission of the game's code never changes. kaihenWriteCode asks RO to
 * write the bytes and to publish them to every core's instruction fetch, so no
 * second mapping and no cache work is needed here. With CheckExpected it writes
 * only if the bytes are what the caller expects (mismatch: 0x35c, nothing
 * written), which is the check funchook wants before it replaces a function's
 * first instructions.
 */
#include <string.h>

#include <switch.h>

#include "funchook_internal.h"
#include "hen_kaihen.h"

/* Room for the instructions funchook writes over an arm64 entry, with margin. */
#define MAX_PATCH_SIZE 64

/* Returns 0 on success, or a Horizon Result, or -1 for a bad argument. */
int commit_code_patch(void *target, const void *expected, const void *replacement, size_t size)
{
    if (target == NULL || expected == NULL || replacement == NULL || size == 0 ||
        size > MAX_PATCH_SIZE) {
        return -1;
    }
    if (!hen_kaihen_ready()) {
        return -2;
    }
    return (int)hen_write_code(target, expected, replacement, size);
}

/*
 * Funchook is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 2 of the License, or (at your option)
 * any later version, with the linking exception stated in
 * platforms/switch/source/funchook_os_switch.c.
 */
