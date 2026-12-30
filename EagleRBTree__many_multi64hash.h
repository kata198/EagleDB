/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree__many_multi64hash.h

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
#ifndef _EAGLE_RBTREE__MANY_MULTI64HASH_H
#define _EAGLE_RBTREE__MANY_MULTI64HASH_H

#include <stdint.h>
#include "eagle_hash.h"



#define USE_SUFFIX __many_multi64hash
#define number_type Multi64Hashes_List



#include "EagleRBTree.template.h"

#undef USE_SUFFIX
#undef number_type


#endif
