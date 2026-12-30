/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleGlobal.h

    Copyright (c) 2026 Timothy Savannah

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; version 2 of the License only.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program as LICENSE; if not, see <https://www.gnu.org/licenses/>

SPDX-License-Identifier: GPL-2.0-only

    EagleGlobal - Global flags and conditions which affect the entire database.

        This should not be used unless absolutely mandatory.

        Currently used for global rw/readonly toggle and drain interface.

        One handler function may be registered to drain current writers to completion of statement,
            and will hold all write statements in a spin loop until complete. Readers continue unaware.

**********************************************************************************/
#ifndef _EAGLE_GLOBAL_H
#define _EAGLE_GLOBAL_H

#include <stdlib.h>
#include <stdatomic.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>

typedef enum : uint32_t {

    EAGLEDB_GLOBAL_FLAGS_READONLY = 1

} EagleDBGlobal_Flags;

extern _Atomic EagleDBGlobal_Flags GLOBAL_EAGLDB_FLAGS;


typedef typeof(void (void) ) * WRITE_DRAIN_HANDLER_FUNCTION_TYPE;

void eagledb_global_set_drain_handler( WRITE_DRAIN_HANDLER_FUNCTION_TYPE  writeDrainHandlerFunc );

void eagledb_global_set_global_readonly( void );
void eagledb_global_set_global_rw( void );
void eagledb_global_spin_until_writes_allowed( void );

#endif
