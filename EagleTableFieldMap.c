/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleTableFieldMap.c

    Copyright (c) 2026, 2027 Timothy Savannah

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

    EagleTableFieldMap - Abstraction of hashed query components, required fields, associated tables, and fill data.

        Abstracts a lot of the old sequential arrays we had into a still ultra-highly performance form.

        Almost this entire file is optimized away during compilation.

        Used to determine the field fill index on results, what fields are needed for each table, etc. Everything server-side related to query components should use this interface, unless there is a good reason otherwise.

**********************************************************************************/

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

#include "EagleTypes.h"
#include "EagleAlign.h"

#include "EagleQueryComponent.h"
#include "EagleTableFieldMap.h"

#include "jemalloc_or_slow.h"

#include <immintrin.h>
#include <stdbool.h>

#ifdef __AVX2__

// The table map is probably too small for this to be useful, but maybe the field map?
size_t find_uint64_in_aligned_list(uint64_t needle, uint64_t *haystack, size_t numItems , bool *didFind)
{
    uint64_t needleArray[4] = { needle, needle, needle, needle };
    ssize_t matchedIdx = 0;

    __cmp_start:


    // Load 32 bytes of packed integer data
    __m256i vecA = _mm256_loadu_si256((const __m256i *)needleArray);
    __m256i vecB = _mm256_loadu_si256((const __m256i *)haystack);

    // Compare all 32 bytes for equality simultaneously
    // If a byte matches, the output byte is set to 0xFF. If not, 0x00.
    __m256i cmp = _mm256_cmpeq_epi8(vecA, vecB);

    // Move the sign bits of all 32 bytes into a 32-bit integer
    uint32_t mask = (uint32_t)_mm256_movemask_epi8(cmp);

    matchedIdx = (mask & 1) + // +1 for if first bit is set
                 ( (mask & (2 << 9)) >> 9) +
                 ( (mask & (3 << 18)) >> 18 ) +
                 ( (mask & (4 << 27)) >> 27 );

    if ( matchedIdx == 0 )
    {
        numItems  -= 4;

        if ( numItems == 0 )
        {
            *didFind = false;
            return 0;
        }
        goto __cmp_start;
    }

    *didFind = true;
    return matchedIdx - 1;

}
#endif


#if 0
// TODO: Candidate to provide alternate AVX2 impl that searches up to 4 items at a time, match is the mask. Extract with & position
static size_t find_uint64_in_list5(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind)
{
    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystack[idx] == needle )
        {
            *outDidFind = true;
            return idx;
        }
    }

    *outDidFind = false;

    return 0;
}
#endif

static uint32_t find_uint64_in_smalllist5(uint64_t needle, uint64_t *haystack, uint32_t numItems, bool *outDidFind)
{
    for ( uint32_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystack[idx] == needle )
        {
            *outDidFind = true;
            return idx;
        }
    }

    *outDidFind = false;

    return 0;
}

EagleTableFieldMap *eagle_tablefield_map_create( uint32_t numTables )
{
    EagleTableFieldMap *tableFieldMap;

    // Set a higher capacity to lower miss rate. 2.5x might be excessive

    size_t fieldItemsSize = sizeof(EagleTableFieldMap_Item) * numTables;

    size_t fieldMapSize = sizeof(EagleTableFieldMap) + fieldItemsSize;

    tableFieldMap = je_malloc(
            fieldMapSize +               // field map itself
            sizeof(uint64_t) * numTables + // allTableFastHashes
            sizeof(EagleTableFieldMap_Item)
    );

    tableFieldMap->numTables = 0;
    tableFieldMap->totalNumComponents = 0;

    tableFieldMap->allTableFastHashes = (uint64_t*)  ( ((char*)tableFieldMap) + fieldMapSize );

    return tableFieldMap;
}

void eagle_tablefield_map_destroy(EagleTableFieldMap *tableFieldMap)
{
    EagleTableFieldMap_Item *tableFieldLists;

    tableFieldLists = tableFieldMap->tableFieldLists;

    size_t numTables;

    numTables = tableFieldMap->numTables;

    for ( size_t i=0; i < numTables; i++ )
    {
        je_free( tableFieldLists[i].fieldNameFastHashes );
        je_free( tableFieldLists[i].fillTheseFieldIdxs );
        je_free( tableFieldLists[i].aggregateTypes );
    }

    je_free(tableFieldMap); // all other pointers allocated here
}


