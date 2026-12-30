/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSearchResult.c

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

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "EagleTypes.h"
#include "EagleSearchResult.h"
#include "EagleAlign.h"

// TODO: Make this expand by moving dataBlocks ptr out of locality if we need to.... join more than 8 tables.
#define DEFAULT_DATABLOCKS_MAX_SIZE 8


_nodebug_inline EagleSearchResult *eagle_search_result_alloc( size_t numRecordIds, size_t numFetchFields)
{
    EagleSearchResult *ret;

    EagleTableRecord_Field **rows;

    //numRecordIds += 1;

    size_t rowsSize  = (numRecordIds * sizeof(EagleTableRecord_Field*));
    size_t rowsItemsSize = ( numFetchFields * numRecordIds * sizeof(EagleTableRecord_Field));

    size_t totalSize = sizeof(EagleSearchResult) + sizeof(void*) + rowsSize + rowsItemsSize + sizeof(char*) * DEFAULT_DATABLOCKS_MAX_SIZE;

    // Allocate a big block for the "rows" to live within this memory locality
    ret = je_calloc(1, totalSize );
//    ret = je_malloc(totalSize );


    // We are going to throw the EagleTableRecord_Field* pointers into the same block, so
    char *blockPtr = (char*)ret->rowsData;

    // first is a ref to self
    void **blockPtrVoid = (void**)blockPtr;

    *blockPtrVoid = ret;
    blockPtr += sizeof(void*);

    rows = ret->rows = (EagleTableRecord_Field**)blockPtr;
    blockPtr += rowsSize;

    ret->numRows = numRecordIds;
    ret->numCols = numFetchFields;

//    memzero64( blockPtr, rowsItemsSize );

    size_t blockSize = sizeof(EagleTableRecord_Field) * numFetchFields;

    ret->dataBlocks = (char**) ( & blockPtr[blockSize * numRecordIds ] );

    // Load up the EagleTableRecord_Field** with pointers to empty spaces within the extended block
    for ( size_t i=0; i < numRecordIds; i++ )
    {
        rows[i] = (EagleTableRecord_Field*) (& blockPtr[i * blockSize ] );
//        memset( blockPtr, 0x0, sizeof(EagleTableRecord_Field) * numFetchFields ); // default to null fields
    }

    ret->maxDataBlocks = DEFAULT_DATABLOCKS_MAX_SIZE;


//    memset(ret->dataBlocks, 0x0, sizeof(bytes_t*) * DEFAULT_DATABLOCKS_MAX_SIZE);
//    blockPtr += sizeof(bytes_t*) * DEFAULT_DATABLOCKS_MAX_SIZE;

    ret->numDataBlocks = 0;

    return ret;

}

_nodebug_inline void eagle_search_result_expand_rows(EagleSearchResult *searchResult, size_t newNumRows)
{
    size_t oldNumRows;
    size_t numCols;
    size_t diffNumRows;


    oldNumRows = searchResult->numRows;
    numCols    = searchResult->numCols;

    diffNumRows = newNumRows - oldNumRows;

    size_t oldRowsSize  = sizeof(EagleTableRecord_Field *) * oldNumRows;
    size_t additionalRowsSize = sizeof(EagleTableRecord_Field *) * diffNumRows;
    size_t additionalRowDataSize = sizeof(EagleTableRecord_Field) * numCols * diffNumRows;


    char *newRowDataBlock;
    size_t blockSize = sizeof(EagleTableRecord_Field) * numCols;

    newRowDataBlock  = eagle_search_result_alloc_datablock(searchResult, additionalRowDataSize);


    EagleTableRecord_Field **newRows;

    if ( searchResult->expandedMaxRows == 0 )
    {
        // Old is inline, just leave it be
        newRows = je_malloc( newNumRows * sizeof(EagleTableRecord_Field *) );
        memcpy(newRows, searchResult->rows, sizeof(EagleTableRecord_Field *) * oldNumRows );

        searchResult->rows = newRows;


    }
    else
    {
        // New is already a separate pointer, realloc the ** pointer. All the data and positions remain valid.
        newRows = je_realloc( searchResult->rows, newNumRows * sizeof(EagleTableRecord_Field *) );
        searchResult->rows = newRows;
    }

    searchResult->expandedMaxRows = newNumRows;

    for ( size_t i = oldNumRows; i < newNumRows; i++ )
    {
        newRows[i] = (EagleTableRecord_Field *) newRowDataBlock;
        newRowDataBlock += blockSize;
    }

}

_nodebug_inline char *eagle_search_result_alloc_datablock(EagleSearchResult *searchResult, size_t sizeRequired)
{
    char *ret;

    // Check if we need to expand
    if ( unlikely(searchResult->numDataBlocks + 1 >= searchResult->maxDataBlocks ) )
    {
        size_t newMaxDataBlocks = searchResult->maxDataBlocks << 1;

        char **newDataBlocks;

        // Expand, and copy, and possibly free old if not default which is locked-in the search result itself
        newDataBlocks = je_malloc( sizeof(char*) * newMaxDataBlocks );

        memcpy(newDataBlocks, searchResult->dataBlocks, sizeof(char*) * searchResult->numDataBlocks);

        if ( searchResult->maxDataBlocks != DEFAULT_DATABLOCKS_MAX_SIZE )
            je_free(searchResult->dataBlocks);

        searchResult->dataBlocks = newDataBlocks;
        searchResult->maxDataBlocks = newMaxDataBlocks;

    }

    ret = searchResult->dataBlocks[ searchResult->numDataBlocks ] = je_malloc(sizeRequired);

    searchResult->numDataBlocks += 1;

    return ret;
}



_nodebug_inline void               eagle_search_result_free(EagleSearchResult *searchResult)
{
    char **dataBlocks = searchResult->dataBlocks;

    for ( size_t i=0; i < searchResult->numDataBlocks; i++ )
        je_free(dataBlocks[i]);

    // Only free if we had to reallocate this onto the heap
    if ( searchResult->maxDataBlocks != DEFAULT_DATABLOCKS_MAX_SIZE )
        je_free(dataBlocks);

    je_free(searchResult);
}

void   eagle_search_result_free_ptr(void *searchResultPtr)
{
    eagle_search_result_free( (EagleSearchResult *) searchResultPtr );
}

void               eagle_search_result_free_rows(EagleTableRecord_Field **rows)
{
    EagleSearchResult *searchResult;

    searchResult = (  (EagleSearchResult**) ( ((char*)rows) - sizeof(void*)) )[0];

    eagle_search_result_free(searchResult);

}

// vim: set ts=4 st=4 sw=4 expandtab
