/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree__many_multi64hash.c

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

    EagleRBTree__many_multi64hash - Implementation of EagleRBTree with many multi64hashes.

        Not used by anything that made the cut, but could be used for sorting by multiple fields etc

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jemalloc_or_slow.h"

#include "eagle_hash.h"

#include "EagleDump.h"

#include "EagleTypes.h"

#include "eagle_opt.h"

#include "EagleRBTree__many_multi64hash.h"

// Must redefine these, header undefs them to avoid conflicts

#define USE_SUFFIX __many_multi64hash
#define number_type Multi64Hashes_List

#define NO_RANGE_SUPPORT 1
#define EAGLE_RBTREE_ALLOW_ZERO 1

// This is just for the compiler, they are used in range checks for _lt and _gt ops which are not available for Multi64Hashes
//static number_type MIN_NUMBER_TYPE   =   (Multi64Hashes) { .fastHash=0, .xxHash={ .low64=0, .high64=0 }, .sourceSize=0 };
//static number_type MAX_NUMBER_TYPE   =   (Multi64Hashes) { .fastHash=UINT64_MAX, .xxHash={ .low64=UINT64_MAX, .high64=UINT64_MAX }, .sourceSize=UINT64_MAX };

#define TCMP_MULTI64HASHES_LISTS(_a, _b)   ( memcmp( (_a).hashes, (_b).hashes, sizeof(Multi64Hashes) * (_a).numHashes ) )

  #define TCMP_LT(_a, _b)    ( TCMP_MULTI64HASHES_LISTS((_a), (_b)) < 0 )
  #define TCMP_LTE(_a, _b)   ( TCMP_MULTI64HASHES_LISTS((_a), (_b)) <= 0 )
  #define TCMP_GT(_a, _b)    ( TCMP_MULTI64HASHES_LISTS((_a), (_b)) > 0 )
  #define TCMP_GTE(_a, _b)   ( TCMP_MULTI64HASHES_LISTS((_a), (_b)) >= 0 )
  #define TCMP_EQ(_a, _b)    ( TCMP_MULTI64HASHES_LISTS((_a), (_b)) == 0 )

#include "EagleRBTree.template.c"

#undef USE_SUFFIX
#undef number_type

