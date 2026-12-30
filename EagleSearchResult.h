/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSearchResult.h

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

    EagleSearchResult - The specialized container wrapping a search result. Describes what is in the result.

        Holds all the field data pointers in linear blocks of memory, very predictable, very OOE friendly.

        Associates all data within the search results to this object... search results can be extended and add onto the known blocks, which are all freed at once.
        So multiple tables can group their data in memory from multiple EagleTable function calls.

    Is fixed-sized. Has reallocation/expansion code, but isn't used.

**********************************************************************************/
#ifndef _EAGLE_SEARCH_RESULT
#define _EAGLE_SEARCH_RESULT

#include <stdlib.h>
#include <stdint.h>

#include "EagleTypes.h"

typedef struct {
    EagleTableRecord_Field **rows;
    size_t numRows;
    size_t numCols;

    char     **dataBlocks;
    size_t    numDataBlocks;
    size_t    maxDataBlocks;

    size_t    expandedMaxRows;

    //size_t    hasExpanded;

    char rowsData[]; // The #rows member is expanded within the same page, here

} EagleSearchResult;

EagleSearchResult *eagle_search_result_alloc( size_t numRecordIds, size_t numFetchFields);
void eagle_search_result_expand_rows(EagleSearchResult *searchResult, size_t newNumRows);

char *eagle_search_result_alloc_datablock(EagleSearchResult *searchResult, size_t sizeRequired);

void               eagle_search_result_free(EagleSearchResult *searchResult);
void               eagle_search_result_free_ptr(void *searchResultPtr);

void               eagle_search_result_free_rows(EagleTableRecord_Field **rows);


#endif
