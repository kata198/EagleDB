/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree_multi64hash.h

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

    EagleRBTree_multi64hash - Multi64hash implementation of EagleRBTree.

        This does NOT have range support, but it does allow a NULL / 0 key.

        Use this for calculations where you need to sort by multi64hash

**********************************************************************************/
#ifndef _EAGLE_RBTREE_MULTI64HASH_H
#define _EAGLE_RBTREE_MULTI64HASH_H

#include <stdint.h>
#include "eagle_hash.h"


#define USE_SUFFIX _multi64hash
#define number_type Multi64Hashes
#define NO_RANGE_SUPPORT 1


#include "EagleRBTree.template.h"

#undef USE_SUFFIX
#undef number_type
#undef NO_RANGE_SUPPORT

#endif