void eagle_tablefield_map_insert( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType)
{
    uint32_t numTables;

    EagleTableFieldMap_Item *tableFieldLists;

    tableFieldLists = tableFieldMap->tableFieldLists;


    numTables = tableFieldMap->numTables;

    uint32_t matchedIdx = 0;
    bool   foundExistingTable = false;

    if ( likely((numTables > 0 ) ) )
    {
        matchedIdx = find_uint64_in_smalllist5( tableNameFastHash, tableFieldMap->allTableFastHashes, numTables, &foundExistingTable );
    }

    if ( ! foundExistingTable )
    {
        uint32_t maxFields;
        maxFields = 4; // only double, so always a multiple of 32 for AVX index

        tableFieldLists[numTables] = (EagleTableFieldMap_Item) { .tableNameFastHash = tableNameFastHash, .numFields=1, .maxFields=maxFields };
        // Both are part of the same allocation, so expansion can occur if need be
        tableFieldLists[numTables].fieldNameFastHashes = je_calloc( maxFields, sizeof(uint64_t));
        tableFieldLists[numTables].fillTheseFieldIdxs  = je_calloc( maxFields, sizeof(uint32_t)); // Always a multiple of 2, so no need to align to 64-bit
        tableFieldLists[numTables].aggregateTypes      = je_calloc( maxFields, sizeof(EagleQueryComponent_AggregateType) );

        tableFieldLists[numTables].fieldNameFastHashes[0] = fieldNameFastHash;
        tableFieldLists[numTables].fillTheseFieldIdxs[0] = tableFieldMap->totalNumComponents++;
        tableFieldLists[numTables].aggregateTypes[0]     = aggregateType;

        tableFieldMap->allTableFastHashes[numTables] = tableNameFastHash;

        numTables++;

    }
    else
    {
        EagleTableFieldMap_Item *thisItemPtr;

        thisItemPtr = & tableFieldLists[ matchedIdx ];

        uint32_t numFields;

        numFields = thisItemPtr->numFields;

        if ( unlikely(numFields + 1 > thisItemPtr->maxFields ) )
        {
            uint32_t oldMaxFields = thisItemPtr->maxFields;
            uint32_t newMaxFields;

            newMaxFields = thisItemPtr->maxFields << 1;

            thisItemPtr->fieldNameFastHashes = je_realloc( thisItemPtr->fieldNameFastHashes, sizeof(uint64_t) * newMaxFields  );
            thisItemPtr->fillTheseFieldIdxs = je_realloc( thisItemPtr->fillTheseFieldIdxs, sizeof(uint32_t) * newMaxFields );
            thisItemPtr->aggregateTypes = je_realloc( thisItemPtr->aggregateTypes, sizeof(EagleQueryComponent_AggregateType) * newMaxFields );

            memzero64( ((char*)thisItemPtr->fieldNameFastHashes) + sizeof(uint64_t) * oldMaxFields, sizeof(uint64_t) * (newMaxFields - oldMaxFields) );
            memzero64( ((char*)thisItemPtr->fillTheseFieldIdxs) +  sizeof(uint32_t) * oldMaxFields, sizeof(uint32_t) * (newMaxFields - oldMaxFields) ); // max is always a multiple of 2, so this aligns with 64
            memset( ((char*)thisItemPtr->aggregateTypes) +  sizeof(EagleQueryComponent_AggregateType) * oldMaxFields, 0x0, sizeof(EagleQueryComponent_AggregateType) * (newMaxFields - oldMaxFields) );

            thisItemPtr->maxFields = newMaxFields;
        }

        thisItemPtr->fieldNameFastHashes[numFields] = fieldNameFastHash;
        thisItemPtr->fillTheseFieldIdxs[numFields] = tableFieldMap->totalNumComponents++;
        thisItemPtr->aggregateTypes[numFields]     = aggregateType;

        thisItemPtr->numFields++;

    }


    tableFieldMap->numTables = numTables;
}

