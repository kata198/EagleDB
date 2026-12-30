/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDump.c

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

    EagleDump - Defines the container type and related for dumps to disk.

        All basic types of Eagle must implement a type_dump and a type_load method which
            work off EagleDumps.

        A set of EagleDumps makes the stored DB, and is also used in reloading etc.

        This is basically just a wrapper around a sized bytes array, but its usage gives it the magic

**********************************************************************************/

#ifndef _EAGLE_DUMP_H
#define _EAGLE_DUMP_H

#include <stddef.h>

typedef struct {
    size_t numBytes;
    char bytes[];
} EagleDumpItem;

#define EAGLEDUMP_OFFSET_BYTES   (offsetof(EagleDumpItem, bytes))


#endif
