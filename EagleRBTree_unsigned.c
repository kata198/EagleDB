/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree_unsigned.c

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

    EagleRBTree_unsigned - Unsigned uint64_t implementation of EagleRBTree

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jemalloc_or_slow.h"

#include "EagleDump.h"

#include "EagleTypes.h"

#include "eagle_opt.h"

#include "EagleRBTree_unsigned.h"

// Must redefine these, header undefs them to avoid conflicts

#define USE_SUFFIX _unsigned
#define number_type uint64_t

static number_type MIN_NUMBER_TYPE   =   0;
static number_type MAX_NUMBER_TYPE   =   UINT64_MAX;


#include "EagleRBTree.template.c"

#undef USE_SUFFIX
#undef number_type

