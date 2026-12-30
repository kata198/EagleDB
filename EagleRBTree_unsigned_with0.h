/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree_unsigned_with0.h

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

    EagleRBTree_unsigned_with0 - Unsigned uint64_t implementation of EagleRBTree,
                                    with the difference that it supports a key of 0.

                                Does not support deleting, but is useful for uint64_t based grouping and calculations

**********************************************************************************/
#ifndef _EAGLE_RBTREE_UNSIGNED_WITH0_H
#define _EAGLE_RBTREE_UNSIGNED_WITH0_H

#include <stdint.h>


#define USE_SUFFIX _unsigned_with0
#define number_type uint64_t

#include "EagleRBTree.template.h"

#undef USE_SUFFIX
#undef number_type

#endif
