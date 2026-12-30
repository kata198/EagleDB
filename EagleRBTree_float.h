/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree_float.h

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
#ifndef _EAGLE_RBTREE_FLOAT_H
#define _EAGLE_RBTREE_FLOAT_H

#include <stdint.h>
#include <float.h>


#define USE_SUFFIX _float
#define number_type double

#include "EagleRBTree.template.h"

#undef USE_SUFFIX
#undef number_type

#endif