void eagle_tablefield_map_insert_unique( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType)
{
    uint32_t numTables;

    EagleTableFieldMap_Item *tableFieldLists;

    tableFieldLists = tableFieldMap->tableFieldLists;


    numTables = tableFieldMap->numTables;

    uint32_t matchedIdx = 0;
    bool   foundExistingTable = false;

    if ( likely((numTables > 0 ) ) )
    {
        matchedIdx = find_uint64_in_smalllist5( tableNameFastHash, tableFieldMap->allTableFastHashes, numTables, &foundExistingTable );
    }

    if ( ! foundExistingTable )
    {
        size_t maxFields;
        maxFields = 16; // only double, so always a multiple of 32 for AVX index

        tableFieldLists[numTables] = (EagleTableFieldMap_Item) { .tableNameFastHash = tableNameFastHash, .numFields=1, .maxFields=maxFields };
        // Both are part of the same allocation, so expansion can occur if need be
        tableFieldLists[numTables].fieldNameFastHashes = je_calloc( maxFields,  sizeof(uint64_t) );
        tableFieldLists[numTables].fillTheseFieldIdxs  = je_calloc( maxFields,  sizeof(uint32_t) ); // max is always a multiple of 2, so this aligns
        tableFieldLists[numTables].aggregateTypes      = je_calloc( maxFields,  sizeof(EagleQueryComponent_AggregateType) ); // max is always a multiple of 2, so this aligns

        tableFieldLists[numTables].fieldNameFastHashes[0] = fieldNameFastHash;
        tableFieldLists[numTables].fillTheseFieldIdxs[0] = tableFieldMap->totalNumComponents++;
        tableFieldLists[numTables].aggregateTypes[0] = aggregateType;

        tableFieldMap->allTableFastHashes[numTables] = tableNameFastHash;

        numTables++;

    }
    else
    {
        EagleTableFieldMap_Item *thisItemPtr;

        thisItemPtr = & tableFieldLists[ matchedIdx ];

        bool foundExistingField;

        find_uint64_in_smalllist5( fieldNameFastHash, thisItemPtr->fieldNameFastHashes, thisItemPtr->numFields, &foundExistingField );
        if ( foundExistingField )
            return;


        size_t numFields;

        numFields = thisItemPtr->numFields;

        if ( unlikely(numFields + 1 > thisItemPtr->maxFields ) )
        {
            uint32_t oldMaxFields = thisItemPtr->maxFields;
            uint32_t  newMaxFields;

            newMaxFields = thisItemPtr->maxFields << 1;

            thisItemPtr->fieldNameFastHashes = je_realloc( thisItemPtr->fieldNameFastHashes, sizeof(uint64_t) * newMaxFields );
            thisItemPtr->fillTheseFieldIdxs  = je_realloc( thisItemPtr->fillTheseFieldIdxs, sizeof(uint32_t) * newMaxFields ); // Max is always a multiple of 2 for alignment 32->64
            thisItemPtr->aggregateTypes      = je_realloc( thisItemPtr->aggregateTypes, sizeof(EagleQueryComponent_AggregateType) * newMaxFields ); // Max is always a multiple of 2 for alignment 32->64

            memzero64( & thisItemPtr->fieldNameFastHashes[ oldMaxFields ], sizeof(uint64_t) * (newMaxFields - oldMaxFields) );
            memzero64( & thisItemPtr->fillTheseFieldIdxs[ oldMaxFields ], sizeof(uint32_t) * (newMaxFields - oldMaxFields) );
            memset( ((char*)thisItemPtr->aggregateTypes) +  sizeof(EagleQueryComponent_AggregateType) * oldMaxFields, 0x0, sizeof(EagleQueryComponent_AggregateType) * (newMaxFields - oldMaxFields) );

            thisItemPtr->maxFields = newMaxFields;
        }

        thisItemPtr->fieldNameFastHashes[numFields] = fieldNameFastHash;
        thisItemPtr->fillTheseFieldIdxs[numFields] = tableFieldMap->totalNumComponents++;
        thisItemPtr->aggregateTypes[numFields] = aggregateType;

        thisItemPtr->numFields++;

    }


    tableFieldMap->numTables = numTables;
}


EagleTableFieldMap_Item eagle_tablefield_map_get_all_for_table( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash )
{
    size_t numTables;

    EagleTableFieldMap_Item *tableFieldLists;

    tableFieldLists = tableFieldMap->tableFieldLists;


    numTables = tableFieldMap->numTables;

    uint32_t matchedIdx;
    bool   foundExistingTable;

    // Assume this is always true
    matchedIdx = find_uint64_in_smalllist5( tableNameFastHash, tableFieldMap->allTableFastHashes, numTables, &foundExistingTable );

    if ( likely( foundExistingTable ) )
        return tableFieldLists[ matchedIdx ];
    else
        // Should never happen, but if a bad query does occur we fall back to a null item
        return (EagleTableFieldMap_Item) { .tableNameFastHash = tableNameFastHash, .fieldNameFastHashes=NULL, .fillTheseFieldIdxs=NULL, .numFields=0, .maxFields=0 };
}


