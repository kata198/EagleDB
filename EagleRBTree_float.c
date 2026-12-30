/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree_float.c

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

    EagleRBTree_float - Implementation of EagleRBTree for the float ( double ) type.

        does not allow 0 key.

    Used for the float index

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "jemalloc_or_slow.h"

#include "EagleDump.h"

#include "EagleTypes.h"

#include "eagle_opt.h"

#include "EagleRBTree_float.h"

// Must redefine these, header undefs them to avoid conflicts

#define USE_SUFFIX _float
#define number_type double
static number_type MIN_NUMBER_TYPE   =   DBL_MIN;
static number_type MAX_NUMBER_TYPE   =   DBL_MAX;


#include "EagleRBTree.template.c"

#undef USE_SUFFIX
#undef number_type

