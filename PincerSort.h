/********************************************************************************
    Eagle/EagleDB/EagleSQL -- PincerSort.h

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

    PincerSort - A custom sorting algorithm invented by Tim Savannah

        I may make this a standalone project. I wrote this because libc qsort was WAY too slow... especially in the context of what an ORDER BY needs... especially when LIMIT is involved.

        PincerSort efficency is somewhere around O( n log (m) ) where n is number of items and m is the LIMIT.


    The actual comparisons themselves are my design of branchless (except for float, because of time constraints, TODO). Integers, unsigned integers, and strings all use novel forms to calculate which enable
    OOE during sorting, and rapid pattern locking. Everything generally stays within L1, so even the one expensive move operation is instant because the pages don't need to be flushed.


**********************************************************************************/
/*
    Pincer Sort, by Tim Savannah.

    This version is specific to EagleDB, so compiler cna optimize for specific types.

    Generic version also available.

    Performs several times faster than qsort.

    Copyright (c) 2026 All Rights Reserved
*/

#ifndef _PINCER_SORT
#define _PINCER_SORT

#include <stdint.h>
#include <stddef.h>

#include "EagleTypes.h"

#include "EagleSort.h"
#include "EagleSchema.h"



void pincersort_find_topn_rows( EagleTableRecord_Field **fieldData, size_t numRows,
        uint64_t_list sortByFieldIdxs, EagleSchema_Field_Type *sortByFieldTypes, EagleSortBy_Field_List *sortByFieldsList, size_t maxRows, size_t *outNumRows);



#endif