void      eagle_tablefield_map_union_unique( EagleTableFieldMap *destMap, EagleTableFieldMap *sourceMap )
{
    uint32_t numSourceTables;

    EagleTableFieldMap_Item *tableFieldLists;

    tableFieldLists = sourceMap->tableFieldLists;


    numSourceTables = sourceMap->numTables;

    for ( uint32_t tableNum=0; tableNum < numSourceTables; tableNum++ )
    {
        EagleTableFieldMap_Item tableItem;

        tableItem = tableFieldLists[ tableNum ];

        uint64_t tableNameFastHash;
        uint64_t *fieldNameFastHashes;
        EagleQueryComponent_AggregateType *aggregateTypes;

        uint32_t numFields;

        tableNameFastHash  = tableItem.tableNameFastHash;
        fieldNameFastHashes  = tableItem.fieldNameFastHashes;

        aggregateTypes = tableItem.aggregateTypes;

        numFields  = tableItem.numFields;

        for ( uint32_t fieldNum=0; fieldNum < numFields; fieldNum++ )
        {
            eagle_tablefield_map_insert_unique( destMap, tableNameFastHash, fieldNameFastHashes[fieldNum], aggregateTypes[fieldNum] );
        }

    }
}

uint32_t eagle_tablefield_map_find_field_fill_idx( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, bool *outFoundIt )
{
    EagleTableFieldMap_Item tableItem;

    tableItem = eagle_tablefield_map_get_all_for_table( tableFieldMap, tableNameFastHash );

    return eagle_tablefield_map_item_find_field_fill_idx ( tableItem, fieldNameFastHash, outFoundIt );

}

uint32_t eagle_tablefield_map_find_field_fill_idx_with_aggregatetype( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType, bool *outFoundIt )
{
    EagleTableFieldMap_Item tableItem;

    tableItem = eagle_tablefield_map_get_all_for_table( tableFieldMap, tableNameFastHash );

    return eagle_tablefield_map_item_find_field_fill_idx_with_aggregatetype ( tableItem, fieldNameFastHash, aggregateType, outFoundIt );

}

uint32_t eagle_tablefield_map_item_find_field_fill_idx( EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash, bool *outFoundIt )
{
    uint32_t fieldFillIdx;

    //fieldFillIdx = find_uint64_in_aligned_list( fieldNameFastHash, tableFieldMapItem.fieldNameFastHashes, tableFieldMapItem.maxFields, outFoundIt );
    fieldFillIdx = find_uint64_in_smalllist5 ( fieldNameFastHash, tableFieldMapItem.fieldNameFastHashes, tableFieldMapItem.numFields, outFoundIt );

    return tableFieldMapItem.fillTheseFieldIdxs[ fieldFillIdx ];

}

uint32_t eagle_tablefield_map_item_find_field_fill_idx_with_aggregatetype( EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType, bool *outFoundIt )
{
    uint32_t fieldFillIdx;


    uint32_t nextStartIdx = 0;

    while ( nextStartIdx < tableFieldMapItem.numFields )
    {
    //fieldFillIdx = find_uint64_in_aligned_list( fieldNameFastHash, tableFieldMapItem.fieldNameFastHashes, tableFieldMapItem.maxFields, outFoundIt );
        fieldFillIdx = find_uint64_in_smalllist5 ( fieldNameFastHash, & tableFieldMapItem.fieldNameFastHashes[nextStartIdx], tableFieldMapItem.numFields - nextStartIdx, outFoundIt );

        if ( ! *outFoundIt )
            return 0;

        uint32_t realIdx;

        realIdx = fieldFillIdx + nextStartIdx;

        if ( likely(tableFieldMapItem.aggregateTypes[ realIdx ] == aggregateType ) )
        {
            //*outFoundIt = true; // already set
            return tableFieldMapItem.fillTheseFieldIdxs[ realIdx ];
        }

        // We matched a field, but failed to match on the aggregate type... keep searching...
        nextStartIdx += fieldFillIdx + 1;

    }

    // No match on both field name hash and aggregateType
    *outFoundIt = false;
    return 0;

}


// vim: set ts=4 sw=4 st=4 expandtab :
