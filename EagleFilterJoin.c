/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleFilterJoin.c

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

    EagleFilterJoin - The core of the join process. While EagleDB processes everything from
                        the client into usable forms and gathers the common data,
                        EagleFilterJoin provides the means to query and associate between
                          multiple tables within the same query.

                        This file does reimplement several parts of the EagleDB filtering process,
                          but both have reasons to continue to co-exist.

                        Single-table work is REALLY good in Eagle, getting results sometimes of 8x performance of other database competitors.

                        Join-table work is "good enough" for release, but not in its final form, and doesn't expecifically match my intended designs in all cases.
                        But I ran out of time for version 1. TODO: Revisit this and optimize.

                        It does perform much faster than sqlite3, and faster than postgres in some cases, but slower than postgres in other cases.


                Joins occur in stages, as defined in the statement.
                An inner WHERE pass over all global filters for each table in sequence.
                Then, the associative joins are performed in the same bottom-up order.

                Association support may be within the index itself (EagleRBTree).

                Is on a mutual level with EagleDB, they both call each-others functions.


**********************************************************************************/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "EagleFilter.h"
#include "EagleQueryComponent.h"
#include "EagleTableFieldMap.h"

#include "EagleTypes.h"

#include "HashMap.h"
#include "EagleTable.h"
#include "EagleDB.h"

#include "EagleSet.h"

#include "EaglePrint.h"

#include "EagleRBTree_unsigned_with0.h"
#include "EagleRBTree_multi64hash.h"

#include "EagleFilterJoin.h"

#include "EagleDelayedFree.h"

#include "eagle_time.h"

//#define DO_ASSOCIATION_TIMING 1

// Set this to always skip indexed-based ON associations and fallback to manual scan.
//    Probably some tuning for this based on row count is appropriate, to select which method
//    It's really almost as fast on huge scans, and probably a lot faster on small scans.
//#define FORCE_NOINDEX_ASSOCIATIVE

#ifndef DO_ASSOCIATION_TIMING
  #undef get_time_ms
  #define get_time_ms(_x)
#endif

//#define DEBUG_FILTER_JOIN


#ifdef DEBUG_FILTER_JOIN
static void print_uint64_list(uint64_t *lst, size_t lstSize)
{
    for ( size_t i=0; i < lstSize; i++ )
    {
        fprintf(stderr, "%lu , ", lst[i]);
    }
    fprintf(stderr, "\b\b  \n");
}
#else
    #define print_uint64_list(_a, _b)
#endif

#ifdef DEBUG_FILTER_JOIN
  #define debug_printf(...)        fprintf(stderr, __VA_ARGS__)
#else
  #define debug_printf(...)        ((void)0)
#endif

static record_id_t *_eagle_filter_join_evaluate_record_ids_comparison(EagleTable *table, uint64_t thisTableNameFastHash,
                                    uint64_t *tableAliasFastHashes,
                                    uint32_t stageNum, EagleJoin_JoinType stageJoinType,
                                    EagleSearchResult **prevStageTableData, EagleTableFieldMap_Item *stageTableMapItems,
                                    EagleFilter_Comparison comparison,
                                    bool makeValuesUnique, bool onlyUsePrevData,
                                    const record_id_t *leftRecordIds, size_t numLeftRecordIds,
                                    record_id_t_list *allRecordIds, size_t *outNumIds, bool *didJoin);

static EagleSearchResult * _eagle_filter_join_get_prevdata( EagleTable *table, record_id_t_list *thisTableRecordIds, EagleTableFieldMap_Item thisTablesFieldsInStage );
static EagleFilter_Comparison * eagle_filter_join_find_first_join_comparison( EagleFilter *filter, uint64_t thisTableNameFastHash );
static Multi64Hashes *_eagle_filter_collect_field_hashes_from_results( EagleSearchResult *searchResult, EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash );

size_t find_uint64_in_list7(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind)
{
    bool didFind = false;

    size_t retIdx = 0;

    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystack[idx] == needle)
        {
            didFind = true;
            retIdx = idx;
            break;
        }
    }

    *outDidFind = didFind;

    return retIdx;
}

size_t find_uint64_in_u64list2(uint64_t needle, uint64_t_list haystack, bool *outDidFind)
{
    bool didFind = false;

    size_t retIdx = 0;

    size_t numItems = U64_LIST_SIZE(haystack);

    uint64_t *haystackItems = U64_LIST_ALL(haystack);

    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystackItems[idx] == needle )
        {
            didFind = true;
            retIdx = idx;
            break;
        }
    }

    *outDidFind = didFind;

    return retIdx;
}


void eagle_filter_join_records_association_rebuild_ensure_present(record_ids_association_info *recordIdsAssociationInfo, const uint64_t *haystackNumbers, size_t numHaystackNumbers)
{
    size_t numResults = 0;

    bool hasZero = 0;

    hasZero = ( recordIdsAssociationInfo->recordIdsSize == 0) | (numHaystackNumbers == 0);

    if ( hasZero )
    {

        // TODO: Free some things? Return some indiciation?

       // *outNumResults = 0;
        return;
    }

    record_id_t *destNumbers;

    uint64_t *sourceNumbers;
    size_t    numSourceNumbers;

    sourceNumbers = recordIdsAssociationInfo->recordIds;
    numSourceNumbers = recordIdsAssociationInfo->recordIdsSize;

    destNumbers = je_malloc( sizeof(record_id_t) * numSourceNumbers); // Should be safe to do inline

    record_id_t **assocValueIdxToMatchedIds;
    size_t       numAssociatedValues;
    size_t       *numMatchedIdsByValueIdx;



    assocValueIdxToMatchedIds = recordIdsAssociationInfo->assocValueIdxToMatchedIds;
    numAssociatedValues = recordIdsAssociationInfo->numAssociatedValues;

    numMatchedIdsByValueIdx = recordIdsAssociationInfo->numMatchedIdsByValueIdx;


/*    record_id_t **newAssocValueIdxToMatchedIds;
    size_t       *newNumMatchedIdsByValueIdx;

    newAssocValueIdxToMatchedIds = je_malloc( sizeof(record_id_t *) * numAssociatedValues );
    newNumMatchedIdsByValueIdx   = je_malloc( sizeof(size_t) * numAssociatedValues );
*/

    EagleSet_PositiveUnique64Map *eagleSet = eagleset_positiveunique64_map_create(haystackNumbers, numHaystackNumbers);

    uint64_t *numberBuckets = eagleSet->numberBuckets;

    size_t mask;
    size_t slotIndex;

    // Power of 2 mask, set all bits lower so we can wrap without mod %
    mask = eagleSet->numNumberBuckets - 1;


    size_t destIdx = 0;


    for ( size_t sourceAssociatedValueIdx = 0; sourceAssociatedValueIdx < numAssociatedValues; sourceAssociatedValueIdx++ )
    {
        record_id_t *sourceAssociatedIds;
        size_t      numSourceAssociatedIds;

        sourceAssociatedIds = assocValueIdxToMatchedIds[ sourceAssociatedValueIdx ];

        numSourceAssociatedIds = numMatchedIdsByValueIdx[ sourceAssociatedValueIdx ];

        record_id_t *newAssociatedIdsStartPtr = NULL;
        size_t numDestAssociatedIds = 0;

        if ( sourceAssociatedIds != NULL && numSourceAssociatedIds != 0 )
        {


            for ( size_t sourceAssociatedIdIdx = 0; sourceAssociatedIdIdx < numSourceAssociatedIds; sourceAssociatedIdIdx++ )
            {
                uint64_t thisNumber = sourceAssociatedIds[ sourceAssociatedIdIdx ];
                bool foundIt = false;

                if ( unlikely(thisNumber == 0 )) // skip 0
                {
                    continue;
                }

                slotIndex = thisNumber & mask;

                // Check that bucket is filled, and progress until not filled or match
                while( numberBuckets[slotIndex] != 0  )
                {
                    if ( likely(numberBuckets[slotIndex] == thisNumber ) )
                    {
                        // Found our match
                        foundIt = true;
                        break;
                    }
                    // collision, keep moving
                    slotIndex = (slotIndex + 1 ) & mask;
                }

                if ( likely(foundIt) )
                {

                    //printf("destIdx is %lu size is %lu\n", destIdx, numSourceNumbers );
                    destNumbers[ destIdx ] = thisNumber;

                    if ( newAssociatedIdsStartPtr == NULL ) // Mark the start if we are the first matched id
                    {
                        newAssociatedIdsStartPtr = & destNumbers[ destIdx ];
                    }

                    numDestAssociatedIds += 1;
                    destIdx++;
                }


            } // end for each previously associated id in this value set

        } // End if we have any associations at this level

        assocValueIdxToMatchedIds[ sourceAssociatedValueIdx ] = newAssociatedIdsStartPtr;
        numMatchedIdsByValueIdx[ sourceAssociatedValueIdx ] = numDestAssociatedIds;


    } // end for each source value idx


    eagleset_positiveunique64_map_destroy(eagleSet);

    size_t newNumMatchedRecords;

    newNumMatchedRecords = destIdx;

    if ( newNumMatchedRecords == 0 )
    {
        // TODO: What to do here? same problem as above
        debug_printf("Associated 0 new records after association rebuild. Originally had %lu records.\n", numSourceNumbers);
        return;
    }

//    record_ids_association_info_free( *recordIdsAssociationInfo );

//    *recordIdsAssociationInfo = record_ids_association_info_create( destNumbers, newNumMatchedRecords, numAssociatedValues,
//        newAssocValueIdxToMatchedIds, newAssocMatchedIdIdxToValueIdx, newNumMatchedIdsByValueIdx );

    // NOTE: We cannot realloc because of the pointer math above.. it will just have to be larger until I think of something
    //recordIdsAssociationInfo->recordIds = je_realloc( recordIdsAssociationInfo->recordIds, sizeof(record_id_t) * (newNumMatchedRecords + 1 ) );
//    recordIdsAssociationInfo->recordIdsSize = newNumMatchedRecords;


//    *outNumResults = numResults;
    recordIdsAssociationInfo->recordIds = destNumbers;
    recordIdsAssociationInfo->recordIdsSize = newNumMatchedRecords;

    je_free(sourceNumbers);

}

static EagleSet_PositiveUnique64_AddlDataMap *eagle_filter_join_build_old_id_to_index_set(record_id_t_list recordIds)
{
    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely(numRecordIds == 0 ) )
        return NULL;

    EagleSet_PositiveUnique64_AddlDataMap *ret;

    size_t oldIndexes[ numRecordIds ];

    for ( size_t i=0; i < numRecordIds; i++ )
    {
        oldIndexes[i] = i;
    }

    ret = eagleset_positiveunique64_addldata_map_create( RECORD_ID_LIST_ALL( recordIds ), numRecordIds, oldIndexes );

    return ret;
}

static EagleSearchResult *_eagle_filter_join_create_subset_searchresult(EagleSearchResult *oldResult, record_id_t_list newRecordIds, EagleSet_PositiveUnique64_AddlDataMap *oldIdToIndexSet)
{
    size_t numNewRecordIds;
    size_t numCols;

    numNewRecordIds = RECORD_ID_LIST_SIZE(newRecordIds);
    numCols = oldResult->numCols;

    EagleSearchResult *newResult;

    newResult = eagle_search_result_alloc( numNewRecordIds, numCols );

    newResult->numRows = numNewRecordIds;

    EagleTableRecord_Field **oldRows;
    EagleTableRecord_Field **newRows;

    oldRows = oldResult->rows;
    newRows = newResult->rows;

    uint64_t *newIndexesToOldIndexes;

    newIndexesToOldIndexes = eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers( oldIdToIndexSet, RECORD_ID_LIST_ALL( newRecordIds ), numNewRecordIds );

    size_t numRowsCopied;

    numRowsCopied = 0;

    for ( size_t i=0; i < numNewRecordIds; i++ )
    {
        record_id_t thisRecordId;

        thisRecordId = RECORD_ID_LIST_ITEM(newRecordIds, i);

        uint64_t oldIdx;

        oldIdx = newIndexesToOldIndexes[ i ];

        if ( unlikely(oldIdx) == EAGLESET_NO_RESULT_SENTINAL )
        {
            debug_printf("GOT NO RESULT SENTINAL\n");
            continue;
        }

        // We could also just not free the original list and use pointers, but we might lose performance
        memcpy(newRows[ numRowsCopied ], oldRows[oldIdx], sizeof(EagleTableRecord_Field) * numCols );
        numRowsCopied++;
    }

    newResult->numRows = numRowsCopied;

    je_free( newIndexesToOldIndexes );

    return newResult;
}

void eagle_filter_join_records_association_rebuild_reindex_foreign(record_ids_association_info *recordIdsAssociationInfo, record_id_t_list currentForeignIds, record_id_t_list newForeignIds, EagleSet_PositiveUnique64_AddlDataMap *oldIdToIndexSet )
{
    size_t numResults = 0;

    bool hasZero = 0;

    size_t numCurrentForeignIds;
    size_t numNewForeignIds;

    numCurrentForeignIds = RECORD_ID_LIST_SIZE(currentForeignIds);
    numNewForeignIds     = RECORD_ID_LIST_SIZE(newForeignIds);

    hasZero = ( numCurrentForeignIds == 0) | ( numNewForeignIds == 0);

    if ( hasZero )
    {

        // TODO: Free some things? Return some indiciation?

       // *outNumResults = 0;
        return;
    }

    uint64_t *sourceNumbers;
    size_t    numSourceNumbers;

    sourceNumbers = recordIdsAssociationInfo->recordIds;
    numSourceNumbers = recordIdsAssociationInfo->recordIdsSize;

    record_id_t **assocValueIdxToMatchedIds;
    size_t       numAssociatedValues;
    size_t       *numMatchedIdsByValueIdx;

    record_id_t **newAssocValueIdxToMatchedIds;
    size_t       *newNumMatchedIdsByValueIdx;


    assocValueIdxToMatchedIds = recordIdsAssociationInfo->assocValueIdxToMatchedIds;
    numAssociatedValues = recordIdsAssociationInfo->numAssociatedValues;

    numMatchedIdsByValueIdx = recordIdsAssociationInfo->numMatchedIdsByValueIdx;

    newAssocValueIdxToMatchedIds = je_calloc( sizeof( record_id_t *), numNewForeignIds);
    newNumMatchedIdsByValueIdx   = je_calloc( sizeof( size_t), numNewForeignIds );

    bool createdOldIdToIndexSet = false;

    if ( oldIdToIndexSet == NULL )
    {
        oldIdToIndexSet = eagle_filter_join_build_old_id_to_index_set( currentForeignIds );

        createdOldIdToIndexSet = true;

    }

    uint64_t *newIndexesToOldIndexes;

    newIndexesToOldIndexes = eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers( oldIdToIndexSet, RECORD_ID_LIST_ALL( newForeignIds ), numNewForeignIds );

    for ( size_t newIdx=0; newIdx < numNewForeignIds; newIdx++ )
    {
        uint64_t    oldIdx;

        oldIdx = newIndexesToOldIndexes[ newIdx ];

        if ( unlikely( oldIdx == EAGLESET_NO_RESULT_SENTINAL ) )
        {
            debug_printf("Got no result for record id %lu\n", RECORD_ID_LIST_ITEM( newForeignIds, newIdx) );
            continue;
        }
        else
        {
            debug_printf("Mapped record id %lu from index %lu -> %lu\n", RECORD_ID_LIST_ITEM(newForeignIds, newIdx), oldIdx, newIdx );
        }

        newAssocValueIdxToMatchedIds[ newIdx ] = assocValueIdxToMatchedIds[ oldIdx ];
        newNumMatchedIdsByValueIdx[ newIdx ] = numMatchedIdsByValueIdx[ oldIdx ];

        // Do we need to strip any old ids from here?

    }

    je_free(assocValueIdxToMatchedIds);
    je_free(numMatchedIdsByValueIdx);
    je_free(newIndexesToOldIndexes);

    recordIdsAssociationInfo->assocValueIdxToMatchedIds = newAssocValueIdxToMatchedIds;
    recordIdsAssociationInfo->numMatchedIdsByValueIdx   = newNumMatchedIdsByValueIdx;

    if ( createdOldIdToIndexSet )
        eagleset_positiveunique64_addldata_map_destroy( oldIdToIndexSet );

}


EagleFilterJoin_ProcessData eagle_filter_join_process_data_create(EagleDB *eagleDB, EagleTable **tables,
            uint64_t *allTableFastHashes, uint64_t *tableAliasFastHashes, EagleFilter **stageFilters, EagleJoin_List joins,
            EagleTableFieldMap **filterTableFieldMapsWhere,
            EagleTableFieldMap **filterTableFieldMapsJoinOn,
            uint32_t           *numWhereFilterFieldsByStage,
            uint32_t           **numJoinOnFilterFieldsByStage,
            uint32_t           numTables,
            EagleFilterJoin_ProcessData_ExtraStack *extraStack
)
{
    EagleFilterJoin_ProcessData ret;

    ret = (EagleFilterJoin_ProcessData) { .eagleDB = eagleDB, .tables = tables,
                                            .allTableFastHashes = allTableFastHashes,
                                            .tableAliasFastHashes = tableAliasFastHashes,
                                            .filterTableFieldMapsWhere = filterTableFieldMapsWhere,
                                            .filterTableFieldMapsJoinOn = filterTableFieldMapsJoinOn,
                                            .numJoinOnFilterFieldsByStage = numJoinOnFilterFieldsByStage,
                                            .numWhereFilterFieldsByStage = numWhereFilterFieldsByStage
    };

    char *curExtraStackPtr;

    curExtraStackPtr = extraStack;

    ret.prevRecordIdsByTable = NULL;

    ret.stageFilters = stageFilters;

    ret.joinOnFilters = (EagleFilter **) curExtraStackPtr;
    curExtraStackPtr += sizeof(EagleFilter *) * numTables;

    ret.joinTypes = (EagleJoin_JoinType *) curExtraStackPtr;
    curExtraStackPtr += sizeof(size_t) * numTables;

    ret.prevStageTableData = (EagleSearchResult **) curExtraStackPtr;
    curExtraStackPtr += sizeof(EagleSearchResult*) * numTables;

    ret.prevJoinOnTableData = (EagleSearchResult **) curExtraStackPtr;
    curExtraStackPtr += sizeof(EagleSearchResult*) * numTables;


    ret.joinOnAssociativeComparisons = (EagleFilter_Comparison **) curExtraStackPtr;
    curExtraStackPtr += sizeof(EagleFilter_Comparison *) * numTables;

    ret.foreignTableIdxsByStage = (uint32_t *) curExtraStackPtr;
    curExtraStackPtr += sizeof( size_t) * numTables;

    ret.foreignAssociativeFieldsByStage = (EagleQueryComponent_Field_Hashed *) curExtraStackPtr;
    curExtraStackPtr += sizeof(EagleQueryComponent_Field_Hashed ) * numTables;

    ret.tertiaryJoinOnRequiredIdsByStage = (_EagleFilterJoin_TertiaryJoinOnRequiredIds_List *) curExtraStackPtr;
    //curExtraStackPtr += sizeof(_EagleFilterJoin_TertiaryJoinOnRequiredIds_List) * numTables;


    memset(ret.tertiaryJoinOnRequiredIdsByStage, 0x0, sizeof(_EagleFilterJoin_TertiaryJoinOnRequiredIds_List) * numTables); // TODO: this memset shouldn't be needed, already zeroed


    ret.numTables = numTables;

    ret.joinOnFilters[0] = NULL;

    for ( uint32_t joinNum=0; joinNum < numTables - 1; joinNum++ )
    {
        EagleJoin *thisJoinPtr;

        thisJoinPtr = & EAGLE_JOIN_LIST_ITEM( joins, joinNum );


        ret.joinTypes[joinNum] = thisJoinPtr->joinType;
        ret.joinOnFilters[joinNum + 1] = & thisJoinPtr->joinFilter;
    }

    EagleFilter_Comparison ** joinOnAssociativeComparisons;

    joinOnAssociativeComparisons = ret.joinOnAssociativeComparisons;

    joinOnAssociativeComparisons[0] = NULL;

    EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage = ret.foreignAssociativeFieldsByStage;
    uint32_t *foreignTableIdxsByStage = ret.foreignTableIdxsByStage;

    for ( uint32_t tableNum=1; tableNum < numTables; tableNum++ )
    {
        EagleFilter *thisJoinOnFilter;
        EagleFilter_Comparison *thisAssociativeComparison;
        uint64_t joinFieldFastHash;
        uint64_t foreignFieldFastHash;
        uint64_t foreignTableNameFastHash;

        uint32_t foreignTableIdx;

        EagleQueryComponent_Field_Hashed foreignField;

        thisJoinOnFilter = ret.joinOnFilters[ tableNum ];

        thisAssociativeComparison = eagle_filter_join_find_first_join_comparison( thisJoinOnFilter, tableAliasFastHashes[tableNum] );

        joinOnAssociativeComparisons[ tableNum ] = thisAssociativeComparison;

        if ( thisAssociativeComparison->leftSide.asFieldHashed.tableNameFastHash == tableAliasFastHashes[tableNum])
        {
            joinFieldFastHash = thisAssociativeComparison->leftSide.asFieldHashed.fieldNameFastHash;

            foreignField = thisAssociativeComparison->rightSide.asFieldHashed;
        }
        else
        {
            joinFieldFastHash = thisAssociativeComparison->rightSide.asFieldHashed.fieldNameFastHash;
            foreignField = thisAssociativeComparison->leftSide.asFieldHashed;

        }

        foreignAssociativeFieldsByStage[ tableNum ] = foreignField;

        foreignFieldFastHash = foreignField.fieldNameFastHash;
        foreignTableNameFastHash = foreignField.tableNameFastHash;

        bool foundForeignTable;
        foreignTableIdx = find_uint64_in_list7( foreignTableNameFastHash, tableAliasFastHashes, numTables, & foundForeignTable );

        if ( ! foundForeignTable )
        {
            #ifdef DEBUG_FILTER_JOIN
              fprintf(stderr, "Failed to find foreign table. should never happen.\n");
            #endif
        }

        foreignTableIdxsByStage[ tableNum ] = (uint32_t) foreignTableIdx;
    }

    return ret;
}

void eagle_filter_join_process_data_destroy(EagleFilterJoin_ProcessData *joinProcessData)
{

    EagleSearchResult ** prevStageTableData;
    EagleSearchResult ** prevJoinOnTableData;
    record_id_t_list    *prevRecordIdsByTable;

    // TODO: Free the record ids as well?

    prevStageTableData = joinProcessData->prevStageTableData;
    prevJoinOnTableData = joinProcessData->prevJoinOnTableData;
    prevRecordIdsByTable = joinProcessData->prevRecordIdsByTable;

    bool hasPrevStageTableData = !!( prevStageTableData );
    bool hasPrevJoinOnTableData = !!( prevJoinOnTableData );
    bool hasPrevRecordIdsByTable = !!(prevRecordIdsByTable);

    Eagle_DelayedFree_Queue *delayedFreeQueue;
    delayedFreeQueue = joinProcessData->eagleDB->delayedFreeQueue;

    for ( uint32_t i=0; i < joinProcessData->numTables; i++ )
    {
        if ( hasPrevStageTableData && prevStageTableData[i] )
            eagle_search_result_free( prevStageTableData[i] );

        if ( hasPrevJoinOnTableData && i > 0 && prevJoinOnTableData[i] )
            eagle_search_result_free( prevJoinOnTableData[i] );

        if ( hasPrevRecordIdsByTable )   // TODO: Currently in conflict with the join on ids which are freed with the association.. need to fix for early fail path to free
            record_id_t_list_free( prevRecordIdsByTable[i] );

    }

    je_free(prevRecordIdsByTable);

}


static hashed_sized_ptr_t *_eagle_filter_collect_field_data_from_results( EagleSearchResult *searchResult, EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash )
{
    hashed_sized_ptr_t *ret;

    size_t numRows;

    if ( ! searchResult )
    {
        debug_printf("searchResult is NULL!\n");
        return NULL;
    }

    numRows = searchResult->numRows;
    //fprintf(stderr, "numRows is %lu\n", numRows);

    uint32_t numFields;

    numFields = tableFieldMapItem.numFields;

    bool foundIt = false;
    uint32_t matchedFillIdx;

    for ( uint32_t i=0; i < numFields; i++ )
    {
        if ( tableFieldMapItem.fieldNameFastHashes[i] == fieldNameFastHash )
        {
            matchedFillIdx = tableFieldMapItem.fillTheseFieldIdxs[i];
            foundIt = true;
            break;
        }
    }

    if ( unlikely( foundIt == false ) )
    {
        pt_print_stderr(PT_CSTR("BAD: _eagle_filter_collect_field_data_from_results failed to match field on hash: "), PT_UINT64(fieldNameFastHash), PT_CSTR("!\n"));
        return NULL;
    }

    ret = je_malloc( sizeof(hashed_sized_ptr_t) * numRows );

    EagleTableRecord_Field **rows;

    rows = searchResult->rows;

    for ( size_t i=0; i < numRows; i++ )
    {
        ret[i] = rows[i][matchedFillIdx];
        // TODO: Check if we really need this. Need a test query that generates this error, or validates it can't happen:
/*
        if ( rows[i] )
            ret[i] = rows[i] ? rows[i][matchedFillIdx] : TABLE_RECORD_FIELD_NULL; // TODO: Look into not needing this, maybe we can just be removing NULL rows.
                                                                                  // for now, we need this for inner join filtering in association tree, if later association
                                                                                  // NULLS a field
*/
    }

    return ret;

}

static Multi64Hashes *_eagle_filter_collect_field_hashes_from_results( EagleSearchResult *searchResult, EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash )
{
    Multi64Hashes *ret;

    size_t numRows;

    if ( ! searchResult )
    {
        debug_printf("searchResult is NULL!\n");
        return NULL;
    }

    numRows = searchResult->numRows;
    //fprintf(stderr, "numRows is %lu\n", numRows);

    uint32_t numFields;

    numFields = tableFieldMapItem.numFields;

    bool foundIt = false;
    uint32_t matchedFillIdx;

    for ( uint32_t i=0; i < numFields; i++ )
    {
        if ( tableFieldMapItem.fieldNameFastHashes[i] == fieldNameFastHash )
        {
            matchedFillIdx = tableFieldMapItem.fillTheseFieldIdxs[i];
            foundIt = true;
            break;
        }
    }

    if ( unlikely(!foundIt) )
    {
        pt_print_stderr(PT_CSTR("BAD: _eagle_filter_collect_field_hashes_from_results failed to match field on hash: "), PT_UINT64(fieldNameFastHash), PT_CSTR("!\n"));
        return NULL;
    }

    ret = je_malloc( sizeof(Multi64Hashes) * numRows );

    EagleTableRecord_Field **rows;

    rows = searchResult->rows;

    for ( size_t i=0; i < numRows; i++ )
    {
        ret[i] = rows[i][matchedFillIdx].ptrMultiHash;
    }

    return ret;

}

static EagleQueryComponent_ConstantList _eagle_filter_create_hash_constant_list_from_results( EagleSearchResult *searchResult, EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash )
{
//    static int timesCalled = 0;

//    printf("_eagle_filter_create_hash_constant_list_from_results called %d times!\n", ++timesCalled);

    // TODO: Save these results, to reuse, or better yet find another way to gather them with more locality.
    //         Maybe we can do one flat list sized off record ids per field, does that save anything?

    EagleQueryComponent_ConstantList ret;

    Multi64Hashes *allHashes;

    size_t numRows;

    if ( ! searchResult )
    {
        debug_printf("searchResult is NULL!\n");

        memset( & ret, 0x0, sizeof(EagleQueryComponent_ConstantList));

        return ret;
    }

    numRows = searchResult->numRows;
    //fprintf(stderr, "numRows is %lu\n", numRows);

    uint32_t numFields;

    numFields = tableFieldMapItem.numFields;

    bool foundIt = false;
    uint32_t matchedFillIdx;

    for ( uint32_t i=0; i < numFields; i++ )
    {
        if ( tableFieldMapItem.fieldNameFastHashes[i] == fieldNameFastHash )
        {
            matchedFillIdx = tableFieldMapItem.fillTheseFieldIdxs[i];
            foundIt = true;
            break;
        }
    }

    if ( unlikely(! foundIt  ) )
    {
        pt_print_stderr(PT_CSTR("BAD: _eagle_filter_create_hash_constant_list_from_results failed to match field on hash: "), PT_UINT64(fieldNameFastHash), PT_CSTR("!\n"));

        memset( &ret, 0x0, sizeof(EagleQueryComponent_ConstantList) );

        return ret;
    }

    sized_ptr_t *allItems;
    char *memberBuffer;

    memberBuffer = je_malloc( sizeof(Multi64Hashes) * numRows + sizeof(sized_ptr_t) * numRows );

    allItems = (sized_ptr_t*) memberBuffer;

    allHashes = (Multi64Hashes *) ( memberBuffer + sizeof(sized_ptr_t) * numRows );

    EagleTableRecord_Field **rows;

    rows = searchResult->rows;

    for ( size_t i=0; i < numRows; i++ )
    {
 //           continue;
            memcpy( & allItems[i], & rows[i][matchedFillIdx], sizeof(sized_ptr_t));
            allHashes[i] = TABLE_RECORD_FIELD_HASH_DATA( rows[i][matchedFillIdx] );

            size_t maxPrefetchIdx;

            maxPrefetchIdx = i + 3;

    }

    ret.numItems = numRows;
    ret.items    = allItems; // Don't need the items, just the hashes
    ret.itemDataHashes = allHashes;

    return ret;

}

static bool _eagle_filter_join_is_comparison_join( EagleFilter_Comparison comparison, uint64_t thisTableNameFastHash )
{
    uint64_t leftDiffTableNameHash = 1;
    uint64_t rightDiffTableNameHash = 1;

    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        leftDiffTableNameHash = thisTableNameFastHash - comparison.leftSide.asFieldHashed.tableNameFastHash;
        #ifdef DEBUG_FILTER_JOIN
          pt_print_stderrln(
                  PT_STATSTR("On table "),
                  PT_UINT64(thisTableNameFastHash),
                  PT_STATSTR("  left is " ),
                  PT_SIZED_PTR( comparison.leftSide.asFieldHashed.tableName),
                  PT_STATSTR("."),
                  PT_SIZED_PTR( comparison.leftSide.asFieldHashed.fieldName)
          );
        #endif
    }

    if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        rightDiffTableNameHash = thisTableNameFastHash - comparison.rightSide.asFieldHashed.tableNameFastHash;
        #ifdef DEBUG_FILTER_JOIN
          pt_print_stderrln(
                  PT_STATSTR("On table "),
                  PT_UINT64(thisTableNameFastHash),
                  PT_STATSTR("  right is " ),
                  PT_SIZED_PTR( comparison.rightSide.asFieldHashed.tableName),
                  PT_STATSTR("."),
                  PT_SIZED_PTR( comparison.rightSide.asFieldHashed.fieldName)
          );
        #endif
    }


    uint32_t hasSameTable = leftDiffTableNameHash == 0 || rightDiffTableNameHash == 0;

    uint32_t hasDifferentTable = leftDiffTableNameHash != 0 || rightDiffTableNameHash != 0;


    return hasSameTable & hasDifferentTable;

}

static EagleFilter_Comparison * eagle_filter_join_find_first_join_comparison_in_group( EagleFilter_Group group, uint64_t thisTableNameFastHash )
{

    EagleFilter *thisGroupMemberPtr;

    size_t numGroupMembers;

    numGroupMembers = group.numGroupMembers;

    for ( size_t i=0; i < numGroupMembers; i++ )
    {
        thisGroupMemberPtr = & group.groupMembers[i].member;

        if ( thisGroupMemberPtr->filterType == EAGLEFILTER_TYPE_COMPARISON )
        {
            if ( _eagle_filter_join_is_comparison_join( thisGroupMemberPtr->comparison, thisTableNameFastHash ) )
                return & thisGroupMemberPtr->comparison;
        }
        else if ( thisGroupMemberPtr->filterType == EAGLEFILTER_TYPE_GROUP )
        {
            EagleFilter_Comparison *matchedComparison;

            matchedComparison = eagle_filter_join_find_first_join_comparison_in_group( thisGroupMemberPtr->group, thisTableNameFastHash );

            if ( matchedComparison )
                return matchedComparison;
        }

    }

    // Failed to find one
    pt_print_client_error(PT_CSTR("ERROR: Failed to find a valid join field in join query. Looked for something like: table2.fieldName = table1.fieldName\n"));
    return NULL;

}

static EagleFilter_Comparison * eagle_filter_join_find_first_join_comparison( EagleFilter *filter, uint64_t thisTableNameFastHash )
{
    EagleFilter thisFilter = *filter;

    if ( thisFilter.filterType == EAGLEFILTER_TYPE_COMPARISON )
    {
        if ( _eagle_filter_join_is_comparison_join(thisFilter.comparison, thisTableNameFastHash) )
            return & filter->comparison; // We should evaluate this
    }

    else
    {
        return eagle_filter_join_find_first_join_comparison_in_group( thisFilter.group, thisTableNameFastHash );
        // is group

    }

    return NULL;

}

static record_id_t *_eagle_filter_table_record_ids_prevdata_in(EagleTable *table, EagleQueryComponent_ConstantList myTableData, EagleQueryComponent_ConstantList foreignTableData,  record_id_t_list *allRecordIds, size_t *outNumIds)
{

//    bool withDups;


    size_t numMyItems;
    sized_ptr_t *myItems;

    numMyItems = myTableData.numItems;
    myItems    = myTableData.items;

    Multi64Hashes *myAllHashes; // = NULL;
    bool calculatedMyHashes;


    myAllHashes = myTableData.itemDataHashes;
    size_t numMyAllHashes = 0;

    // with dups, no unique split
    if ( myAllHashes == NULL )
    {
        myAllHashes = je_malloc( sizeof(Multi64Hashes) * numMyItems );
        numMyAllHashes = 0;

        for ( size_t i=0; i < numMyItems; i++ )
        {
            Multi64Hashes thisItemHash;
            calculate_multi_hashes( myItems[i], & thisItemHash );

            myAllHashes[ numMyAllHashes++ ] = thisItemHash;
        }

        calculatedMyHashes = true;

    }
    else
    {
        numMyAllHashes = numMyItems;

        calculatedMyHashes = false;
    }

    size_t numForeignItems;
    sized_ptr_t *foreignItems;

    numForeignItems = foreignTableData.numItems;
    foreignItems    = foreignTableData.items;

    Multi64Hashes *foreignAllHashes; // = NULL;
    bool calculatedForeignHashes;


    foreignAllHashes = foreignTableData.itemDataHashes;
    size_t numForeignAllHashes = 0;

    // with dups, no unique split
    if ( foreignAllHashes == NULL )
    {
        foreignAllHashes = je_malloc( sizeof(Multi64Hashes) * numForeignItems );
        numForeignAllHashes = 0;

        for ( size_t i=0; i < numForeignItems; i++ )
        {
            Multi64Hashes thisItemHash;
            calculate_multi_hashes( foreignItems[i], & thisItemHash );

            foreignAllHashes[ numForeignAllHashes++ ] = thisItemHash;
        }

        calculatedForeignHashes = true;

    }
    else
    {
        numForeignAllHashes = numForeignItems;

        calculatedForeignHashes = false;
    }

    EagleRBTree_multi64hash    *resultHashToRecordIdsTree;

    resultHashToRecordIdsTree = eagle_rbtree_create_multi64hash();

    record_id_t *allRecordIdsData;
    size_t      numAllRecordIds;

    allRecordIdsData = RECORD_ID_LIST_ALL(*allRecordIds);
    numAllRecordIds  = RECORD_ID_LIST_SIZE(*allRecordIds);

    for ( size_t i=0; i < numAllRecordIds; i++ )
    {
//        fprintf(stderr, "Adding relation from %lu -> %lu\n", * HASHED_SIZED_PTR_AS( results[i], uint64_t *), allRecordIdsData[i]);

        eagle_rbtree_insert_nolock_multi64hash( resultHashToRecordIdsTree, myAllHashes[ i ], allRecordIdsData[i], false );
    }

    record_id_t *theseMatchedRecordIds;
    size_t       numTheseMatchedRecordIds;

    // If I expose this tree, then I can fetch the field at foreignHashForThisIdx = HASHED_SIZED_PTR_HASH_DATA(prevData[ myTableIdx ]->rows[ myIdIdx ] [ joinFieldIdx ])
    //  if ( eagle_rbtree_find_record_ids_eq( resultHashToRecordIdsTree, foreignHashForThisIdx, & numMatchedMustBeGrZero ) )

    // Keep a map of foreign hashes -> record id index


    // i need a map of the foreign values -> matchedId Index, which I can then use to associate the row numbers

    /*
    int rowCounter = 0;
    size_t valueIdxToRowMap[ numMatchedIds ];
    size_t curValueIdxToRowMapIdx = 0;

    for each foreignHash in foreignAllHashes
        foreignHashMatchedRecordIds = eagle_rbtree_find_record_ids_value_eq_multi64hash( resultHashToRecordIdsTree, foreignHash, &numForeignHashMatchedRecordIds );

        theseMatchedRecordIds += foreignHashMatchedRecordIds;
        numTheseMatchedRecordIds += numForeignHashMatchedRecordIds;

        for ( size_t i=0; i < numTheseMatchedRecordIds; i++ )
            valueIdxToRowMap[ curValueIdxToRowMapIdx++ ] = rowCounter;

        rowCounter++;


    ^ rowCounter is wrong here, but we can be a new function after the prevStageTableData is updated, so we can run this intersection again
        against the actual rows.

      We will need to iterate over prevStageTableData, create a map of hash -> row num, and then find our intersecting hashes on our current data

    */


    theseMatchedRecordIds = eagle_rbtree_find_record_ids_value_in_multi64hash( resultHashToRecordIdsTree, foreignAllHashes, numForeignAllHashes, & numTheseMatchedRecordIds );


/*    fprintf(stderr, "YYYYYYYYYYYYYYYYYYYYYYYYY MANUAL\n\n[");
    for ( size_t i=0; i < numTheseMatchedRecordIds; i++ )
    {
        fprintf(stderr, "\t%lu\n", theseMatchedRecordIds[i]);
    }
    fprintf(stderr, "!!!!YYYYYYYYYYYYYYYYYYYYY MANUAL\n\n");
*/

    Eagle_DelayedFree_Queue *delayedFreeQueue;
    delayedFreeQueue = table->delayedFreeQueue;

    eagle_rbtree_destroy_ptr_multi64hash(resultHashToRecordIdsTree );

//    eagle_delayedfree( delayedFreeQueue, resultHashToRecordIdsTree, eagle_rbtree_destroy_ptr_multi64hash, 3 );

    if ( calculatedMyHashes )
        je_free(myAllHashes);

    if ( calculatedForeignHashes )
        je_free( foreignAllHashes );

    *outNumIds = numTheseMatchedRecordIds;

    return theseMatchedRecordIds;
}

static record_id_t *_eagle_filter_join_evaluate_record_ids_comparison(EagleTable *table, uint64_t thisTableNameFastHash,
                                    uint64_t *tableAliasFastHashes,
                                    uint32_t stageNum, EagleJoin_JoinType stageJoinType,
                                    EagleSearchResult **prevStageTableData, EagleTableFieldMap_Item *stageTableMapItems,
                                    EagleFilter_Comparison comparison,
                                    bool makeValuesUnique, bool onlyUsePrevData,
                                    const record_id_t *leftRecordIds, size_t numLeftRecordIds,
                                    record_id_t_list *allRecordIds, size_t *outNumIds, bool *didJoin
)
{


    uint64_t leftDifferentTableNameHash;
    uint64_t rightDifferentTableNameHash;

    leftDifferentTableNameHash = 0;
    rightDifferentTableNameHash = 0;

    uint32_t numFields = 0;

    bool involvesMyTable = false;


    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.leftSide.asFieldHashed.tableNameFastHash != thisTableNameFastHash )
            leftDifferentTableNameHash = comparison.leftSide.asFieldHashed.tableNameFastHash;
        else
            involvesMyTable = true;

        numFields += 1;
    }

    if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.rightSide.asFieldHashed.tableNameFastHash != thisTableNameFastHash )
            rightDifferentTableNameHash = comparison.rightSide.asFieldHashed.tableNameFastHash;
        else
            involvesMyTable = true;

        numFields += 1;
    }
    if ( ! involvesMyTable )
    {
        *outNumIds = numLeftRecordIds;
        return leftRecordIds;
    }

/*    if ( numFields == 2 && stageJoinType != EAGLE_JOIN_TYPE_INNER && tableAliasFastHashes[stageNum] != HASHED_SIZED_PTR_HASH_KEY(table->tableName) )
    {
        // TODO: This needs to be moved to the entire first group, the "ON" filter. We need to apply the rest of the filters to the discard logic
        #ifdef DEBUG_FILTER_JOIN
          fprintf(stderr, "Skipping associative join on stage %d, returning %lu record ids.\n", stageNum, numLeftRecordIds );
        #endif
        *outNumIds = numLeftRecordIds;
        return leftRecordIds;
    }
*/

    // Some random filter... let it through
    if ( numFields != 2 || (leftDifferentTableNameHash == 0 && rightDifferentTableNameHash == 0)  )
    {
        bool foundIt;
        size_t tableIdx;

        tableIdx = find_uint64_in_list7( thisTableNameFastHash, tableAliasFastHashes, stageNum, &foundIt );
        return _eagledb_filter_table_record_ids_comparison(table, comparison, leftRecordIds, numLeftRecordIds, & allRecordIds[tableIdx], outNumIds);
    }


    // Both sides can't be a different table.
    if ( leftDifferentTableNameHash != 0 && rightDifferentTableNameHash != 0 )
    {
        pt_print_stderr(PT_CSTR("Both sides of filter in join are a different table. Not supported. Skipping.\n"));
        *outNumIds = numLeftRecordIds;
        return leftRecordIds;
    }

    *didJoin = true;

    #define MAX_CONSTANT_LISTS 2
    EagleQueryComponent_ConstantList *constantListsToFree[ MAX_CONSTANT_LISTS ] = { NULL, NULL };

    uint64_t thisReplacingTableNameHash;
    uint64_t thisReplacingFieldNameHash;

    // for current table, used in double replace
    uint64_t myTableNameHash = 0;
    uint64_t myFieldNameHash = 0;

    EagleQueryComponent *foreignComponent;
    EagleQueryComponent *myComponent;



    switch ( comparison.operationType )
    {
        case EAGLEFILTER_COMPARISON_OPERATION_EQUALS:
        case EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS:
        {
            if ( makeValuesUnique )
                comparison.operationType = (comparison.operationType == EAGLEFILTER_COMPARISON_OPERATION_EQUALS) ? EAGLEFILTER_COMPARISON_OPERATION_IN : EAGLEFILTER_COMPARISON_OPERATION_NOTIN;
            else
                comparison.operationType = (comparison.operationType == EAGLEFILTER_COMPARISON_OPERATION_EQUALS) ? EAGLEFILTER_COMPARISON_OPERATION_IN_WITHDUP : EAGLEFILTER_COMPARISON_OPERATION_NOTIN_WITHDUP;

            // TODO: set operationType as IN/NOTIN, and then add 2 * makeValuesUnique for less branches

            if ( leftDifferentTableNameHash )
            {
                thisReplacingTableNameHash = leftDifferentTableNameHash;
                thisReplacingFieldNameHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

                foreignComponent = & comparison.leftSide;
                myComponent      = & comparison.rightSide;

                if ( numFields == 2 )
                {
                    myTableNameHash = comparison.rightSide.asFieldHashed.tableNameFastHash;
                    myFieldNameHash = comparison.rightSide.asFieldHashed.fieldNameFastHash;
                }

            }
            else
            {
                thisReplacingTableNameHash = rightDifferentTableNameHash;
                thisReplacingFieldNameHash = comparison.rightSide.asFieldHashed.fieldNameFastHash;

                foreignComponent = & comparison.rightSide;
                myComponent      = & comparison.leftSide;

                if ( numFields == 2 )
                {
                    myTableNameHash = comparison.leftSide.asFieldHashed.tableNameFastHash;
                    myFieldNameHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;
                }
            }

            foreignComponent->componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST;

            size_t refedTableNum;
            bool didFindTable;

            refedTableNum = find_uint64_in_u64list2( thisReplacingTableNameHash, uint64_t_list_create(stageNum+1, tableAliasFastHashes), &didFindTable );

            if ( ! didFindTable )
            {
                pt_print_stderr(PT_CSTR("Failed to find table hash.\n"));
                *outNumIds = numLeftRecordIds;
                return leftRecordIds;
            }


            EagleSearchResult *thisSearchResult;
            size_t             thisSearchResultNumRows;

            thisSearchResult = prevStageTableData[ refedTableNum ];

            if ( thisSearchResult == NULL )
            {
                *outNumIds = 0;
                return NULL;
            }

            thisSearchResultNumRows = thisSearchResult->numRows;

            foreignComponent->asConstantList = _eagle_filter_create_hash_constant_list_from_results( thisSearchResult, stageTableMapItems[ refedTableNum ], thisReplacingFieldNameHash );

            constantListsToFree[0] = & foreignComponent->asConstantList;

            break;

        }

        default:
            *outNumIds = 0;
            return NULL;

    }

    record_id_t *retIds;

    if ( onlyUsePrevData == false || numFields != 2 )
    {
        bool foundIt;
        size_t tableIdx;

        tableIdx = find_uint64_in_list7( thisTableNameFastHash, tableAliasFastHashes, stageNum + 1, &foundIt );

        retIds = _eagledb_filter_table_record_ids_comparison(table, comparison, leftRecordIds, numLeftRecordIds, & allRecordIds[ tableIdx], outNumIds);

    }
    else
    {
        // Otherwise, we need to replace our side with the prev data
        size_t myTableNum;
        bool didFindMyTable;

        //fprintf(stderr, "Searching for %lu in %lu tableFastHashes\n", myTableNameHash, stageNum+1);

        myTableNum = find_uint64_in_u64list2( myTableNameHash, uint64_t_list_create(stageNum+1, tableAliasFastHashes), &didFindMyTable );

        if ( ! didFindMyTable )
        {
            pt_print_stderr(PT_CSTR("Failed to find local table hash.\n"));
            *outNumIds = numLeftRecordIds;
            return leftRecordIds;
        }


        EagleSearchResult *mySearchResult;
        size_t             mySearchResultNumRows;

        mySearchResult = prevStageTableData[ myTableNum ];
        if ( mySearchResult == NULL )
        {
            retIds = NULL;
            *outNumIds = 0;
        }
        else
        {

            mySearchResultNumRows = mySearchResult->numRows;

            myComponent->asConstantList = _eagle_filter_create_hash_constant_list_from_results( mySearchResult, stageTableMapItems[ myTableNum ], myFieldNameHash );

            constantListsToFree[1] = & myComponent->asConstantList;

            retIds = _eagle_filter_table_record_ids_prevdata_in( table, * constantListsToFree[1], * constantListsToFree[0], allRecordIds, outNumIds);
        }


    }

__free_and_return:

    for ( size_t i=0; i < MAX_CONSTANT_LISTS; i++ )
    {
        if ( constantListsToFree[i] )
            je_free ( constantListsToFree[i]->items ); // Technically passing null works
    }


    #undef MAX_CONSTANT_LISTS

    return retIds;

}

static record_id_t *_eagledb_filter_table_record_ids_comparison_in_association_indexed(EagleTable *table, EagleFilter_Comparison comparison, size_t *outNumIds, EagleTableIndex *fieldIndex, record_ids_association_info *outRecordIdsAssociationInfo)
{

    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;


    if ( likely(comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED ))
    {
        leftSide = comparison.leftSide;
        rightSide = comparison.rightSide;
    }
    else if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )

    {
        // Flip the side. TODO: Make this hack better
        leftSide = comparison.rightSide;
        rightSide = comparison.leftSide;
    }
    else
    {
        pt_print_client_error(PT_STATSTR("At least one side must be a field in comparison __in. Constants not yet supported.\n"));
        *outNumIds = 0;
        return NULL;
    }


    if ( rightSide.componentType != EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST )
    {
        pt_print_client_error(PT_STATSTR("Expected a list for indexed __in filter. Failing query.\n") );
        *outNumIds = 0;
        return NULL;
    }
    else if ( rightSide.asConstantList.numItems == 0 )
    {
        pt_print_stderr(PT_STATSTR("Got __in filter for a list of 0 items.. I guess valid, but probably a mistake.\n") );
        *outNumIds = 0;
        return NULL;
    }

    size_t numTheseMatchedIds;
    record_id_t *theseMatchedIds;

    switch ( fieldIndex->indexType )
    {

        case EAGLETABLE_INDEX_TYPE_BYTES:
        {

/*            {
                pt_print_client_error(PT_STATSTR("WARNING: BYTES INDEX NOT YET SUPPORTED FOR ASSOCIATIVE MAPPING. Returning no ids"));
                *outNumIds = 0;
                return NULL;
            }
*/
            ChainMap *fieldValueToIdsMap = AS_EAGLETABLE_INDEX_BYTES(fieldIndex)->valueToIdsMap;



            size_t numItems;
            sized_ptr_t *items;

            numItems = rightSide.asConstantList.numItems;
            items    = rightSide.asConstantList.items;

            Multi64Hashes *allHashes;
            bool calculatedHashes = false;

            allHashes = rightSide.asConstantList.itemDataHashes;

            if ( allHashes == NULL )
            {

                allHashes = je_malloc( sizeof(Multi64Hashes) * numItems );

                // TODO: What about duplicates? it's expensive to check, and is just going to slow down the query, no double results.

                for ( size_t i=0; i < numItems; i++ )
                {
                    calculate_multi_hashes( items[i], &allHashes[i] );
                }

                calculatedHashes = true;

            }

            record_id_t *associatedRecordIds;
            size_t       numAssociatedRecordIds;
            size_t       maxAssociatedRecordIds;

            record_id_t **assocValueIdxToMatchedIds;
            size_t       *numMatchedIdsByValueIdx;

            maxAssociatedRecordIds = numItems * 2;

            associatedRecordIds = je_malloc( sizeof(record_id_t) * maxAssociatedRecordIds );
            numAssociatedRecordIds = 0;

            assocValueIdxToMatchedIds = je_calloc( sizeof(record_id_t *), numItems );
            numMatchedIdsByValueIdx   = je_malloc( sizeof(size_t) * numItems );

            size_t *destIdxOfMatchedIds;

            destIdxOfMatchedIds = (size_t *) assocValueIdxToMatchedIds;


            for ( size_t i=0; i < numItems; i++ )
            {
                size_t numMatchedAtThisItem;
                record_id_t *thisItemMatchedIds;

                thisItemMatchedIds = (record_id_t *)chainmap_find_derefed_values_by_keyhashes( fieldValueToIdsMap, allHashes[i], &numMatchedAtThisItem );

                numMatchedIdsByValueIdx[i] = numMatchedAtThisItem;

                if ( unlikely(numMatchedAtThisItem == 0 ) )
                {
                    destIdxOfMatchedIds[i] = ~0;
                    continue;
                }

                if ( unlikely( numAssociatedRecordIds + numMatchedAtThisItem >= maxAssociatedRecordIds ) )
                {
                    maxAssociatedRecordIds <<= 1;
                    associatedRecordIds = je_realloc(associatedRecordIds, sizeof(record_id_t) * maxAssociatedRecordIds );
                }

                destIdxOfMatchedIds[i] = numAssociatedRecordIds;

                memcpy( & associatedRecordIds[ numAssociatedRecordIds ], thisItemMatchedIds, sizeof(record_id_t) * numMatchedAtThisItem);

                numAssociatedRecordIds += numMatchedAtThisItem;

                je_free( thisItemMatchedIds );
            }



            if ( calculatedHashes )
                je_free(allHashes);

            if ( unlikely( numAssociatedRecordIds == 0 ) )
            {
                je_free( assocValueIdxToMatchedIds );
                je_free( associatedRecordIds );
                je_free( numMatchedIdsByValueIdx );

                *outNumIds = 0;
                return NULL;
            }

//            if ( numAssociatedRecordIds < maxAssociatedRecordIds * .9 )
 //               associatedRecordIds = je_realloc(associatedRecordIds, numAssociatedRecordIds * sizeof(record_id_t));

            for ( size_t i=0; i < numItems; i++ )
            {
                size_t destIdx;

                destIdx = destIdxOfMatchedIds[i];

                if ( destIdx == ~(0) )
                    assocValueIdxToMatchedIds[i] = NULL;
                else
                    assocValueIdxToMatchedIds[i] = & associatedRecordIds[ destIdx ];
            }

            theseMatchedIds = eagleset_make_unique( associatedRecordIds, numAssociatedRecordIds, &numTheseMatchedIds );

            if ( calculatedHashes )
                je_free( allHashes );

            *outNumIds = numTheseMatchedIds;

            *outRecordIdsAssociationInfo = record_ids_association_info_create( associatedRecordIds, numAssociatedRecordIds, numItems, assocValueIdxToMatchedIds, numMatchedIdsByValueIdx );

            return theseMatchedIds;

            break;
        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        {
            EagleRBTree_unsigned *fieldValueToIdsTreeUnsigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeUnsigned;

            size_t numItems;
            sized_ptr_t *items;

            numItems = rightSide.asConstantList.numItems;
            items    = rightSide.asConstantList.items;

            uint64_t *allValues;

            allValues = je_malloc( sizeof(Multi64Hashes) * numItems );
            size_t numAllValues = 0;

            bool hasANull = false;

            for ( size_t i=0; i < numItems; i++ )
            {
                uint64_t searchValueUnsigned;
                bool     wasReadValueSuccessUnsigned;
                bool     isSearchValueNullUnsigned;

                searchValueUnsigned = sized_ptr_t_as_uint64( items[i], &isSearchValueNullUnsigned, &wasReadValueSuccessUnsigned);

                if ( ! wasReadValueSuccessUnsigned )
                {
                    // prints to stderr in the above function, so just return null.
                    *outNumIds = 0;

                    pt_print_client_error(
                        PT_STATSTR("ERROR: Panic: User tried to use a numeric _in search with an invalid value! (maybe as a string?)\n")
                    );

                    je_free(allValues);

                    return NULL;
                }
                else if ( unlikely( isSearchValueNullUnsigned ) )
                {
                    hasANull = true;
                    allValues[numAllValues] = UINT64_MAX; // TODO: this is not correct
                    numAllValues++;
                }
                else
                {
                    allValues[numAllValues] = searchValueUnsigned;
                    numAllValues++;
                }
            }

            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_with_associations_unsigned(fieldValueToIdsTreeUnsigned, allValues, numAllValues, &numTheseMatchedIds, outRecordIdsAssociationInfo );

            *outNumIds = numTheseMatchedIds;

            je_free(allValues);

            return theseMatchedIds;

            break;
        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        {
            EagleRBTree_signed *fieldValueToIdsTreeSigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeSigned;

            size_t numItems;
            sized_ptr_t *items;

            numItems = rightSide.asConstantList.numItems;
            items    = rightSide.asConstantList.items;


            int64_t *allValues;

            allValues = je_malloc( sizeof(Multi64Hashes) * numItems );
            size_t numAllValues = 0;

            bool hasANull = false;

            for ( size_t i=0; i < numItems; i++ )
            {
                int64_t searchValueSigned;
                bool     wasReadValueSuccessSigned;
                bool     isSearchValueNullSigned;

                searchValueSigned = sized_ptr_t_as_int64( items[i], &isSearchValueNullSigned, &wasReadValueSuccessSigned);

                if ( ! wasReadValueSuccessSigned )
                {
                    // prints to stderr in the above function, so just return null.
                    *outNumIds = 0;

                    pt_print_client_error(
                        PT_STATSTR("ERROR: Panic: User tried to use a numeric _in search with an invalid value! (maybe as a string?)\n")
                    );

                    je_free(allValues);

                    return NULL;
                }
                else if ( unlikely( isSearchValueNullSigned ) )
                {
                    hasANull = true;
                    allValues[numAllValues] = INT64_MAX; // TODO: this is not correct
                    numAllValues++;
                }
                else
                {
                    allValues[numAllValues] = searchValueSigned;
                    numAllValues++;
                }
            }

//            fprintf(stderr, "\tIntersecting with %lu values\n", numAllValues);


            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_with_associations_signed(fieldValueToIdsTreeSigned, allValues, numAllValues, &numTheseMatchedIds, outRecordIdsAssociationInfo );

            *outNumIds = numTheseMatchedIds;

/*            fprintf(stderr, "YYYYYYYYYYYYYYYYYYYYYYYYY INDEX\n\n");
            for ( size_t i=0; i < *outNumIds; i++ )
            {
                fprintf(stderr, "\t%lu\n", theseMatchedIds[i]);
            }
            fprintf(stderr, "!!!!YYYYYYYYYYYYYYYYYYYYY INDEX\n\n");
*/
            je_free( allValues );

            return theseMatchedIds;

            break;
        }

        default:
            fprintf(stderr, "Unsupported index type for __in: %u\n", fieldIndex->indexType);
            *outNumIds = 0;
            return NULL;

    }

    // Should be unreachable

    if ( unlikely(numTheseMatchedIds == 0 ) )
        return NULL;

    return theseMatchedIds;



}

static record_id_t *_eagle_filter_table_record_ids_prevdata_in_associative(EagleTable *table, EagleQueryComponent_ConstantList myTableData, EagleQueryComponent_ConstantList foreignTableData,  record_id_t_list myRecordIds, size_t *outNumIds, record_ids_association_info *outRecordIdsAssociationInfo)
{

//    bool withDups;


    size_t numMyItems;
    sized_ptr_t *myItems;

    numMyItems = myTableData.numItems;
    myItems    = myTableData.items;

    Multi64Hashes *myAllHashes; // = NULL;
    bool calculatedMyHashes;


    myAllHashes = myTableData.itemDataHashes;
    size_t numMyAllHashes = 0;

    // with dups, no unique split
    if ( myAllHashes == NULL )
    {
        myAllHashes = je_malloc( sizeof(Multi64Hashes) * numMyItems );
        numMyAllHashes = 0;

        for ( size_t i=0; i < numMyItems; i++ )
        {
            Multi64Hashes thisItemHash;
            calculate_multi_hashes( myItems[i], & thisItemHash );

            myAllHashes[ numMyAllHashes++ ] = thisItemHash;
        }

        calculatedMyHashes = true;

    }
    else
    {
        numMyAllHashes = numMyItems;

        calculatedMyHashes = false;
    }

    size_t numForeignItems;
    sized_ptr_t *foreignItems;

    numForeignItems = foreignTableData.numItems;
    foreignItems    = foreignTableData.items;

    Multi64Hashes *foreignAllHashes; // = NULL;
    bool calculatedForeignHashes;


    foreignAllHashes = foreignTableData.itemDataHashes;
    size_t numForeignAllHashes = 0;

    // with dups, no unique split
    if ( foreignAllHashes == NULL )
    {
        foreignAllHashes = je_malloc( sizeof(Multi64Hashes) * numForeignItems );
        numForeignAllHashes = 0;

        for ( size_t i=0; i < numForeignItems; i++ )
        {
            Multi64Hashes thisItemHash;
            calculate_multi_hashes( foreignItems[i], & thisItemHash );

            foreignAllHashes[ numForeignAllHashes++ ] = thisItemHash;
        }

        calculatedForeignHashes = true;

    }
    else
    {
        numForeignAllHashes = numForeignItems;

        calculatedForeignHashes = false;
    }

    ChainMap  *myHashToMyIdxMap;

    myHashToMyIdxMap = chainmap_create( 4096 ); // TODO: Size me

    record_id_t *myRecordIdsData;
    size_t      numMyRecordIds;

    myRecordIdsData = RECORD_ID_LIST_ALL(myRecordIds);
    numMyRecordIds  = RECORD_ID_LIST_SIZE(myRecordIds);

   // printf("XXX: numMyItems: %lu\nnumMyItems: %lu\nnumMyRecordIds: %lu\n", numMyItems, numMyItems, numMyRecordIds );

    for ( size_t i=0; i < numMyItems; i++ )
    {
//        fprintf(stderr, "Adding relation from %lu -> %lu\n", * HASHED_SIZED_PTR_AS( results[i], uint64_t *), foreignRecordIdsData[i]);

        record_id_t thisRecordId;

        thisRecordId = myRecordIdsData[i];

        HashItem *hashedItem;

        hashedItem = hashitem_create_with_hashes( sized_ptr_t_create( & thisRecordId, sizeof(size_t) ), myAllHashes[ i ] );

        chainmap_insert_item_nolock( myHashToMyIdxMap, hashedItem );
    }

    record_id_t *theseMatchedIds;
    size_t       numTheseMatchedIds;

    record_id_t *associatedRecordIds;
    size_t       numAssociatedRecordIds;
    size_t       maxAssociatedRecordIds;

    record_id_t **assocValueIdxToMatchedIds;
    size_t       *numMatchedIdsByValueIdx;

    maxAssociatedRecordIds = numForeignItems * 2;

    associatedRecordIds = je_malloc( sizeof(record_id_t) * maxAssociatedRecordIds );
    numAssociatedRecordIds = 0;

    assocValueIdxToMatchedIds = je_calloc( sizeof(record_id_t *), numForeignItems );
    numMatchedIdsByValueIdx   = je_malloc( sizeof(size_t) * numForeignItems );

    size_t *destIdxOfMatchedIds;

    destIdxOfMatchedIds = (size_t *) assocValueIdxToMatchedIds;

    for ( size_t i=0; i < numForeignItems; i++ )
    {
        size_t numMatchedAtThisItem;
        record_id_t *thisItemMatchedIds;

        thisItemMatchedIds = (record_id_t *)chainmap_find_derefed_values_by_keyhashes(myHashToMyIdxMap, foreignAllHashes[i], &numMatchedAtThisItem );

        numMatchedIdsByValueIdx[i] = numMatchedAtThisItem;

        if ( unlikely(numMatchedAtThisItem == 0 ) )
        {
            destIdxOfMatchedIds[i] = ~0;
            continue;
        }
/*
        fprintf(stderr, "Associating (%lu) foreign idxs at %lu to ", numMatchedAtThisItem, i);
        for ( size_t j=0; j < numMatchedAtThisItem; j++ )
        {
            fprintf(stderr, "%lu ", thisItemMatchedIds[j] );
        }
        fprintf(stderr, "\n");
*/
        if ( unlikely( numAssociatedRecordIds + numMatchedAtThisItem >= maxAssociatedRecordIds ) )
        {
            do
            {
                maxAssociatedRecordIds <<= 1;
            } while ( numAssociatedRecordIds + numMatchedAtThisItem >= maxAssociatedRecordIds );
            associatedRecordIds = je_realloc(associatedRecordIds, sizeof(record_id_t) * maxAssociatedRecordIds );
        }

        destIdxOfMatchedIds[i] = numAssociatedRecordIds;

        memcpy( & associatedRecordIds[ numAssociatedRecordIds ], thisItemMatchedIds, sizeof(record_id_t) * numMatchedAtThisItem);

        numAssociatedRecordIds += numMatchedAtThisItem;

        je_free( thisItemMatchedIds );
    }


    chainmap_destroy( myHashToMyIdxMap );


    if ( unlikely( numAssociatedRecordIds == 0 ) )
    {
        je_free( assocValueIdxToMatchedIds );
        je_free( associatedRecordIds );
        je_free( numMatchedIdsByValueIdx );

        *outNumIds = 0;
        return NULL;
    }

//    if ( likely( numAssociatedRecordIds < maxAssociatedRecordIds * .9 ) )
//        associatedRecordIds = je_realloc( associatedRecordIds, sizeof(record_id_t) * numAssociatedRecordIds );


    for ( size_t i=0; i < numForeignItems; i++ )
    {
        size_t destIdx;

        destIdx = destIdxOfMatchedIds[i];

        if ( destIdx == ~(0) )
            assocValueIdxToMatchedIds[i] = NULL;
        else
            assocValueIdxToMatchedIds[i] = & associatedRecordIds[ destIdx ];
    }

    theseMatchedIds = eagleset_make_unique( associatedRecordIds, numAssociatedRecordIds, &numTheseMatchedIds );

    if ( calculatedMyHashes )
        je_free(myAllHashes);

    if ( calculatedForeignHashes )
        je_free( foreignAllHashes );


    *outNumIds = numTheseMatchedIds;

    *outRecordIdsAssociationInfo = record_ids_association_info_create( associatedRecordIds, numAssociatedRecordIds, numForeignItems, assocValueIdxToMatchedIds, numMatchedIdsByValueIdx );

    return theseMatchedIds;

}

#if 0
static record_id_t *_eagledb_filter_table_record_ids_comparison_in_association_manual(EagleTable *table, EagleFilter_Comparison comparison, size_t *outNumIds, EagleSearchResult **prevStageTableData, record_id_t_list *prevRecordIdsByTable, record_ids_association_info *outRecordIdsAssociationInfo)
{

    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;


    if ( likely(comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED ) )
    {
        leftSide = comparison.leftSide;
        rightSide = comparison.rightSide;
    }
    else if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )

    {
        // Flip the side. TODO: Make this hack better
        leftSide = comparison.rightSide;
        rightSide = comparison.leftSide;
    }
    else
    {
        pt_print_client_error(PT_STATSTR("At least one side must be a field in comparison __in. Constants not yet supported.\n"));
        *outNumIds = 0;
        return NULL;
    }


    if ( rightSide.componentType != EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST )
    {
        pt_print_client_error(PT_STATSTR("Expected a list for indexed __in filter. Failing query.\n") );
        *outNumIds = 0;
        return NULL;
    }
    else if ( rightSide.asConstantList.numItems == 0 )
    {
        pt_print_stderr(PT_STATSTR("Got __in filter for a list of 0 items.. I guess valid, but probably a mistake.\n") );
        *outNumIds = 0;
        return NULL;
    }

    size_t numTheseMatchedIds;
    record_id_t *theseMatchedIds;


    Multi64Hashes *myHashes;

    myHashes = _eagle_filter_collect_field_hashes_from_results(

    switch ( fieldIndex->indexType )
    {

        case EAGLETABLE_INDEX_TYPE_BYTES:
        {

/*            {
                pt_print_client_error(PT_STATSTR("WARNING: BYTES INDEX NOT YET SUPPORTED FOR ASSOCIATIVE MAPPING. Returning no ids"));
                *outNumIds = 0;
                return NULL;
            }
*/
            ChainMap *fieldValueToIdsMap = AS_EAGLETABLE_INDEX_BYTES(fieldIndex)->valueToIdsMap;



            size_t numItems;
            sized_ptr_t *items;

            numItems = rightSide.asConstantList.numItems;
            items    = rightSide.asConstantList.items;

            Multi64Hashes *allHashes;
            bool calculatedHashes = false;

            allHashes = rightSide.asConstantList.itemDataHashes;

            if ( allHashes == NULL )
            {

                allHashes = je_malloc( sizeof(Multi64Hashes) * numItems );

                // TODO: What about duplicates? it's expensive to check, and is just going to slow down the query, no double results.

                for ( size_t i=0; i < numItems; i++ )
                {
                    calculate_multi_hashes( items[i], &allHashes[i] );
                }

                calculatedHashes = true;

            }

            record_id_t *associatedRecordIds;
            size_t       numAssociatedRecordIds;
            size_t       maxAssociatedRecordIds;

            record_id_t **assocValueIdxToMatchedIds;
            size_t       *numMatchedIdsByValueIdx;

            maxAssociatedRecordIds = numItems * 2;

            associatedRecordIds = je_malloc( sizeof(record_id_t) * maxAssociatedRecordIds );
            numAssociatedRecordIds = 0;

            assocValueIdxToMatchedIds = je_calloc( sizeof(record_id_t *), numItems );
            numMatchedIdsByValueIdx   = je_malloc( sizeof(size_t) * numItems );

            size_t *destIdxOfMatchedIds;

            destIdxOfMatchedIds = (size_t *) assocValueIdxToMatchedIds;


            for ( size_t i=0; i < numItems; i++ )
            {
                size_t numMatchedAtThisItem;
                record_id_t *thisItemMatchedIds;

                thisItemMatchedIds = (record_id_t *)chainmap_find_derefed_values_by_keyhashes( fieldValueToIdsMap, allHashes[i], &numMatchedAtThisItem );

                numMatchedIdsByValueIdx[i] = numMatchedAtThisItem;

                if ( unlikely(numMatchedAtThisItem == 0 ) )
                {
                    destIdxOfMatchedIds[i] = ~0;
                    continue;
                }

                if ( unlikely( numAssociatedRecordIds + numMatchedAtThisItem >= maxAssociatedRecordIds ) )
                {
                    maxAssociatedRecordIds <<= 1;
                    associatedRecordIds = je_realloc(associatedRecordIds, sizeof(record_id_t) * maxAssociatedRecordIds );
                }

                destIdxOfMatchedIds[i] = numAssociatedRecordIds;

                memcpy( & associatedRecordIds[ numAssociatedRecordIds ], thisItemMatchedIds, sizeof(record_id_t) * numMatchedAtThisItem);

                numAssociatedRecordIds += numMatchedAtThisItem;

                je_free( thisItemMatchedIds );
            }

            for ( size_t i=0; i < numItems; i++ )
            {
                size_t destIdx;

                destIdx = destIdxOfMatchedIds[i];

                if ( destIdx == ~(0) )
                    assocValueIdxToMatchedIds[i] = NULL;
                else
                    assocValueIdxToMatchedIds[i] = & associatedRecordIds[ destIdx ];
            }


            if ( calculatedHashes )
                je_free(allHashes);

            if ( unlikely( numAssociatedRecordIds == 0 ) )
            {
                je_free( assocValueIdxToMatchedIds );
                je_free( associatedRecordIds );
                je_free( numMatchedIdsByValueIdx );

                *outNumIds = 0;
                return NULL;
            }

            theseMatchedIds = eagleset_make_unique( associatedRecordIds, numAssociatedRecordIds, &numTheseMatchedIds );

            if ( calculatedHashes )
                je_free( allHashes );

            *outNumIds = numTheseMatchedIds;

            *outRecordIdsAssociationInfo = record_ids_association_info_create( associatedRecordIds, numAssociatedRecordIds, numItems, assocValueIdxToMatchedIds, numMatchedIdsByValueIdx );

            return theseMatchedIds;

            break;
        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        {
            EagleRBTree_unsigned *fieldValueToIdsTreeUnsigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeUnsigned;

            size_t numItems;
            sized_ptr_t *items;

            numItems = rightSide.asConstantList.numItems;
            items    = rightSide.asConstantList.items;

            uint64_t *allValues;

            allValues = je_malloc( sizeof(Multi64Hashes) * numItems );
            size_t numAllValues = 0;

            bool hasANull = false;

            for ( size_t i=0; i < numItems; i++ )
            {
                uint64_t searchValueUnsigned;
                bool     wasReadValueSuccessUnsigned;
                bool     isSearchValueNullUnsigned;

                searchValueUnsigned = sized_ptr_t_as_uint64( items[i], &isSearchValueNullUnsigned, &wasReadValueSuccessUnsigned);

                if ( ! wasReadValueSuccessUnsigned )
                {
                    // prints to stderr in the above function, so just return null.
                    *outNumIds = 0;

                    pt_print_client_error(
                        PT_STATSTR("ERROR: Panic: User tried to use a numeric _in search with an invalid value! (maybe as a string?)\n")
                    );

                    je_free(allValues);

                    return NULL;
                }
                else if ( unlikely( isSearchValueNullUnsigned ) )
                {
                    hasANull = true;
                    allValues[numAllValues] = UINT64_MAX; // TODO: this is not correct
                    numAllValues++;
                }
                else
                {
                    allValues[numAllValues] = searchValueUnsigned;
                    numAllValues++;
                }
            }

            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_with_associations_unsigned(fieldValueToIdsTreeUnsigned, allValues, numAllValues, &numTheseMatchedIds, outRecordIdsAssociationInfo );

            *outNumIds = numTheseMatchedIds;

            je_free(allValues);

            return theseMatchedIds;

            break;
        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        {
            EagleRBTree_signed *fieldValueToIdsTreeSigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeSigned;

            size_t numItems;
            sized_ptr_t *items;

            numItems = rightSide.asConstantList.numItems;
            items    = rightSide.asConstantList.items;


            int64_t *allValues;

            allValues = je_malloc( sizeof(Multi64Hashes) * numItems );
            size_t numAllValues = 0;

            bool hasANull = false;

            for ( size_t i=0; i < numItems; i++ )
            {
                int64_t searchValueSigned;
                bool     wasReadValueSuccessSigned;
                bool     isSearchValueNullSigned;

                searchValueSigned = sized_ptr_t_as_int64( items[i], &isSearchValueNullSigned, &wasReadValueSuccessSigned);

                if ( ! wasReadValueSuccessSigned )
                {
                    // prints to stderr in the above function, so just return null.
                    *outNumIds = 0;

                    pt_print_client_error(
                        PT_STATSTR("ERROR: Panic: User tried to use a numeric _in search with an invalid value! (maybe as a string?)\n")
                    );

                    je_free(allValues);

                    return NULL;
                }
                else if ( unlikely( isSearchValueNullSigned ) )
                {
                    hasANull = true;
                    allValues[numAllValues] = INT64_MAX; // TODO: this is not correct
                    numAllValues++;
                }
                else
                {
                    allValues[numAllValues] = searchValueSigned;
                    numAllValues++;
                }
            }

//            fprintf(stderr, "\tIntersecting with %lu values\n", numAllValues);


            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_with_associations_signed(fieldValueToIdsTreeSigned, allValues, numAllValues, &numTheseMatchedIds, outRecordIdsAssociationInfo );

            *outNumIds = numTheseMatchedIds;

/*            fprintf(stderr, "YYYYYYYYYYYYYYYYYYYYYYYYY INDEX\n\n");
            for ( size_t i=0; i < *outNumIds; i++ )
            {
                fprintf(stderr, "\t%lu\n", theseMatchedIds[i]);
            }
            fprintf(stderr, "!!!!YYYYYYYYYYYYYYYYYYYYY INDEX\n\n");
*/
            je_free( allValues );

            return theseMatchedIds;

            break;
        }

        default:
            fprintf(stderr, "Unsupported index type for __in: %u\n", fieldIndex->indexType);
            *outNumIds = 0;
            return NULL;

    }

    // Should be unreachable

    if ( unlikely(numTheseMatchedIds == 0 ) )
        return NULL;

    return theseMatchedIds;



}
#endif

static record_id_t *_eagle_filter_join_evaluate_record_ids_comparison_association(EagleTable *table, uint64_t thisTableNameFastHash,
                                    uint64_t *tableAliasFastHashes,
                                    uint32_t stageNum, EagleJoin_JoinType stageJoinType,
                                    EagleSearchResult **prevStageTableData, record_id_t_list *prevRecordIdsByTable, EagleTableFieldMap_Item *stageTableMapItems,
                                    EagleFilter_Comparison comparison,
                                    const record_id_t *leftRecordIds, size_t numLeftRecordIds,
                                    record_id_t_list *allRecordIds, size_t *outNumIds, record_ids_association_info *outRecordIdsAssociationInfo
)
{


    uint64_t leftDifferentTableNameHash;
    uint64_t rightDifferentTableNameHash;

    leftDifferentTableNameHash = 0;
    rightDifferentTableNameHash = 0;

    uint32_t numFields = 0;

    bool involvesMyTable = false;


    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.leftSide.asFieldHashed.tableNameFastHash != thisTableNameFastHash )
            leftDifferentTableNameHash = comparison.leftSide.asFieldHashed.tableNameFastHash;

        numFields += 1;
    }

    if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.rightSide.asFieldHashed.tableNameFastHash != thisTableNameFastHash )
            rightDifferentTableNameHash = comparison.rightSide.asFieldHashed.tableNameFastHash;

        numFields += 1;
    }

/*    if ( numFields == 2 && stageJoinType != EAGLE_JOIN_TYPE_INNER && tableAliasFastHashes[stageNum] != HASHED_SIZED_PTR_HASH_KEY(table->tableName) )
    {
        // TODO: This needs to be moved to the entire first group, the "ON" filter. We need to apply the rest of the filters to the discard logic
        #ifdef DEBUG_FILTER_JOIN
          fprintf(stderr, "Skipping associative join on stage %d, returning %lu record ids.\n", stageNum, numLeftRecordIds );
        #endif
        *outNumIds = numLeftRecordIds;
        return leftRecordIds;
    }
*/

    #define MAX_CONSTANT_LISTS 2
    EagleQueryComponent_ConstantList *constantListsToFree[ MAX_CONSTANT_LISTS ] = { NULL, NULL };

    uint64_t thisReplacingTableNameHash;
    uint64_t thisReplacingFieldNameHash;

    // for current table, used in double replace
    uint64_t myTableNameHash = 0;
    uint64_t myFieldNameHash = 0;

    EagleQueryComponent *foreignComponent;
    EagleQueryComponent *myComponent;


    size_t refedTableNum = 0;

    switch ( comparison.operationType )
    {
        case EAGLEFILTER_COMPARISON_OPERATION_EQUALS:
        case EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS:
        {
            comparison.operationType = (comparison.operationType == EAGLEFILTER_COMPARISON_OPERATION_EQUALS) ? EAGLEFILTER_COMPARISON_OPERATION_IN : EAGLEFILTER_COMPARISON_OPERATION_NOTIN;

            if ( leftDifferentTableNameHash )
            {
                thisReplacingTableNameHash = leftDifferentTableNameHash;
                thisReplacingFieldNameHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

                foreignComponent = & comparison.leftSide;
                myComponent      = & comparison.rightSide;

                if ( numFields == 2 )
                {
                    myTableNameHash = comparison.rightSide.asFieldHashed.tableNameFastHash;
                    myFieldNameHash = comparison.rightSide.asFieldHashed.fieldNameFastHash;
                }

            }
            else
            {
                thisReplacingTableNameHash = rightDifferentTableNameHash;
                thisReplacingFieldNameHash = comparison.rightSide.asFieldHashed.fieldNameFastHash;

                foreignComponent = & comparison.rightSide;
                myComponent      = & comparison.leftSide;

                if ( numFields == 2 )
                {
                    myTableNameHash = comparison.leftSide.asFieldHashed.tableNameFastHash;
                    myFieldNameHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;
                }
            }

            foreignComponent->componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST;

            bool didFindTable;

            refedTableNum = find_uint64_in_u64list2( thisReplacingTableNameHash, uint64_t_list_create(stageNum+1, tableAliasFastHashes), &didFindTable );

            if ( ! didFindTable )
            {
                pt_print_stderr(PT_CSTR("Failed to find table hash.\n"));
                *outNumIds = numLeftRecordIds;
                return leftRecordIds;
            }


            EagleSearchResult *thisSearchResult;
            size_t             thisSearchResultNumRows;

            thisSearchResult = prevStageTableData[ refedTableNum ];

            if ( thisSearchResult == NULL )
            {
               // printf("NO IDS NULL SEARCH RESULT\n");
                *outNumIds = 0;
                return NULL;
            }

            thisSearchResultNumRows = thisSearchResult->numRows;

            foreignComponent->asConstantList = _eagle_filter_create_hash_constant_list_from_results( thisSearchResult, stageTableMapItems[ refedTableNum ], thisReplacingFieldNameHash );

            constantListsToFree[0] = & foreignComponent->asConstantList;

            debug_printf("Collected %lu rows from search result. for table %d\n", thisSearchResultNumRows, refedTableNum);

            break;
        }

        default:
            pt_print_stderr( PT_STATSTR("Unsupported join type on association.\n"));
            *outNumIds = 0;
            return NULL;
            break;

    }

    record_id_t *retIds;

    bool foundIt;
    size_t tableIdx;

    EagleTableIndex *fieldIndex;

    fieldIndex = _eagledb_get_index_for_comparison(table, comparison);

        size_t myTableNum;
        bool didFindMyTable;

        //fprintf(stderr, "Searching for %lu in %lu tableFastHashes\n", myTableNameHash, stageNum+1);

        myTableNum = find_uint64_in_u64list2( myTableNameHash, uint64_t_list_create(stageNum+1, tableAliasFastHashes), &didFindMyTable );

        if ( ! didFindMyTable )
        {
            pt_print_stderr(PT_CSTR("Failed to find local table hash.\n"));
            *outNumIds = numLeftRecordIds;
            return leftRecordIds;
        }

    //fprintf(stderr, "%lu records on my table %d\n", RECORD_ID_LIST_SIZE(prevRecordIdsByTable[ myTableNum]), myTableNum );
    //fprintf(stderr, "\t%lu records on foreign table %d\n", RECORD_ID_LIST_SIZE(prevRecordIdsByTable[ refedTableNum ]), refedTableNum );

#ifndef FORCE_NOINDEX_ASSOCIATIVE
    if ( likely(fieldIndex != NULL ) )
        retIds = _eagledb_filter_table_record_ids_comparison_in_association_indexed( table, comparison, outNumIds, fieldIndex, outRecordIdsAssociationInfo );
    else
    {
#endif
        // Otherwise, we need to replace our side with the prev data
#if 0
        size_t myTableNum;
        bool didFindMyTable;

        //fprintf(stderr, "Searching for %lu in %lu tableFastHashes\n", myTableNameHash, stageNum+1);

        myTableNum = find_uint64_in_u64list2( myTableNameHash, uint64_t_list_create(stageNum+1, tableAliasFastHashes), &didFindMyTable );

        if ( ! didFindMyTable )
        {
            pt_print_stderr(PT_CSTR("Failed to find local table hash.\n"));
            *outNumIds = numLeftRecordIds;
            return leftRecordIds;
        }
#endif
        if ( prevStageTableData[ myTableNum ] == NULL )
            prevStageTableData[myTableNum] = _eagle_filter_join_get_prevdata(table, & prevRecordIdsByTable[ myTableNum ], stageTableMapItems[ myTableNum] );

        EagleSearchResult *mySearchResult;
        size_t             mySearchResultNumRows;

        mySearchResult = prevStageTableData[ myTableNum ];
        if ( mySearchResult == NULL )
        {
            retIds = NULL;
            *outNumIds = 0;
        }
        else
        {

            mySearchResultNumRows = mySearchResult->numRows;

            myComponent->asConstantList = _eagle_filter_create_hash_constant_list_from_results( mySearchResult, stageTableMapItems[ myTableNum ], myFieldNameHash );

            constantListsToFree[1] = & myComponent->asConstantList;

            retIds = _eagle_filter_table_record_ids_prevdata_in_associative( table, * constantListsToFree[1], * constantListsToFree[0], prevRecordIdsByTable[myTableNum], outNumIds, outRecordIdsAssociationInfo);
        }
#ifndef FORCE_NOINDEX_ASSOCIATIVE
    }
#endif


//    else
//        retIds = _eagledb_filter_table_record_ids_comparison_in_association_manual( table, comparison, outNumIds, prevStageTableData, prevRecordIdsByTable, outRecordIdsAssociationInfo);

__free_and_return:

    for ( uint32_t i=0; i < MAX_CONSTANT_LISTS; i++ )
    {
        if ( constantListsToFree[i] )
            je_free ( constantListsToFree[i]->items ); // Technically passing null works
    }


    #undef MAX_CONSTANT_LISTS

    return retIds;

}


static record_id_t *_eagle_filter_join_evaluate_record_ids_group(EagleTable *table, uint64_t thisTableNameFastHash,
                                    uint64_t *tableAliasFastHashes,
                                    uint32_t stageNum, EagleJoin_JoinType stageJoinType,
                                    bool makeValuesUnique,
                                    bool onlyUsePrevData,
                                    EagleSearchResult **prevStageTableData, EagleTableFieldMap_Item *stageTableMapItems,
                                    EagleFilter_Group filterGroup, EagleFilter_Merge_Type firstMergeType,
                                    const record_id_t *leftRecordIds, size_t numLeftRecordIds,
                                    record_id_t_list *allRecordIds,
                                    EagleFilter_Comparison *skipThisComparison,
                                    size_t *outNumIds, bool *didJoin
)
{
/*    if ( unlikely( filterGroup.numGroupMembers ) == 0 )
    {
        // NOTE: Do we need this? Should be already found at parsing
        fprintf(stderr, "Panic: Tried to pass a filter merge group with no members!\n");
        *outNumIds = 0;
        return NULL;
    }
*/


    if ( unlikely( filterGroup.numGroupMembers ) == 0 )
    {
        *outNumIds = numLeftRecordIds;
        return leftRecordIds;
    }

    record_id_t *origLeftRecordIds;

    origLeftRecordIds = leftRecordIds;

    // TODO: Make a list of negative filters when leftRecordIds=NULL and move them to the end of the line.
    //         Same result within a group, but we will prevent operations using the master list of record ids (expensive)

    EagleFilter_Merge_Type leftMergeType = firstMergeType;
    bool didFirstMerge = false;

    for ( size_t i=0; i < filterGroup.numGroupMembers; i++ )
    {
        EagleFilter_Group_Member thisGroupMember;
        EagleFilter memberFilter;
        record_id_t *theseMatchedRecordIds;
        size_t    numTheseMatchedRecordIds;

        thisGroupMember = filterGroup.groupMembers[i];

        memberFilter = thisGroupMember.member;


        // Grab merge type from the previous
        if ( didFirstMerge )
            leftMergeType = thisGroupMember.mergeTypeLeft;

        #ifdef DEBUG_FILTER_JOIN
        fprintf(stderr, "leftMergeType is %d\n", leftMergeType);
        #endif

        *didJoin = false;

        // If a comparison, run that comparison
        if ( likely(memberFilter.filterType == EAGLEFILTER_TYPE_COMPARISON ) )
        {

            // TODO: This search is too expensive... we need another way to identify it.
            //         Maybe we can extend EagleFilter_Comparison with int flags, and mark FLAG_ON_ASSOCIATIVE once found? Something else?
            //
            if ( skipThisComparison && memberFilter.comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED && SIZED_PTR( skipThisComparison->leftSide.asFieldHashed.fieldName ) == SIZED_PTR(memberFilter.comparison.leftSide.asFieldHashed.fieldName))
            {
                skipThisComparison = NULL;
                continue;
            }

            if ( likely(leftMergeType == EAGLEFILTER_MERGE_TYPE_AND ) )
            {
                if ( unlikely(numLeftRecordIds == 0 ) )
                    // We have AND'd to 0 record ids, so until we hit an OR or a subgroup, just skip filters.
                    continue;

                /*theseMatchedRecordIds = _eagledb_filter_table_record_ids_comparison(table, memberFilter.comparison,
                        leftRecordIds, numLeftRecordIds,
                        allRecordIds, &numTheseMatchedRecordIds
                );
                */

                theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison( table, thisTableNameFastHash, tableAliasFastHashes,
                                        stageNum, stageJoinType,
                                        prevStageTableData, stageTableMapItems,
                                        memberFilter.comparison,
                                        makeValuesUnique, // make values unique
                                        onlyUsePrevData,
                                        leftRecordIds, numLeftRecordIds,
                                        allRecordIds, &numTheseMatchedRecordIds, didJoin
                );

                didFirstMerge = true;

            }
            else if( leftMergeType == EAGLEFILTER_MERGE_TYPE_OR )
            {
                if ( RECORD_ID_LIST_IS_NULL( *allRecordIds ) )
                    *allRecordIds = eagletable_get_all_record_ids(table);

/*                theseMatchedRecordIds = _eagledb_filter_table_record_ids_comparison(table, memberFilter.comparison,
                        RECORD_ID_LIST_ALL(*allRecordIds), RECORD_ID_LIST_SIZE(*allRecordIds),
                        allRecordIds, &numTheseMatchedRecordIds
                );
*/
                theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison( table, thisTableNameFastHash, tableAliasFastHashes,
                                        stageNum, stageJoinType,
                                        prevStageTableData, stageTableMapItems,
                                        memberFilter.comparison,
                                        makeValuesUnique, // make values unique
                                        onlyUsePrevData,
                                        RECORD_ID_LIST_ALL(*allRecordIds), RECORD_ID_LIST_SIZE(*allRecordIds),
                                        allRecordIds, &numTheseMatchedRecordIds, didJoin
                );
                didFirstMerge = true;

            }
            else
            {
                theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison( table, thisTableNameFastHash, tableAliasFastHashes,
                                        stageNum, stageJoinType,
                                        prevStageTableData, stageTableMapItems,
                                        memberFilter.comparison,
                                        makeValuesUnique, // make values unique
                                        onlyUsePrevData,
                                        leftRecordIds, numLeftRecordIds,
                                        allRecordIds, &numTheseMatchedRecordIds, didJoin
                );
                didFirstMerge = true;

            }
        }
        else
        {
            // Otherwise, descend

/*
            theseMatchedRecordIds = _eagle_filter_table_record_ids_group(table, memberFilter.group, leftMergeType,
                    leftRecordIds, numLeftRecordIds,
                    allRecordIds, &numTheseMatchedRecordIds
            );
*/

            theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_group( table, thisTableNameFastHash, tableAliasFastHashes,
                                                stageNum, stageJoinType, makeValuesUnique,
                                                onlyUsePrevData,
                                                prevStageTableData, stageTableMapItems,
                                                memberFilter.group, leftMergeType,
                                                leftRecordIds, numLeftRecordIds,
                                                allRecordIds, skipThisComparison,
                                                &numTheseMatchedRecordIds, didJoin
            );

        }

        // If we have no left value, we become the left value
        if ( leftRecordIds == NULL )
        {
            leftRecordIds = theseMatchedRecordIds;
            numLeftRecordIds = numTheseMatchedRecordIds;
        }
        else
        {
            record_id_t *mergedRecordIds;
            size_t    numMergedRecordIds;

            if ( likely(leftMergeType == EAGLEFILTER_MERGE_TYPE_AND ) )
            {

                if ( numTheseMatchedRecordIds == 0 )
                {
                    mergedRecordIds = NULL;
                    numMergedRecordIds = 0;
                }
                else
                {
                    if ( *didJoin )
                        mergedRecordIds = eagleset_positiveunique64_ensure_present(theseMatchedRecordIds, numTheseMatchedRecordIds, leftRecordIds, numLeftRecordIds, &numMergedRecordIds);
                    else
                        mergedRecordIds = eagleset_positiveunique64_ensure_present(leftRecordIds, numLeftRecordIds, theseMatchedRecordIds, numTheseMatchedRecordIds, &numMergedRecordIds);
                }

                // TODO: Is this still needed?
                if ( theseMatchedRecordIds != leftRecordIds )
                    // Free our current set of ids
                    je_free(theseMatchedRecordIds);

                // Free our old running state if we are allowed (not the argument passed, not the global record ids)
                if ( likely(leftRecordIds != origLeftRecordIds && (!allRecordIds || leftRecordIds != RECORD_ID_LIST_ALL(*allRecordIds) )) )
                    je_free(leftRecordIds);

                // Set our running state with the new list
                leftRecordIds = mergedRecordIds;
                numLeftRecordIds = numMergedRecordIds;

            }
            else if ( leftMergeType == EAGLEFILTER_MERGE_TYPE_OR )
            {


                if ( unlikely( numLeftRecordIds == 0 ) )
                {
                    leftRecordIds = theseMatchedRecordIds;
                    numLeftRecordIds = numTheseMatchedRecordIds;
                }
                else
                {

                    // TODO: Fix unions
                    mergedRecordIds = eagleset_positiveunique64_union_list(leftRecordIds, numLeftRecordIds, theseMatchedRecordIds, numTheseMatchedRecordIds, &numMergedRecordIds);

                    if ( theseMatchedRecordIds != leftRecordIds )
                        // Free our current set of ids
                        je_free(theseMatchedRecordIds);

                    // Free our old running state if we are allowed (not the argument passed, not the global record ids)
                    if ( leftRecordIds != origLeftRecordIds && leftRecordIds != RECORD_ID_LIST_ALL(*allRecordIds) )
                        je_free(leftRecordIds);


                    // Set our running state with the new list
                    leftRecordIds = mergedRecordIds;
                    numLeftRecordIds = numMergedRecordIds;

                }

            }
            else // NONE - special handling here since we do multi levels. If NONE and leftRecords is set, we AND against them.
            {

                if ( unlikely( numLeftRecordIds == 0 ) )
                {
                    leftRecordIds = theseMatchedRecordIds;
                    numLeftRecordIds = numTheseMatchedRecordIds;
                }
                else
                {

                    // Ensure intersection with previous ids, but retain any duplicates we may hold
                    if ( *didJoin )
                        mergedRecordIds = eagleset_positiveunique64_ensure_present(theseMatchedRecordIds, numTheseMatchedRecordIds, leftRecordIds, numLeftRecordIds, &numMergedRecordIds);
                    else
                        mergedRecordIds = eagleset_positiveunique64_ensure_present(leftRecordIds, numLeftRecordIds, theseMatchedRecordIds, numTheseMatchedRecordIds, &numMergedRecordIds);

                    if ( theseMatchedRecordIds != leftRecordIds )
                        // Free our current set of ids
                        je_free(theseMatchedRecordIds);

                    // Free our old running state if we are allowed (not the argument passed, not the global record ids)
                    if ( leftRecordIds != origLeftRecordIds && leftRecordIds != RECORD_ID_LIST_ALL(*allRecordIds) )
                        je_free(leftRecordIds);


                    // Set our running state with the new list
                    leftRecordIds = mergedRecordIds;
                    numLeftRecordIds = numMergedRecordIds;

                }

            }
        }
    } // for each group memembers

    *outNumIds = numLeftRecordIds;
    return leftRecordIds;

}

static record_id_t *_eagle_filter_join_evaluate_record_ids_group_association(EagleTable *table, uint64_t thisTableNameFastHash,
                                    uint64_t *tableAliasFastHashes,
                                    uint32_t stageNum, EagleJoin_JoinType stageJoinType,
                                    EagleSearchResult **prevStageTableData, record_id_t_list *prevRecordIdsByTable, EagleTableFieldMap_Item *stageTableMapItems,
                                    EagleFilter_Group filterGroup, EagleFilter_Merge_Type firstMergeType,
                                    const record_id_t *leftRecordIds, size_t numLeftRecordIds,
                                    record_id_t_list *allRecordIds,
                                    size_t *outNumIds, record_ids_association_info *outRecordIdsAssociationInfo, bool *didJoin
)
{
/*    if ( unlikely( filterGroup.numGroupMembers ) == 0 )
    {
        // NOTE: Do we need this? Should be already found at parsing
        fprintf(stderr, "Panic: Tried to pass a filter merge group with no members!\n");
        *outNumIds = 0;
        return NULL;
    }
*/


    if ( unlikely( filterGroup.numGroupMembers ) == 0 )
    {
        *outNumIds = numLeftRecordIds;
        return leftRecordIds;
    }

    record_id_t *origLeftRecordIds;

    origLeftRecordIds = leftRecordIds;

    // TODO: Make a list of negative filters when leftRecordIds=NULL and move them to the end of the line.
    //         Same result within a group, but we will prevent operations using the master list of record ids (expensive)

    EagleFilter_Merge_Type leftMergeType = firstMergeType;
    bool didFirstMerge = false;

    for ( size_t i=0; i < filterGroup.numGroupMembers; i++ )
    {
        EagleFilter_Group_Member thisGroupMember;
        EagleFilter memberFilter;
        record_id_t *theseMatchedRecordIds;
        size_t    numTheseMatchedRecordIds;

        thisGroupMember = filterGroup.groupMembers[i];

        memberFilter = thisGroupMember.member;

        bool didJoinThisStep = false;

        // Grab merge type from the previous
        if ( didFirstMerge )
            leftMergeType = thisGroupMember.mergeTypeLeft;

        #ifdef DEBUG_FILTER_JOIN
        fprintf(stderr, "leftMergeType is %d\n", leftMergeType);
        #endif

        // If a comparison, run that comparison
        if ( likely(memberFilter.filterType == EAGLEFILTER_TYPE_COMPARISON ) )
        {

            if ( likely(leftMergeType == EAGLEFILTER_MERGE_TYPE_AND ) )
            {
                if ( unlikely(numLeftRecordIds == 0 ) )
                    // We have AND'd to 0 record ids, so until we hit an OR or a subgroup, just skip filters.
                    continue;

                /*theseMatchedRecordIds = _eagledb_filter_table_record_ids_comparison(table, memberFilter.comparison,
                        leftRecordIds, numLeftRecordIds,
                        allRecordIds, &numTheseMatchedRecordIds
                );
                */

                _merge_and_after_abort:

                if ( *didJoin == true )
                {
                    _no_join_match__and:
                    theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison( table, thisTableNameFastHash,  tableAliasFastHashes,
                                            stageNum, stageJoinType,
                                            prevStageTableData, stageTableMapItems,
                                            memberFilter.comparison,
                                            false, // make values unique
                                            false, // only use prev data
                                            leftRecordIds, numLeftRecordIds,
                                            allRecordIds, &numTheseMatchedRecordIds, didJoin
                    );
                }
                else
                {
                    EagleFilter_Comparison comparison;

                    comparison = memberFilter.comparison;

                    if ( likely(comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED && comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED && comparison.leftSide.asFieldHashed.tableNameFastHash != comparison.rightSide.asFieldHashed.tableNameFastHash ) )
                    {
                        *didJoin = true;
                        didJoinThisStep = true;
                    }
                    else
                    {
                        goto _no_join_match__and;
                    }

                    theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison_association( table, thisTableNameFastHash, tableAliasFastHashes,
                                                stageNum, stageJoinType,
                                                prevStageTableData, prevRecordIdsByTable, stageTableMapItems,
                                                comparison,
                                                leftRecordIds, numLeftRecordIds,
                                                allRecordIds, &numTheseMatchedRecordIds, outRecordIdsAssociationInfo
                    );

                    if ( didJoinThisStep )
                    {
                        eagle_filter_join_records_association_rebuild_ensure_present( outRecordIdsAssociationInfo, leftRecordIds, numLeftRecordIds );

                        theseMatchedRecordIds = eagleset_make_unique( outRecordIdsAssociationInfo->recordIds, outRecordIdsAssociationInfo->recordIdsSize, &numTheseMatchedRecordIds );

                    }

                }

                print_uint64_list( theseMatchedRecordIds, numTheseMatchedRecordIds );

                didFirstMerge = true;

            }
            else if( leftMergeType == EAGLEFILTER_MERGE_TYPE_OR )
            {
                if ( RECORD_ID_LIST_IS_NULL( *allRecordIds ) )
                    *allRecordIds = eagletable_get_all_record_ids(table);

                if ( *didJoin == true )
                {
                    _no_join_match__or:
                    theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison( table, thisTableNameFastHash, tableAliasFastHashes,
                                            stageNum, stageJoinType,
                                            prevStageTableData, stageTableMapItems,
                                            memberFilter.comparison,
                                            false, // make values unique
                                            false, // only use prev data
                                            RECORD_ID_LIST_ALL(*allRecordIds), RECORD_ID_LIST_SIZE(*allRecordIds),
                                            allRecordIds, &numTheseMatchedRecordIds, didJoin
                    );
                }
                else
                {
                    EagleFilter_Comparison comparison;

                    comparison = memberFilter.comparison;

                    if ( likely(comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED && comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED && comparison.leftSide.asFieldHashed.tableNameFastHash != comparison.rightSide.asFieldHashed.tableNameFastHash ) )
                    {
                        *didJoin = true;
                    }
                    else
                    {
                        goto _no_join_match__or;
                    }

                    theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison_association( table, thisTableNameFastHash, tableAliasFastHashes,
                                                stageNum, stageJoinType,
                                                prevStageTableData, prevRecordIdsByTable, stageTableMapItems,
                                                comparison,
                                                RECORD_ID_LIST_ALL(*allRecordIds), RECORD_ID_LIST_SIZE(*allRecordIds),
                                                allRecordIds, &numTheseMatchedRecordIds, outRecordIdsAssociationInfo
                    );
                }


                didFirstMerge = true;

            }
            else
            {
                goto _merge_and_after_abort; // Same as AND filter, except we don't stop if leftRecordIds is 0
            }
        }
        else
        {
            // Otherwise, descend

/*
            theseMatchedRecordIds = _eagle_filter_table_record_ids_group(table, memberFilter.group, leftMergeType,
                    leftRecordIds, numLeftRecordIds,
                    allRecordIds, &numTheseMatchedRecordIds
            );
*/

            theseMatchedRecordIds = _eagle_filter_join_evaluate_record_ids_group_association(table, thisTableNameFastHash, tableAliasFastHashes,
                                        stageNum, stageJoinType,
                                        prevStageTableData, prevRecordIdsByTable, stageTableMapItems,
                                        memberFilter.group, leftMergeType,
                                        leftRecordIds, numLeftRecordIds,
                                        allRecordIds,
                                        & numTheseMatchedRecordIds, outRecordIdsAssociationInfo, didJoin
            );


        }

        // If we have no left value, we become the left value
        if ( leftRecordIds == NULL )
        {
            leftRecordIds = theseMatchedRecordIds;
            numLeftRecordIds = numTheseMatchedRecordIds;
        }
        else
        {
            record_id_t *mergedRecordIds;
            size_t    numMergedRecordIds;

            if ( likely(leftMergeType == EAGLEFILTER_MERGE_TYPE_AND ) )
            {

                if ( numTheseMatchedRecordIds == 0 )
                {
                    mergedRecordIds = NULL;
                    numMergedRecordIds = 0;
                    // TODO: What happens to record ids association info when we zero?
                }
                else
                {
                    // If we already did the join, we need to preserve the exact order

                    if ( ! didJoinThisStep ) // join in this step already handled the merge left
                    {
                        if ( *didJoin )
                        {
                            // If we did join but not on this step, update our association
                            eagle_filter_join_records_association_rebuild_ensure_present( outRecordIdsAssociationInfo, theseMatchedRecordIds, numTheseMatchedRecordIds);
                        }

                        mergedRecordIds = eagleset_positiveunique64_ensure_present(leftRecordIds, numLeftRecordIds, theseMatchedRecordIds, numTheseMatchedRecordIds, &numMergedRecordIds);

                        if ( theseMatchedRecordIds != leftRecordIds )
                        {
                            // Free our current set of ids
                            je_free(theseMatchedRecordIds);
                        }
                        // Free our old running state if we are allowed (not the argument passed, not the global record ids)
                        if ( likely(leftRecordIds != origLeftRecordIds && leftRecordIds != outRecordIdsAssociationInfo->recordIds && (!allRecordIds || leftRecordIds != RECORD_ID_LIST_ALL(*allRecordIds) )) )
                            je_free(leftRecordIds);
                        else
                            debug_printf("Did not free left record ids.\n");

                        // Set our running state with the new list
                        leftRecordIds = mergedRecordIds;
                        numLeftRecordIds = numMergedRecordIds;
                    }
                    else
                    {
                        leftRecordIds = theseMatchedRecordIds;
                        numLeftRecordIds = numTheseMatchedRecordIds;
                    }

                }

            }
            else if ( leftMergeType == EAGLEFILTER_MERGE_TYPE_OR )
            {

                fprintf(stderr, "ERROR: OR filter not yet supported in ON association. Need a safe union function.\n");
                *outNumIds = 0;
                return NULL;

                // TODO: Write the set functions to support a union on associative, or maybe we just need to rerun the associative
                #if 0
                if ( unlikely( numLeftRecordIds == 0 ) )
                {
                    leftRecordIds = theseMatchedRecordIds;
                    numLeftRecordIds = numTheseMatchedRecordIds;
                }
                else
                {

                    // TODO: Fix unions
                    mergedRecordIds = eagleset_positiveunique64_union_list(leftRecordIds, numLeftRecordIds, theseMatchedRecordIds, numTheseMatchedRecordIds, &numMergedRecordIds);

                    if ( theseMatchedRecordIds != leftRecordIds )
                        // Free our current set of ids
                        je_free(theseMatchedRecordIds);

                    // Free our old running state if we are allowed (not the argument passed, not the global record ids)
                    if ( leftRecordIds != origLeftRecordIds && leftRecordIds != RECORD_ID_LIST_ALL(*allRecordIds) )
                        je_free(leftRecordIds);


                    // Set our running state with the new list
                    leftRecordIds = mergedRecordIds;
                    numLeftRecordIds = numMergedRecordIds;

                }
                #endif

            }
            else // NONE - special handling here since we do multi levels. If NONE and leftRecords is set, we AND against them.
            {
                if ( unlikely( numLeftRecordIds == 0 ) )
                {
                    leftRecordIds = theseMatchedRecordIds;
                    numLeftRecordIds = numTheseMatchedRecordIds;
                }
                else
                {

                    // Ensure intersection with previous ids, but retain any duplicates we may hold
                    if ( *didJoin )
                    {

                        // TODO: join this step?

                        // zero_if_not_present works inline, so don't free, just reassign the pointer
                        eagle_filter_join_records_association_rebuild_ensure_present( outRecordIdsAssociationInfo, theseMatchedRecordIds, numTheseMatchedRecordIds);
                        leftRecordIds = outRecordIdsAssociationInfo->recordIds;
                        numLeftRecordIds = outRecordIdsAssociationInfo->recordIdsSize;
                    }
                    else
                    {
                        mergedRecordIds = eagleset_positiveunique64_ensure_present(leftRecordIds, numLeftRecordIds, theseMatchedRecordIds, numTheseMatchedRecordIds, &numMergedRecordIds);

                        if ( theseMatchedRecordIds != leftRecordIds )
                            // Free our current set of ids
                            je_free(theseMatchedRecordIds);

                        // Free our old running state if we are allowed (not the argument passed, not the global record ids)
                        if ( leftRecordIds != origLeftRecordIds && leftRecordIds != mergedRecordIds && leftRecordIds != RECORD_ID_LIST_ALL(*allRecordIds) )
                            je_free(leftRecordIds);


                        // Set our running state with the new list
                        leftRecordIds = mergedRecordIds;
                        numLeftRecordIds = numMergedRecordIds;
                    }


                }

            }
        }
    } // for each group memembers

    *outNumIds = numLeftRecordIds;
    return leftRecordIds;

}

static EagleTableFieldMap * _eagle_filter_join_generate_stage_tablemap_items(EagleTable **tables, uint64_t *tableAliasFastHashes, EagleTableFieldMap **filterTableFieldMaps, uint64_t stageNum, EagleTableFieldMap_Item *stageTableMapItems)
{

    size_t tableNum;

    if ( stageNum == 0 )
    {
        return NULL;
    }

    EagleTableFieldMap *allFilterFieldsTableFieldMap;

    allFilterFieldsTableFieldMap = eagle_tablefield_map_create( stageNum + 1 );

    // Iterate up to and including current stage, gather all fields we will need from all tables
    for ( tableNum=0; tableNum <= stageNum; tableNum++ )
    {
        EagleTableFieldMap *thisTableFieldMap;

        thisTableFieldMap = filterTableFieldMaps[ tableNum ];

        eagle_tablefield_map_union_unique( allFilterFieldsTableFieldMap, thisTableFieldMap );

    }

    // Iterate over all stages < current stage, and fetch the data we will need
    for ( tableNum=0; tableNum <= stageNum; tableNum++ )
    {
        uint64_t thisTableFastHash;

        thisTableFastHash = tableAliasFastHashes[ tableNum ];

        EagleTableFieldMap_Item thisTableFields;

        thisTableFields = eagle_tablefield_map_get_all_for_table( allFilterFieldsTableFieldMap, thisTableFastHash );

        // Change all the fillTheseFieldIdxs to be linear, since we are only having results from one table at a time
        for ( uint32_t i=0; i < thisTableFields.numFields; i++ )
        {
            debug_printf("Version 2: table %d field at index %lu is: %lu\n", tableNum, i, thisTableFields.fieldNameFastHashes[i]);
            thisTableFields.fillTheseFieldIdxs[i] = i;
        }

        stageTableMapItems[ tableNum ] = thisTableFields;

    }

    return allFilterFieldsTableFieldMap;

}

void eagle_filter_join_run_tertiary_join( EagleFilterJoin_ProcessData *joinProcessData, EagleTableFieldMap *allStageTableMapsJoinOn, EagleTableFieldMap_Item *allStageTableMapJoinOnItems, uint32_t stageNum, uint32_t tableNum)
{

    uint64_t *tableAliasFastHashes;
    EagleFilter_Comparison **joinOnAssociativeComparisons;
    EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage;
    record_id_t_list                 *prevRecordIdsByTable;
    EagleFilter **joinOnFilters;
    EagleJoin_JoinType *joinTypes;
    EagleSearchResult **prevStageTableData;
    uint32_t           **numJoinOnFilterFieldsByStage;
    uint32_t *foreignTableIdxsByStage;
    _EagleFilterJoin_TertiaryJoinOnRequiredIds_List *tertiaryJoinOnRequiredIdsByStage;

    tableAliasFastHashes              = joinProcessData->tableAliasFastHashes;
    joinOnAssociativeComparisons    = joinProcessData->joinOnAssociativeComparisons;
    foreignAssociativeFieldsByStage = joinProcessData->foreignAssociativeFieldsByStage;
    prevRecordIdsByTable            = joinProcessData->prevRecordIdsByTable;
    joinOnFilters                   = joinProcessData->joinOnFilters;
    joinTypes                       = joinProcessData->joinTypes;
    prevStageTableData              = joinProcessData->prevStageTableData;
    numJoinOnFilterFieldsByStage    = joinProcessData->numJoinOnFilterFieldsByStage;
    tertiaryJoinOnRequiredIdsByStage = joinProcessData->tertiaryJoinOnRequiredIdsByStage;

    EagleTable *table;

    table = joinProcessData->tables[ tableNum ];

    uint64_t thisTableFastHash;

    thisTableFastHash = tableAliasFastHashes[ tableNum ];

    // This is not our table, see if we have any fields to run on this table
    #ifdef DEBUG_FILTER_JOIN
      fprintf(stderr,"\t\t\tRunning tertiary search on filter for stage %d table %d\n", stageNum, tableNum);
    #endif

    EagleTableFieldMap_Item thisTableFields;

    thisTableFields = allStageTableMapJoinOnItems[ stageNum ];

    size_t numFieldsAtThisStage;

    numFieldsAtThisStage = numJoinOnFilterFieldsByStage[ stageNum ] [ tableNum ];

    debug_printf("\t\tTertiary join: on stage %u  table %u has %u fields.\n", stageNum, tableNum, numFieldsAtThisStage );

    if ( numFieldsAtThisStage == 0 )
        return;

    // We aren't the active table, so gather the associative comparison and we will forcibly skip it
    EagleFilter_Comparison *stageAssociativeComparison;

    stageAssociativeComparison = joinOnAssociativeComparisons[ stageNum ];

    EagleQueryComponent_Field_Hashed foreignField;

    foreignField = foreignAssociativeFieldsByStage[ stageNum ];

    // If we are the opposite table on the join, our number of fields will be -= 1 because we are skipping the associative filter
    // TODO: Change this to use the foreign field idx?
    if ( foreignField.tableNameFastHash == tableAliasFastHashes [ tableNum ] )
        numFieldsAtThisStage -= 1;

    if ( numFieldsAtThisStage == 0 )
        return;

    if ( unlikely(prevStageTableData[tableNum] == NULL ))
    {
        prevStageTableData[tableNum] = _eagle_filter_join_get_prevdata( table, & prevRecordIdsByTable[tableNum], thisTableFields );
    }

    record_id_t_list prevRecordIds;

    prevRecordIds = prevRecordIdsByTable [ tableNum ];

    // we do have fields to run on this table, so build the tertiary set of what matched
    record_id_t *origRecordIds;
    size_t       numOrigRecordIds;

    origRecordIds = RECORD_ID_LIST_ALL(prevRecordIds);
    numOrigRecordIds = RECORD_ID_LIST_SIZE(prevRecordIds);

    record_id_t *requiredTertiaryRecordIds;
    size_t       numRequiredTertiaryRecordIds;

    EagleFilter *joinOnFilter;

    joinOnFilter = joinOnFilters[stageNum];

    bool usePrevData;

    usePrevData = false; //!isNewestStage;

    bool forceUnique;

    forceUnique = true;

    bool didJoin = false;

    debug_printf("ABOUT TO JOIN ON IDS FOR TABLE %d\n", tableNum);

    EagleJoin_JoinType thisStageJoinType;

    thisStageJoinType = stageNum > 0 ? joinTypes[stageNum - 1] : EAGLE_JOIN_TYPE_INNER;

    record_id_t_list nullAllRecordIds[ stageNum ];

    memset(nullAllRecordIds, 0x0, sizeof(record_id_t_list) * stageNum );

    uint64_t thisTableNameFastHash;

    thisTableNameFastHash = tableAliasFastHashes[ tableNum ];

    requiredTertiaryRecordIds = _eagle_filter_join_evaluate_record_ids_group( table, thisTableNameFastHash, tableAliasFastHashes,
                                    stageNum, //stageNum
                                    thisStageJoinType,
                                    forceUnique, usePrevData, // forceUnique, onlyUsePrevData
                                    prevStageTableData, allStageTableMapJoinOnItems,
                                    joinOnFilter->group, EAGLEFILTER_MERGE_TYPE_NONE,
//                                        leftRecordIds, numLeftRecordIds,
//                                            RECORD_ID_LIST_ALL( allRecordIds[tableNum] ), RECORD_ID_LIST_SIZE( allRecordIds[tableNum]),
                                                NULL, 0, nullAllRecordIds, // no other ids
//                                        & allRecordIds[ tableNum ],
                                    stageAssociativeComparison, // Skip this stage's associative comparison, we only care about other fields
                                    &numRequiredTertiaryRecordIds, &didJoin
    );
    for ( uint32_t i=0; i < stageNum; i++ )
    {
        record_id_t_list_free( nullAllRecordIds[i] );
    }

    debug_printf("SETTING %lu REQUIRED TERTIARY IDS IDS FOR TABLE %d\n", numRequiredTertiaryRecordIds, tableNum);

    _EagleFilterJoin_TertiaryJoinOnRequiredIds *allTertiaryJoinOnRequiredIds;
    _EagleFilterJoin_TertiaryJoinOnRequiredIds *thisTableTertiaryRequiredIds;
    _EagleFilterJoin_TertiaryJoinOnRequiredIds_List *tertiaryRequiredIdsListForStage;

    tertiaryRequiredIdsListForStage = & tertiaryJoinOnRequiredIdsByStage[ stageNum ];

    if ( tertiaryRequiredIdsListForStage->allTertiaryJoinOnRequiredIds == NULL )
    {
        // TODO: Free this
        allTertiaryJoinOnRequiredIds = tertiaryRequiredIdsListForStage->allTertiaryJoinOnRequiredIds = je_malloc( sizeof(_EagleFilterJoin_TertiaryJoinOnRequiredIds) * joinProcessData->numTables ); // Can this be stageNum?
        tertiaryRequiredIdsListForStage->numTablesWithTertiaries = 1;

        thisTableTertiaryRequiredIds = & allTertiaryJoinOnRequiredIds[0];

        thisTableTertiaryRequiredIds->tableNum = tableNum;
    }
    else
    {

        allTertiaryJoinOnRequiredIds = tertiaryRequiredIdsListForStage->allTertiaryJoinOnRequiredIds;

        thisTableTertiaryRequiredIds = & allTertiaryJoinOnRequiredIds[ tertiaryRequiredIdsListForStage->numTablesWithTertiaries++ ];
        thisTableTertiaryRequiredIds->tableNum = tableNum;

    }


    debug_printf("Added %lu required ids for table %d at stage %d\n", numRequiredTertiaryRecordIds, tableNum, stageNum );
    thisTableTertiaryRequiredIds->requiredIdsForTertiaryJoinSet = eagleset_positiveunique64_map_create( requiredTertiaryRecordIds, numRequiredTertiaryRecordIds );


}


bool eagle_filter_join_process_stage_get_ids( EagleFilterJoin_ProcessData *joinProcessData, uint32_t stageNum )
{

    EagleDB *eagleDB;
    EagleTable **tables;
    EagleFilter **stageFilters;
    EagleFilter **joinOnFilters;
    uint64_t    *tableAliasFastHashes;
    EagleJoin_JoinType *joinTypes;
    EagleTableFieldMap **filterTableFieldMapsWhere;
    EagleTableFieldMap **filterTableFieldMapsJoinOn;
    record_id_t_list    *prevRecordIdsByTable;
    EagleSearchResult   **prevStageTableData;
    EagleSearchResult   **prevJoinOnTableData;
    uint32_t             *numWhereFilterFieldsByStage;

    EagleFilter_Comparison **joinOnAssociativeComparisons;
    EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage;

    uint32_t *foreignTableIdxsByStage;

    _EagleFilterJoin_TertiaryJoinOnRequiredIds_List *tertiaryJoinOnRequiredIdsByStage;

    EagleFilterJoin_ProcessData lclProcessData = *joinProcessData;

    eagleDB = lclProcessData.eagleDB;
    tables  = lclProcessData.tables;
    stageFilters = lclProcessData.stageFilters;
    joinOnFilters = lclProcessData.joinOnFilters;
    tableAliasFastHashes = lclProcessData.tableAliasFastHashes;
    joinTypes = lclProcessData.joinTypes;
    filterTableFieldMapsWhere = lclProcessData.filterTableFieldMapsWhere;
    filterTableFieldMapsJoinOn = lclProcessData.filterTableFieldMapsJoinOn;
    prevRecordIdsByTable = lclProcessData.prevRecordIdsByTable;
    prevStageTableData   = lclProcessData.prevStageTableData;
    prevJoinOnTableData = lclProcessData.prevJoinOnTableData;
    tertiaryJoinOnRequiredIdsByStage = lclProcessData.tertiaryJoinOnRequiredIdsByStage;
    numWhereFilterFieldsByStage = lclProcessData.numWhereFilterFieldsByStage;

    joinOnAssociativeComparisons = lclProcessData.joinOnAssociativeComparisons;
    foreignAssociativeFieldsByStage = lclProcessData.foreignAssociativeFieldsByStage;

    foreignTableIdxsByStage = lclProcessData.foreignTableIdxsByStage;

    #ifdef DEBUG_FILTER_JOIN
      fprintf(stderr, "\tIN STAGE %u\n", stageNum );
    #endif

    bool isFinalStage;

    isFinalStage = (lclProcessData.numTables - 1) == stageNum;

    #ifdef DEBUG_FILTER_JOIN
      fprintf(stderr, "isFinalStage? %d\n\tnumTables - 1 =%d == stageNum=%d ?\n", isFinalStage, lclProcessData.numTables - 1, stageNum );

      fflush(stderr);
    #endif

    record_id_t_list *recordIdsByTable;

    uint32_t totalNumTables;

    // Our result will contain stageNum + 1 total elements, one for each table.
    totalNumTables = stageNum + 1;

    recordIdsByTable = je_calloc( totalNumTables, sizeof(record_id_t_list) );

    record_id_t_list origRecordIdsByTable[ totalNumTables ];


    // TODO: Can we have the old NULL path available for when we don't need fetch all ids first?

    record_id_t_list allRecordIds[totalNumTables];

    int32_t tableNum;


    for (tableNum=0; tableNum < stageNum; tableNum++ )
    {
        allRecordIds[tableNum] = prevRecordIdsByTable[ tableNum ];

        if ( RECORD_ID_LIST_IS_NULL( allRecordIds[tableNum] ) )
            allRecordIds[tableNum] = eagletable_get_all_record_ids( tables[tableNum]);

        recordIdsByTable[tableNum] = allRecordIds[tableNum];

        origRecordIdsByTable[tableNum] = recordIdsByTable[tableNum];
     }

    recordIdsByTable[stageNum] = allRecordIds[stageNum] = origRecordIdsByTable[tableNum] = eagletable_get_all_record_ids( tables[stageNum] );


//    recordIdsByTable[stageNum] = allRecordIds[stageNum] = eagletable_get_all_record_ids( tables[stageNum] );

/*    for ( tableNum = stageNum; tableNum < totalNumTables; tableNum++ )
    {
        allRecordIds[tableNum] = eagletable_get_all_record_ids( tables[tableNum] );
    }
*/

    EagleTableFieldMap_Item *stageTableMapWhereItems;

    prevStageTableData[stageNum] = NULL;
    prevJoinOnTableData[stageNum] = NULL;

    if ( stageNum == 0 )
    {
//        prevStageTableData[0] = NULL;
//        prevJoinOnTableData[0] = NULL;

        stageTableMapWhereItems = NULL;

    }
    else
    {

        // Free all previous data
        /*for ( size_t i=0; i < stageNum; i++ )
        {
            if ( prevStageTableData[i] != NULL )
            {
                eagle_search_result_free( prevStageTableData[i] );
                prevStageTableData[i] = NULL;
            }
        }*/

        // TODO: replace this with a function when it is safe to do so
        stageTableMapWhereItems = alloca( sizeof(EagleTableFieldMap_Item) * (stageNum+1) );

        uint64_t foreignTableIdx;

        foreignTableIdx = foreignTableIdxsByStage [ stageNum ];


        uint64_t foreignTableFastHash;
        size_t numFetchedRecords;

        foreignTableFastHash = tableAliasFastHashes[foreignTableIdx];

        EagleTableFieldMap_Item foreignTableFields;

        foreignTableFields = eagle_tablefield_map_get_all_for_table( filterTableFieldMapsWhere[foreignTableIdx], foreignTableFastHash );


        // Change all the fillTheseFieldIdxs to be linear, since we are only having results from one table at a time
        for ( uint32_t i=0; i < foreignTableFields.numFields; i++ )
        {
            debug_printf("Version 1: table %d field at index %lu is: %lu\n", tableNum, i, foreignTableFields.fieldNameFastHashes[i]);
            foreignTableFields.fillTheseFieldIdxs[i] = i;
        }

        stageTableMapWhereItems[ foreignTableIdx ] = foreignTableFields;

        debug_printf("On stage %d foreignTableIdx is %lu and prevStageTableData[foreignTableIdx] = %p\n", stageNum, foreignTableIdx, prevStageTableData[foreignTableIdx] );

        if ( prevStageTableData[ foreignTableIdx ] == NULL ) // This can be eliminated if we have a count of associated fields in the where
        {

            debug_printf("tableNum %lu allRecordIds is %p size %lu\n", foreignTableIdx, & allRecordIds[foreignTableIdx], RECORD_ID_LIST_SIZE( allRecordIds[foreignTableIdx]));

            if ( foreignTableFields.numFields > 0 ) // TODO: Check the number of associated fields, not the number of total fields.
            {
                prevStageTableData[foreignTableIdx] = _eagle_filter_join_get_prevdata( tables[foreignTableIdx], & allRecordIds[foreignTableIdx], foreignTableFields );
                RECORD_ID_LIST_SIZE( recordIdsByTable[ foreignTableIdx ] ) = RECORD_ID_LIST_SIZE( allRecordIds[foreignTableIdx] );
            }
            else
                prevStageTableData[ foreignTableIdx ] = NULL;
        }

    }

 //   fprintf(stderr, "Done loop 1\n");

    // Hello: Okay, at this point we have all previous fields and our list of fields. We need to run through each level of query for each table, replacing field values with __in / __notin filters using the data from our gathered results


    bool emptyResult = false;

    int32_t filterNum;

    filterNum = stageNum;


    EagleTable *table;
    EagleFilter *filter;

    bool didJoin = false;

    filter = stageFilters [ filterNum ];

    int32_t maxMultiRun;

    EagleTableFieldMap *thisStageTableFieldMap;

    thisStageTableFieldMap = filterTableFieldMapsWhere[ filterNum ];

    bool isNewestStage;

    isNewestStage = ! ( filterNum - stageNum );

    EagleJoin_JoinType thisStageJoinType;

    thisStageJoinType = filterNum > 0 ? joinTypes[filterNum - 1] : EAGLE_JOIN_TYPE_INNER;

    if ( stageNum == 2 )
    {
        debug_printf("HERE\n");
    }

    for ( tableNum = filterNum; tableNum >= 0; tableNum-- )
    {
        #ifdef DEBUG_FILTER_JOIN
          fprintf(stderr, "Stage %d: Coming in with %lu record ids for table %d\n", stageNum, RECORD_ID_LIST_SIZE( allRecordIds[tableNum]) , tableNum);
          if ( prevStageTableData && prevStageTableData[ tableNum ] )
              fprintf(stderr, "Search result is %lu rows\n", prevStageTableData[ tableNum ]->numRows );
        #endif

//            int32_t filterNum = stageNum;

        #ifdef DEBUG_FILTER_JOIN
          fprintf(stderr, "Stage %lu: Filter %lu tableNum %lu\n", stageNum, filterNum, tableNum );
        #endif
        table = tables[ tableNum ];
        uint64_t thisTableFastHash;
        thisTableFastHash = tableAliasFastHashes[tableNum];

        size_t numMatchedRecordIds = 0;
        record_id_t *matchedRecordIds = NULL;

        bool forceUnique = true; //!isFinalStage;

        bool loadedNewRecordIds;

        // Check if we have anything to do in this query. If not, skip this table. (3rd table joins on first, second doesn't need to run, for example)
        EagleTableFieldMap_Item thisTablesFieldsInStage;

        thisTablesFieldsInStage = eagle_tablefield_map_get_all_for_table( thisStageTableFieldMap, thisTableFastHash );

        if ( thisTablesFieldsInStage.numFields == 0 )
        {
            debug_printf("Skipping table %d on stage %d, no fields.\n", tableNum, filterNum );
            //continue;
            goto __no_filter;
        }


        if ( likely(filter) )
        {

            bool usePrevData;

            usePrevData = false; //!isNewestStage;

//                if ( ! forceUnique && tableNum == 0 && filterNum != 0 )
//                    forceUnique = true;
/*
            if ( !isFinalStage || tableNum == filterNum)
            {
                forceUnique = true;
//                    usePrevData = false;


            }
            else
            {
                forceUnique = false;
//                    forceUnique = !isFinalStage;
            }

//                forceUnique = !isFinalStage;
*/
            if ( unlikely(filter->filterType == EAGLEFILTER_TYPE_COMPARISON ) )
            {
                // Just one comparison

                matchedRecordIds = _eagle_filter_join_evaluate_record_ids_comparison( table, tableAliasFastHashes[tableNum], tableAliasFastHashes,
                                                filterNum, thisStageJoinType,
                                                prevStageTableData, stageTableMapWhereItems,
                                                filter->comparison,
                                                forceUnique, //  make values unique
                                                usePrevData, // only use prevData when not newest stage
                                                RECORD_ID_LIST_ALL( allRecordIds[tableNum] ), RECORD_ID_LIST_SIZE( allRecordIds[tableNum]),
                                                & allRecordIds[ tableNum ], &numMatchedRecordIds, &didJoin
                );

            }
            else if ( likely(filter->filterType == EAGLEFILTER_TYPE_GROUP ) )
            {
                // Apply the merge group, recursively. Make sure we use AND so we don't accidently draw from the table list of total record ids. TODO: Audit that this wouldn't happen anyway, and verify that allRecordIds is actually used where it matters

/*                    if ( stageNum == 1 )
                {
                    puts("STAGE 1\n");
                }
*/
                record_id_t *leftRecordIds = NULL;
                size_t       numLeftRecordIds = 0;

//                    if ( tableNum != filterNum )
//                    {
                    leftRecordIds = RECORD_ID_LIST_ALL( allRecordIds[tableNum] );
                    numLeftRecordIds = RECORD_ID_LIST_SIZE( allRecordIds[tableNum ]);

//                    }


                matchedRecordIds = _eagle_filter_join_evaluate_record_ids_group( table, tableAliasFastHashes[tableNum], tableAliasFastHashes,
                                                filterNum, //stageNum
                                                thisStageJoinType,
                                                forceUnique, usePrevData, // forceUnique, onlyUsePrevData
                                                prevStageTableData, stageTableMapWhereItems,
                                                filter->group, EAGLEFILTER_MERGE_TYPE_NONE,
                                                leftRecordIds, numLeftRecordIds,
    //                                            RECORD_ID_LIST_ALL( allRecordIds[tableNum] ), RECORD_ID_LIST_SIZE( allRecordIds[tableNum]),
//                                                    NULL, 0,
                                                & allRecordIds[ tableNum ],
                                                NULL, // skipThisFilter, NULL we are running them all
                                                &numMatchedRecordIds, &didJoin
                );
                //fprintf(stderr, "didJoin is %d\n", didJoin);
            }

            #ifdef DEBUG_FILTER_JOIN
              fprintf(stderr, "\tMatched %lu record ids.\n", numMatchedRecordIds );
            #endif

            if ( numMatchedRecordIds == 0 )
            {
                goto __empty_result;
            }


            loadedNewRecordIds = true;


        }
        else
        {

            __no_filter:
            debug_printf("IN NO FILTER!\n");

            #ifdef DEBUG_FILTER_JOIN
              fprintf(stderr, "NO FILTER!\n");
            #endif

            if ( RECORD_ID_LIST_IS_NULL( allRecordIds[tableNum ] ) )
                allRecordIds[tableNum] = eagletable_get_all_record_ids(table);

            // filter is null, so just assign us to all record ids at this stage
            recordIdsByTable[ tableNum ] = allRecordIds[tableNum];

            numMatchedRecordIds = RECORD_ID_LIST_SIZE( recordIdsByTable[tableNum] );

            matchedRecordIds = RECORD_ID_LIST_ALL( recordIdsByTable[ tableNum] );
            #ifdef DEBUG_FILTER_JOIN
              fprintf(stderr, "\tPULLING ALL RECORD ID LIST, size %lu\n", numMatchedRecordIds);
            #endif

            loadedNewRecordIds = false;

        }

        // If our record ids changed ( can we better determine this than we ran a query?), reload prev data.
        if ( (likely(loadedNewRecordIds ) ))
        {
            record_id_t_list newRecordIdsForThisTable;

            newRecordIdsForThisTable = record_id_t_list_create( matchedRecordIds, numMatchedRecordIds );

            if ( prevStageTableData[tableNum] != NULL )
            {
                EagleSearchResult *newFieldData;

                EagleSet_PositiveUnique64_AddlDataMap *oldIdToIndexSet;

                oldIdToIndexSet = eagle_filter_join_build_old_id_to_index_set( origRecordIdsByTable[tableNum] );

                // Does this work if a WHERE filter contains an OR that expands the list? Is that possible? Like stage 1 shrinks from all, stage2 expands back towards all
                newFieldData = _eagle_filter_join_create_subset_searchresult( prevStageTableData[ tableNum ], newRecordIdsForThisTable, oldIdToIndexSet);

                eagle_search_result_free( prevStageTableData[tableNum ] );
                prevStageTableData[tableNum] = newFieldData;

                eagleset_positiveunique64_addldata_map_destroy( oldIdToIndexSet );

            }

            if ( RECORD_ID_LIST_ALL(recordIdsByTable[ tableNum] ) != RECORD_ID_LIST_ALL(allRecordIds[tableNum] ) )
                record_id_t_list_free( recordIdsByTable[ tableNum ] );

            recordIdsByTable[ tableNum ] = newRecordIdsForThisTable;
            origRecordIdsByTable[ tableNum ] = newRecordIdsForThisTable;

            #ifdef DEBUG_FILTER_JOIN
            #if 0

            for( size_t i=0; i < numMatchedRecordIds; i++ )
            {
                fprintf(stderr, "\t\t%d record id is = %lu\n", i, matchedRecordIds[i] );
                fflush(stderr);
            }
            #endif
            #endif

            if ( ! RECORD_ID_LIST_IS_NULL( allRecordIds[ tableNum ] ) )
            {
                record_id_t_list_free( allRecordIds[ tableNum ] );
            }
            allRecordIds[tableNum] = recordIdsByTable[ tableNum ];

            #ifdef DEBUG_FILTER_JOIN
              fprintf(stderr, " after filter, tableNum %u now has %lu ids\n", tableNum, numMatchedRecordIds);

              fprintf(stderr, "Refreshing prevData for tableNum %u\n", tableNum);
            #endif


/*            if ( tableNum == 0 && prevStageTableData[0] == NULL )
            {

                prevStageTableData[0] = _eagle_filter_join_get_prevdata( table, & allRecordIds[0], thisTablesFieldsInStage );
                RECORD_ID_LIST_SIZE( recordIdsByTable[ 0 ] ) = RECORD_ID_LIST_SIZE( allRecordIds[0] );

    //            if ( tableNum == 0 )
    //                prevJoinOnTableData[0] = prevStageTableData[0];


            }
*/
// MARK: here{
        }

        #ifdef DEBUG_FILTER_JOIN
        if ( isFinalStage )
        {
            fprintf(stderr, "\t\tYYY: in final stage, tableNum = %d  filterNum = %d\n", tableNum, filterNum);

            fprintf(stderr, "\t\t  tableNum > 0 ? %d\n", tableNum > 0 );
            fprintf(stderr, "\t\t  tableNum != filterNum ? %d\n", tableNum != filterNum );
        }
        #endif

        #ifdef DEBUG_FILTER_JOIN
          fprintf(stderr, "\n\nXXX: Matched %lu record ids for tableNum %lu on filter num %lu\n\n", numMatchedRecordIds, tableNum, filterNum);
        //fflush(stdout);
        #endif


        // TODO: Move this conditional up:
        if ( numMatchedRecordIds == 0 )
        {
            emptyResult = true;
            // TODO: Why isn't this goto __empty_result ?
            break;
        }

    } // foreach table < filter

    //fprintf(stderr, "Done loop 2\n");

    if ( unlikely(emptyResult == true ) )
    {
__empty_result:
        for ( int32_t tableNum = stageNum; tableNum >= 0; tableNum -- )
        {
            if ( ! RECORD_ID_LIST_IS_NULL ( recordIdsByTable [ tableNum ] ) )
            {
                je_free( RECORD_ID_LIST_ALL( recordIdsByTable [ tableNum ] ) );
            }
            else
            {
                break; // Nothing past this point
            }

        }

        je_free ( recordIdsByTable );

        joinProcessData->prevRecordIdsByTable = NULL;

        return false;
    }

    if ( prevRecordIdsByTable )
    {
        // Handled during filtering when freeing allRecordIds
/*        for ( int32_t tableNum = stageNum - 1; tableNum >= 0; tableNum-- )
        {
            if ( ! RECORD_ID_LIST_IS_NULL ( prevRecordIdsByTable[ tableNum ] ) )
            {
                je_free( RECORD_ID_LIST_ALL( prevRecordIdsByTable[ tableNum ] ) );
            }
            else
            {
                break;
            }
        }
*/
        je_free(prevRecordIdsByTable);

    }

    joinProcessData->prevRecordIdsByTable = recordIdsByTable;

    return true;

}

typedef struct
{
    record_id_t_list *recordIdLists;
    size_t            numRecordIdLists;
    size_t            maxRecordIdLists;

} record_id_t_lists;


static record_id_t_lists RECORD_ID_LISTS_NULL = { .recordIdLists=NULL, .numRecordIdLists=0, .maxRecordIdLists = 0 };


static bool _eagle_filter_join_expand_row_stage__tertiaryFilterMatches( uint32_t thisStageNum, record_id_t potentialMatch, record_id_t  *curRecordIdList, _EagleFilterJoin_TertiaryJoinOnRequiredIds_List requiredTertiaryJoinsByThisStage)
{
    debug_printf("\t\tStage [ %u ] Testing ON TERTIARY filters for potential matched id: %lu\n", thisStageNum, potentialMatch );

    // Next, ensure that the current row matches any tertiary filters by other tables
    for ( uint32_t i=0; i < requiredTertiaryJoinsByThisStage.numTablesWithTertiaries; i++ )
    {
        _EagleFilterJoin_TertiaryJoinOnRequiredIds theseJoinOnRequiredIds;

        theseJoinOnRequiredIds = requiredTertiaryJoinsByThisStage.allTertiaryJoinOnRequiredIds[i];

        uint32_t tertiaryTableNum;

        tertiaryTableNum = theseJoinOnRequiredIds.tableNum;

        bool didMatchAllowedId;

        didMatchAllowedId = eagleset_positiveunique64_map_contains( theseJoinOnRequiredIds.requiredIdsForTertiaryJoinSet, curRecordIdList[ tertiaryTableNum ] );

        if ( ! didMatchAllowedId )
        {
            debug_printf("\t\t  FALSE, Tertiary ID failed for tertiary table %d\n", tertiaryTableNum );
            return false;
        }
    }

    debug_printf("\t\t  TRUE, ON filter has matched.\n");

    return true;
}


typedef struct
{
    record_id_t_list  *prevRecordIdsByTable;
    size_t             numTables;
    uint32_t           *foreignTableIdxsByStage;
    EagleJoin_JoinType *joinTypes;
    _EagleFilterJoin_TertiaryJoinOnRequiredIds_List *tertiaryJoinOnRequiredIdsByStage;

    record_ids_association_info      * recordIdsAssociationInfoByStage;
    EagleSet_PositiveUnique64_AddlDataMap **recordIdToIdxMapByStage;
    EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage;
    record_id_t              *curRecordIdIdxList;
    record_id_t              *curRecordIdList;
    record_id_t_list         *outNewMainRecordIds;
    size_t                   *outNumRows;

} EagleFilterJoin_ExpandRowStage_Data;

typedef struct
{
    uint32_t stageNum;
    record_id_t *nextMatchedIds;
    size_t      *nextMatchedIdIdxs;
    size_t      numNextMatchedIds;

    size_t      nextUseIdx;

    bool        didLoadNext;

} _ExpandRowStageFrame;

static record_id_t ** _eagle_filter_join_expand_row_stage( EagleFilterJoin_ProcessData *joinProcessData, record_ids_association_info *recordIdsAssociationInfoByStage, 
        EagleSet_PositiveUnique64_AddlDataMap **recordIdToIdxMapByStage, EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage, record_id_t_list *outNewMainRecordIds, size_t *outNumRows )
{
    // MARK: start

    record_id_t ** recordIdsPerRow;

    record_id_t_list    *prevRecordIdsByTable;
    uint32_t numTables;
    uint32_t *foreignTableIdxsByStage;
    EagleJoin_JoinType *joinTypes;

    prevRecordIdsByTable = joinProcessData->prevRecordIdsByTable;
    numTables = joinProcessData->numTables;

    foreignTableIdxsByStage = joinProcessData->foreignTableIdxsByStage;
    _EagleFilterJoin_TertiaryJoinOnRequiredIds_List *tertiaryJoinOnRequiredIdsByStage;

    tertiaryJoinOnRequiredIdsByStage = joinProcessData->tertiaryJoinOnRequiredIdsByStage;

    joinTypes = joinProcessData->joinTypes;


    record_id_t_list origMainRecordIds;

    origMainRecordIds = prevRecordIdsByTable[0];

    record_id_t_list newMainRecordIds;
    size_t           newNumMainRecordIds = 0;
    size_t           newMainRecordIdsSize;

    newMainRecordIdsSize = RECORD_ID_LIST_SIZE(origMainRecordIds) * 2; // TODO: Pass this value or refactor who creates the variable instead of copying the size

    RECORD_ID_LIST_ALL(newMainRecordIds)   = je_malloc( sizeof(record_id_t) * newMainRecordIdsSize );

    RECORD_ID_LIST_SIZE(newMainRecordIds) = 0;

    recordIdsPerRow = je_malloc( sizeof(record_id_t *) * newMainRecordIdsSize);

    _ExpandRowStageFrame stack[numTables + 1]; // +1 ?

    size_t stackSize = 0;



    record_id_t *allStageMatchedRecordIdsLists[ numTables ];
    size_t      *allStageMatchedRecordIdIdxsLists[ numTables ];
    size_t       allStageMatchedRecordIdsListsSize[numTables];

    for ( uint32_t tableNum=1; tableNum < numTables; tableNum++ )
    {
        allStageMatchedRecordIdsLists[ tableNum ] = je_malloc( sizeof(record_id_t) * 4 );
        allStageMatchedRecordIdIdxsLists[ tableNum ] = je_malloc( sizeof(record_id_t) * 4 );
        allStageMatchedRecordIdsListsSize[ tableNum ] = 4;
    }

    record_id_t              *curRecordIdIdxList;
    record_id_t              *curRecordIdList;

    curRecordIdIdxList = alloca( sizeof(record_id_t) * numTables );
    curRecordIdList = alloca( sizeof(record_id_t) * numTables );


    stack[stackSize++] = (_ExpandRowStageFrame){ .stageNum = 0, .nextMatchedIds=RECORD_ID_LIST_ALL(origMainRecordIds),  .nextMatchedIdIdxs=NULL, .numNextMatchedIds=RECORD_ID_LIST_SIZE(origMainRecordIds), .didLoadNext=false, .nextUseIdx=0 };

    uint32_t thisStageNum;

    while (stackSize > 0)
    {
        _ExpandRowStageFrame *framePtr = & stack[stackSize - 1];
        _ExpandRowStageFrame frame = *framePtr;

        thisStageNum = frame.stageNum;

        // Check if we have finished everything in this frame
        if ( frame.nextUseIdx >= frame.numNextMatchedIds )
        {
            if ( likely(frame.didLoadNext) )
            {
    //            je_free(frame.nextMatchedIds);
    //            je_free(frame.nextMatchedIdIdxs);
            }
            stackSize -= 1;
            continue;
        }


        if ( unlikely(thisStageNum == 0 ))
        {
            // We are on main stage. Grab the next main id, and start descending the stack
            curRecordIdList[0] = RECORD_ID_LIST_ITEM( origMainRecordIds, frame.nextUseIdx );
            curRecordIdIdxList[0] = frame.nextUseIdx;

            framePtr->nextUseIdx += 1;

            stack[stackSize++] = (_ExpandRowStageFrame){ .stageNum = 1, .nextMatchedIds=curRecordIdList,  .nextMatchedIdIdxs=curRecordIdIdxList, .numNextMatchedIds=1, .didLoadNext=false, .nextUseIdx=0 };
            continue;
        }

        curRecordIdList[ thisStageNum - 1 ] = frame.nextMatchedIds[ frame.nextUseIdx ];
        curRecordIdIdxList[ thisStageNum - 1 ] = frame.nextMatchedIdIdxs[ frame.nextUseIdx ];

        framePtr->nextUseIdx += 1;


        // Clear ids after this stage index (TODO do we need to do this?)
//        memset( & curRecordIdList[ thisStageNum], 0x0, sizeof(record_id_t) * (numTables - thisStageNum) );

        EagleJoin_JoinType thisJoinType;

        thisJoinType = joinTypes[thisStageNum - 1];

        EagleQueryComponent_Field_Hashed foreignFieldForStage;

        foreignFieldForStage = foreignAssociativeFieldsByStage[ thisStageNum ];

        uint64_t foreignFieldNameFastHash;
        uint64_t foreignTableNameFastHash;

        foreignFieldNameFastHash = foreignFieldForStage.fieldNameFastHash;
        foreignTableNameFastHash = foreignFieldForStage.tableNameFastHash;

        uint32_t foreignTableIdx;

        foreignTableIdx = foreignTableIdxsByStage[ thisStageNum ];

        record_id_t *nextRecordIdsIdxs;
        size_t       numNextRecordIdsIdxs;

        record_id_t foreignRecordIdIdx;
        record_id_t foreignRecordId;

        foreignRecordIdIdx = curRecordIdIdxList[ foreignTableIdx  ]; // TODO: A real foreign association, not just assume each level is stacked
        foreignRecordId    = curRecordIdList[ foreignTableIdx ];

        debug_printf("  foreignRecordId is %lu\nforeignRecordIdIdx is %lu\n", foreignRecordId, foreignRecordIdIdx );

        if ( thisJoinType == EAGLE_JOIN_TYPE_INNER )
        {

            if ( foreignRecordId == 0 )
            {
                //fprintf(stderr, "\tJOIN ON STAGE %lu foreign table %lu id is 0, dropping row.\n", thisStageNum, foreignTableIdx);
                continue;
            }

    #if 0
            for ( size_t i=1; i < thisStageNum; i++ )
            {
                if ( curRecordIdList[ i ] == 0 )
                    // INNER attempts to match on a NULL left. No results.
                    return;
            }
    #endif
        }
        #ifdef DEBUG_FILTER_JOIN
          static int timesHere = 0;
          timesHere++;
        #endif

        record_ids_association_info thisStageAssociationInfo;

        thisStageAssociationInfo = recordIdsAssociationInfoByStage[ thisStageNum ];

        record_id_t  *theseMatchedIds;
        size_t        numAssociatedIds;

        theseMatchedIds = thisStageAssociationInfo.assocValueIdxToMatchedIds[ foreignRecordIdIdx ];

        if ( likely(theseMatchedIds ))
            numAssociatedIds = thisStageAssociationInfo.numMatchedIdsByValueIdx[ foreignRecordIdIdx ];
        else
            numAssociatedIds = 0;

        debug_printf("XXX: numAssociatedIds is %lu\n", numAssociatedIds );

        bool          matchedAnyLocalIds;


        static record_id_t NO_IDS[1] = { 0 };

        #ifdef DEBUG_FILTER_JOIN

          fprintf(stderr, "Times here: %d\n", timesHere);
          fprintf(stderr, "Stage: %d\n", thisStageNum);
          fflush(stderr); // flush because we switch from fprintf to pt_print here

          pt_print_stderr(PT_STATSTR("\tCurrent id list is: "));
          for ( uint32_t i=0; i < thisStageNum; i++ )
          {
              pt_print_stderr(PT_UINT64( curRecordIdList[i] ), PT_STATSTR(", ") );
          }
          pt_print_stderr(PT_STATSTR("\n\t\tIndexes at: "));
          for ( uint32_t i=0; i < thisStageNum; i++ )
          {
              pt_print_stderr(PT_UINT64( curRecordIdIdxList[i] ), PT_STATSTR(", ") );
          }
          pt_print_stderr(PT_STATSTR("\n\n"));

          if ( timesHere == 186 )
          {
              fprintf(stderr, "At 142.\n");
          }

        #endif

        matchedAnyLocalIds = !!( theseMatchedIds != NULL );

        #ifdef DEBUG_FILTER_JOIN
          fprintf(stderr, "\tMatched %lu ids\n", numAssociatedIds);
        #endif

        if ( !matchedAnyLocalIds )
        {

            if ( thisJoinType == EAGLE_JOIN_TYPE_INNER )
            {
                debug_printf("\tDid not match any association, dropping row for stage=%d on %d id=%lu.\n", thisStageNum, foreignTableIdxsByStage[thisStageNum], foreignRecordId);
                continue;
            }

            debug_printf("\tDid not match any association, nulling row for stage=%d on %d id=%lu.\n",  thisStageNum, foreignTableIdxsByStage[thisStageNum], foreignRecordId);

            theseMatchedIds = NO_IDS;

            numAssociatedIds = 1;

            debug_printf("\t\tLEFT Join at stage %d, continuing to set a 0 id\n", thisStageNum);


    #if 0
            if ( thisJoinType != EAGLE_JOIN_TYPE_OUTER_LEFT && thisJoinType != EAGLE_JOIN_TYPE_OUTER_RIGHT )
            {
                #ifdef DEBUG_FILTER_JOIN
                  fprintf(stderr, "\t\tNo ids, INNER JOIN, Dropping row.\n");
                #endif
                return;
            }

            // Left join
            if ( thisJoinType == EAGLE_JOIN_TYPE_OUTER_LEFT )
            {
            }
    #endif
        }

        _EagleFilterJoin_TertiaryJoinOnRequiredIds_List requiredTertiaryJoinsByThisStage;

        requiredTertiaryJoinsByThisStage = tertiaryJoinOnRequiredIdsByStage[ thisStageNum ];

        record_id_t *matchedRecordIdsList;
        size_t numMatchedRecordIdsList;

        record_id_t *matchedRecordIdIdxsList;

        numMatchedRecordIdsList = 0;

        EagleSet_PositiveUnique64_AddlDataMap * recordIdToIdxMap;

        recordIdToIdxMap = recordIdToIdxMapByStage[ thisStageNum ];

        // TODO: Instead of iterating over the union combined ids, iterate over the raw association IDS, form our logic, and finally NULL if matchedWhere or drop row if ! matchedWhere

        if ( matchedAnyLocalIds == true )
        {

            if ( unlikely( numAssociatedIds > allStageMatchedRecordIdsListsSize[ thisStageNum ] ) )
            {
                size_t newMax;
                newMax = numAssociatedIds + 4;

                allStageMatchedRecordIdsLists[ thisStageNum ] = je_realloc( allStageMatchedRecordIdsLists[ thisStageNum ], sizeof(record_id_t) * newMax );
                allStageMatchedRecordIdIdxsLists[ thisStageNum ] = je_realloc( allStageMatchedRecordIdIdxsLists[ thisStageNum ], sizeof(size_t) * newMax );
                allStageMatchedRecordIdsListsSize[ thisStageNum ] = newMax;
            }

            matchedRecordIdsList = allStageMatchedRecordIdsLists[ thisStageNum ];
            matchedRecordIdIdxsList = allStageMatchedRecordIdIdxsLists[ thisStageNum ];
            numMatchedRecordIdsList = 0;

            bool hadANullMatch = false;

            size_t baseIdxOffset;

            baseIdxOffset = theseMatchedIds - thisStageAssociationInfo.recordIds;

            debug_printf(" baseIdxOffset is %lu\n", baseIdxOffset );



            for ( size_t finalMatchIdx=0; finalMatchIdx < numAssociatedIds; finalMatchIdx++ )
            {
                record_id_t thisMatchedId;
                size_t      thisMatchedIdIdx;

                thisMatchedId = theseMatchedIds[ finalMatchIdx ];

                debug_printf("Starting with this matched ID %lu\n", thisMatchedId );

                bool didFindId;

                // NEED TO GET RID OF THIS

                thisMatchedIdIdx = eagleset_positiveunique64_addldata_map_get_addl_data_for_number( recordIdToIdxMap, thisMatchedId );

                debug_printf("\tMatched index as %lu\n", thisMatchedIdIdx );

                didFindId = ! ( thisMatchedIdIdx == EAGLESET_NO_RESULT_SENTINAL );


    #if 1
                if ( !didFindId )
                {
                 //   if ( thisJoinType == EAGLE_JOIN_TYPE_INNER )
                 //   {
                        debug_printf("\t\tNo index match for associated id %lu, skipping row.\n", thisMatchedId );
                        continue;
                 /*   }
                    else
                    {
                        debug_printf("\t\tNo index match for associated id %lu, left join so nulling row.\n");
                        foreignMatchedId = 0;
                        foreignMatchedIdIdx = 0;
                        hadANullMatch = true;
                    }
                  */
                }
    #endif
                #ifdef DEBUG_FILTER_JOIN
                if ( prevRecordIdsByTable[ thisStageNum ].recordIds[thisMatchedIdIdx] != thisMatchedId )
                {
                    fprintf(stderr, "Corrupt index mapping on %d! Expected value at index %lu to be %lu but it was %lu\n",
                                        thisStageNum, thisMatchedIdIdx, thisMatchedId, prevRecordIdsByTable[ thisStageNum ].recordIds[thisMatchedIdIdx]);
                    exit(1);
                }
                #endif

                {
                    bool matchedTertiaryFilter;


                    matchedTertiaryFilter = _eagle_filter_join_expand_row_stage__tertiaryFilterMatches( thisStageNum, thisMatchedId, curRecordIdList, requiredTertiaryJoinsByThisStage );

                    if ( ! matchedTertiaryFilter )
                    {
                        debug_printf("\t\tthis ID %lu did NOT match  tertiary filter\n", thisMatchedId );

                        // IS this right? or do we need to drop all?
                        if ( thisJoinType == EAGLE_JOIN_TYPE_INNER )
                        {
                            debug_printf("\t\t\t%lu Did not match tertiary filter, inner, dropping row.\n", thisMatchedId);
                            continue;
                        }
                        else
                        {
                            if ( hadANullMatch )
                            {
                                debug_printf("\t\t\tAlready have a NULL match on this rowset, skipping more nulls.\n");
                                continue;
                            }
                            hadANullMatch = true;
                            thisMatchedId = 0;
                            thisMatchedIdIdx = 0;
                            debug_printf("\t\t\t%lu Did not match ON filter, left, nulling row.\n", thisMatchedId);
                        }

                    }

                }

                debug_printf("  Passing this ID %lu as matched id # %lu\n", thisMatchedId, numMatchedRecordIdsList );

                matchedRecordIdIdxsList[ numMatchedRecordIdsList ] = thisMatchedIdIdx;
                matchedRecordIdsList[ numMatchedRecordIdsList++ ] = thisMatchedId;
            }

            if ( numMatchedRecordIdsList == 0 )
            {
                continue;
            }
        }
        else
        {
            matchedRecordIdsList = allStageMatchedRecordIdsLists[ thisStageNum ];
            matchedRecordIdIdxsList = allStageMatchedRecordIdIdxsLists[ thisStageNum ];

            matchedRecordIdsList[0] = 0;
            matchedRecordIdIdxsList[0] = 0;

            /* This is a NULL match */
            numMatchedRecordIdsList = 1;
        }

        debug_printf("After ON filtering, we have %lu records.\n", numMatchedRecordIdsList );

        bool isFinalStage;

        isFinalStage = thisStageNum == numTables - 1;


        if ( isFinalStage )
        {

            // This is not right. The excluded check should be done after a successful ON match to further validate the ON for unrelated fields. NULL on left join if failed, otherwise row. discard of inner join.
            // If we are the final stage, add the rows
            if ( RECORD_ID_LIST_SIZE(newMainRecordIds) + numAssociatedIds >= newMainRecordIdsSize )
            {
                size_t newMaxRows;

                newMaxRows = (RECORD_ID_LIST_SIZE(newMainRecordIds) + numAssociatedIds) * 2;

                newMainRecordIds.recordIds = je_realloc( newMainRecordIds.recordIds, sizeof(record_id_t) * newMaxRows);
                recordIdsPerRow = je_realloc( recordIdsPerRow, sizeof(record_id_t *) * newMaxRows );

//                *outRecordIdsPerRow = recordIdsPerRow;

                newMainRecordIdsSize = newMaxRows;

            }

            size_t nextRowNum;
            size_t firstRowNum;

            nextRowNum = RECORD_ID_LIST_SIZE(newMainRecordIds);

            firstRowNum = nextRowNum;

            record_id_t curMainRecordId;

            curMainRecordId = curRecordIdList[0];

            record_id_t previousMatches[ thisStageNum ];


            for ( size_t newRowIdx=0; newRowIdx < numMatchedRecordIdsList; newRowIdx++ )
            {
                size_t thisRowIdx = nextRowNum + newRowIdx;
                RECORD_ID_LIST_ITEM( newMainRecordIds, thisRowIdx ) = curMainRecordId;
            }

            RECORD_ID_LIST_SIZE( newMainRecordIds) = nextRowNum + numMatchedRecordIdsList;



            for ( size_t finalMatchIdx=0; finalMatchIdx < numMatchedRecordIdsList; finalMatchIdx++ )
            {
                record_id_t finalMatchedId;

                finalMatchedId = matchedRecordIdsList[ finalMatchIdx ];

                debug_printf("\t\t  Matched final id: %lu\n", finalMatchedId);

                curRecordIdList[ thisStageNum ] = finalMatchedId;

                recordIdsPerRow[nextRowNum] = je_malloc( sizeof(record_id_t) * (thisStageNum + 1) );

                memcpy( recordIdsPerRow[ nextRowNum ], curRecordIdList, (thisStageNum + 1) * sizeof(record_id_t) );


                debug_printf("\t\tAssociating final record id %lu on table %d row %d\n", finalMatchedId, thisStageNum, nextRowNum );

                nextRowNum++;
            }


//            je_free( frame->nextMatchedIds );
//            je_free( frame->nextMatchedIdIdxs );

//            stackSize--;

/*
            if ( likely(matchedAnyLocalIds ))
            {
                je_free( matchedRecordIdsList );
                je_free( matchedRecordIdIdxsList );
            }
*/

        }
        else
        {

            stack[stackSize++] = (_ExpandRowStageFrame) { .stageNum = thisStageNum + 1, .nextMatchedIds = matchedRecordIdsList, .nextMatchedIdIdxs = matchedRecordIdIdxsList, .numNextMatchedIds = numMatchedRecordIdsList, .didLoadNext=matchedAnyLocalIds };

#if 0
            // If we are not the final stage, move onto the next stage per id idx
            for ( size_t thisMatchIdx=0; thisMatchIdx < numMatchedRecordIdsList; thisMatchIdx++ )
            {
                record_id_t thisMatchedId;
                size_t      thisMatchedIdIdx;

                thisMatchedId = matchedRecordIdsList[ thisMatchIdx ];
                thisMatchedIdIdx  = matchedRecordIdIdxsList[ thisMatchIdx ];
                curRecordIdList[thisStageNum] = thisMatchedId;
                curRecordIdIdxList[thisStageNum] = thisMatchedIdIdx;

                stack[stackSize++] = (_ExpandRowStageFrame){ .stageNum = thisStageNum + 1 };
//                _eagle_filter_join_expand_row_stage( expandRowStageData, thisStageNum + 1, outRecordIdsPerRow );
            }
#endif
        }

    _free_and_exit:

    //    je_free( matchedRecordIdsList );


    }

    for ( uint32_t tableIdx=1; tableIdx < numTables; tableIdx++ )
    {
        je_free(allStageMatchedRecordIdsLists[tableIdx]);
        je_free(allStageMatchedRecordIdIdxsLists[tableIdx]);
    }


    *outNewMainRecordIds = newMainRecordIds;
    *outNumRows = RECORD_ID_LIST_SIZE(newMainRecordIds);

    return recordIdsPerRow;

}


#if 0
static record_id_t ** eagle_filter_join_gather_rows ( EagleFilterJoin_ProcessData *joinProcessData,
                record_ids_association_info *recordIdsAssociationInfoByStage,

                EagleSet_PositiveUnique64_AddlDataMap **recordIdToIdxMapByStage,

                EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage,

                record_id_t_list        *outNewMainRecordIds,
                size_t                  *outNumRows

)
{
    record_id_t_list    *prevRecordIdsByTable;
    uint32_t numTables;
    uint32_t *foreignTableIdxsByStage;



    prevRecordIdsByTable = joinProcessData->prevRecordIdsByTable;
    numTables = joinProcessData->numTables;

    foreignTableIdxsByStage = joinProcessData->foreignTableIdxsByStage;

    record_id_t_list mainRecordIds;
    size_t           numMainRecordIds;
    size_t           maxMainRecordIds;

    record_id_t **recordIdsPerRow;

    mainRecordIds = prevRecordIdsByTable[0];
    numMainRecordIds = RECORD_ID_LIST_SIZE(mainRecordIds);
    maxMainRecordIds = numMainRecordIds * 2;

    outNewMainRecordIds->recordIds   = je_malloc( sizeof(record_id_t) * maxMainRecordIds );
    outNewMainRecordIds->numRecordIds = 0;

    recordIdsPerRow = je_malloc( sizeof(record_id_t *) * maxMainRecordIds );

    record_id_t_list    *matchedIdsRows;
    size_t               numMatchedIdsRows;

    numMatchedIdsRows = 0;


    EagleFilterJoin_ProcessData lclProcessData;

    lclProcessData = *joinProcessData;

    EagleFilterJoin_ExpandRowStage_Data expandRowStageData;

    expandRowStageData = (EagleFilterJoin_ExpandRowStage_Data) { .prevRecordIdsByTable  = lclProcessData.prevRecordIdsByTable,
                                                               .numTables               = lclProcessData.numTables,
                                                               .foreignTableIdxsByStage = lclProcessData.foreignTableIdxsByStage,
                                                               .joinTypes               = lclProcessData.joinTypes,
                                                               .tertiaryJoinOnRequiredIdsByStage = lclProcessData.tertiaryJoinOnRequiredIdsByStage,

                                                                .recordIdsAssociationInfoByStage = recordIdsAssociationInfoByStage,
                                                                .recordIdToIdxMapByStage        = recordIdToIdxMapByStage,
                                                                .foreignAssociativeFieldsByStage = foreignAssociativeFieldsByStage,

                                                                .curRecordIdIdxList          = curRecordIdIdxList,
                                                                .curRecordIdList             = curRecordIdList,
                                                                .outNewMainRecordIds         = outNewMainRecordIds,
                                                                .outNumRows                  = outNumRows
    };


    _eagle_filter_join_expand_row_stage( expandRowStageData, 0, &recordIdsPerRow );

/*    for ( size_t mainRecordIdsIdx = 0; mainRecordIdsIdx < numMainRecordIds; mainRecordIdsIdx++ )
    {
        record_id_t mainRecordId;

        mainRecordId = RECORD_ID_LIST_ITEM( mainRecordIds, mainRecordIdsIdx );

        curRecordIdIdxList[0] = mainRecordIdsIdx;
        curRecordIdList[0] = mainRecordId;

        uint32_t nextStageNum;

        nextStageNum = 1;


        debug_printf("Starting with main idx %lu = %lu\n", mainRecordIdsIdx, mainRecordId );

        _eagle_filter_join_expand_row_stage( expandRowStageData, nextStageNum, & recordIdsPerRow );

    }
*/
    return recordIdsPerRow;

}
#endif

static EagleSearchResult * _eagle_filter_join_get_prevdata( EagleTable *table, record_id_t_list *thisTableRecordIds, EagleTableFieldMap_Item thisTablesFieldsInStage )
{

    #ifdef DEBUG_FILTER_JOIN
    pt_print_stderrln(PT_STATSTR("Calling _eagle_filter_join_get_prevdata with table: "), PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName)));
    #endif

    size_t numFetchedRecords;

    EagleSearchResult *thisResult;

    if ( unlikely(thisTablesFieldsInStage.numFields == 0 ) )
        return NULL;

    // Fetch the fields we need to perform the query
    thisResult = eagle_search_result_alloc( thisTableRecordIds->numRecordIds, thisTablesFieldsInStage.numFields );

    thisResult = eagletable_load_fielddata_by_record_ids_strip_nulls( table, thisTableRecordIds,
                                        uint64_t_list_create(thisTablesFieldsInStage.numFields, thisTablesFieldsInStage.fieldNameFastHashes),
                                        thisTablesFieldsInStage.fillTheseFieldIdxs, thisResult, &numFetchedRecords
    );

    if ( numFetchedRecords == 0 )
        return NULL;

    thisResult->numRows = numFetchedRecords;

    #ifdef DEBUG_FILTER_JOIN
      pt_print_stderrln(PT_STATSTR("Setting thisResult "), PT_UINT64( (uint64_t) thisResult ), PT_STATSTR(" -> numRows to "), PT_UINT64( numFetchedRecords), PT_STATSTR(" for tableName="), PT_SIZED_PTR(*((sized_ptr_t*)&table->tableName)));
    #endif

    return thisResult;
}


record_id_t ** eagle_filter_join_process_stage_build_id_association_trees( EagleFilterJoin_ProcessData *joinProcessData, record_id_t_list *outNewMainIds)
{
    EagleDB *eagleDB;
    EagleTable **tables;
    EagleFilter **stageFilters;
    EagleFilter **joinOnFilters;
    uint64_t    *tableAliasFastHashes;
    EagleJoin_JoinType *joinTypes;
    EagleTableFieldMap **filterTableFieldMapsWhere;
    EagleTableFieldMap **filterTableFieldMapsJoinOn;
    record_id_t_list    *prevRecordIdsByTable;
    EagleSearchResult   **prevStageTableData;
    EagleSearchResult   **prevJoinOnTableData;
    uint32_t *foreignTableIdxsByStage;

    EagleFilter_Comparison **joinOnAssociativeComparisons;
    EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage;
    _EagleFilterJoin_TertiaryJoinOnRequiredIds_List *tertiaryJoinOnRequiredIdsByStage;

    uint32_t numTables;

    EagleFilterJoin_ProcessData lclProcessData = *joinProcessData;

    eagleDB = lclProcessData.eagleDB;
    tables  = lclProcessData.tables;
    stageFilters = lclProcessData.stageFilters;
    joinOnFilters = lclProcessData.joinOnFilters;
    tableAliasFastHashes = lclProcessData.tableAliasFastHashes;
    joinTypes = lclProcessData.joinTypes;
    filterTableFieldMapsWhere = lclProcessData.filterTableFieldMapsWhere;
    filterTableFieldMapsJoinOn = lclProcessData.filterTableFieldMapsJoinOn;
    prevRecordIdsByTable = lclProcessData.prevRecordIdsByTable;
    prevStageTableData   = lclProcessData.prevStageTableData;
    prevJoinOnTableData  = lclProcessData.prevJoinOnTableData;
    tertiaryJoinOnRequiredIdsByStage = lclProcessData.tertiaryJoinOnRequiredIdsByStage;

    foreignTableIdxsByStage = lclProcessData.foreignTableIdxsByStage;

    joinOnAssociativeComparisons = lclProcessData.joinOnAssociativeComparisons;
    foreignAssociativeFieldsByStage = lclProcessData.foreignAssociativeFieldsByStage;

    #ifdef DO_ASSOCIATION_TIMING
    static int64_t associationTimestamps[8];
    #endif

    get_time_ms( associationTimestamps[0] );

    numTables = lclProcessData.numTables;

    EagleTableFieldMap_Item stageTableMapJoinOnItems[numTables ];

    EagleTableFieldMap *allStageTableMapsJoinOn;

    allStageTableMapsJoinOn = _eagle_filter_join_generate_stage_tablemap_items(tables, tableAliasFastHashes, filterTableFieldMapsJoinOn, numTables - 1 , stageTableMapJoinOnItems );

    get_time_ms( associationTimestamps[1] );

    Eagle_DelayedFree_Queue *delayedFreeQueue;

    delayedFreeQueue = eagleDB->delayedFreeQueue;

    for ( uint32_t tableNum=0; tableNum < numTables; tableNum++ )
    {
        if ( prevStageTableData[tableNum ] )
        {
            eagle_delayedfree( delayedFreeQueue, prevStageTableData[tableNum], eagle_search_result_free_ptr, 3);
            //eagle_search_result_free( prevStageTableData[tableNum] );
        }

    }
    memset(prevStageTableData, 0x0, sizeof(EagleSearchResult *) * numTables);

    #if 0
    for ( uint32_t tableNum=0; tableNum < numTables; tableNum++ )
    {
        EagleTableFieldMap_Item thisTableFields;

        thisTableFields = eagle_tablefield_map_get_all_for_table(allStageTableMapsJoinOn, tableAliasFastHashes[tableNum] );
        prevStageTableData[tableNum] = _eagle_filter_join_get_prevdata(tables[tableNum], prevRecordIdsByTable[tableNum], thisTableFields);
    }
#endif
    get_time_ms( associationTimestamps[2] );


    /* Start with the main table, for each record we will walk to the end and build a list of rows */

    record_id_t_list mainRecordIds;
    record_id_t     *mainRecordIdsData;
    size_t           numMainRecordIds;

    mainRecordIds = prevRecordIdsByTable[ 0 ];
    mainRecordIdsData = RECORD_ID_LIST_ALL(mainRecordIds);
    numMainRecordIds  = RECORD_ID_LIST_SIZE(mainRecordIds);

    // TODO: numTables needs to be stage num, we need to associate by stage not table


    record_id_t_list newPrevRecordIdsPerTable[numTables];

    record_ids_association_info recordIdsAssociationInfoByStage[ numTables ];

    EagleSet_PositiveUnique64_AddlDataMap *recordIdToIdxMapByStage[ numTables ];

    bool didJoin = false;

#if 0
    // Extract the "join on" fields from prevData, and cache the joinComparisonPtr search
    for ( int32_t thisStageNum=1; thisStageNum < numTables; thisStageNum++ )
    {
        EagleFilter_Comparison *thisAssociativeComparisonPtr;
        uint64_t joinFieldFastHash;
        uint64_t foreignFieldFastHash;
        uint64_t foreignTableNameFastHash;
        size_t foreignTableIdx;

        EagleQueryComponent_Field_Hashed foreignField;

        if ( joinTypes[thisStageNum - 1 ] != EAGLE_JOIN_TYPE_INNER )
            continue;

        thisAssociativeComparisonPtr = joinOnAssociativeComparisons[ thisStageNum ];

        foreignTableIdx = foreignTableIdxsByStage[ thisStageNum ];

        foreignField = foreignAssociativeFieldsByStage [ thisStageNum ];

        if ( thisAssociativeComparisonPtr->leftSide.asFieldHashed.tableNameFastHash == tableAliasFastHashes[thisStageNum])
        {
            joinFieldFastHash = thisAssociativeComparisonPtr->leftSide.asFieldHashed.fieldNameFastHash;
        }
        else
        {
            joinFieldFastHash = thisAssociativeComparisonPtr->rightSide.asFieldHashed.fieldNameFastHash;
        }

        foreignFieldFastHash = foreignField.fieldNameFastHash;
        foreignTableNameFastHash = foreignField.tableNameFastHash;

        // Ensure our fields are present
        if ( prevStageTableData[ thisStageNum ] == NULL )
        {
            EagleTableFieldMap_Item thisTableFields;

            thisTableFields = eagle_tablefield_map_get_all_for_table(allStageTableMapsJoinOn, tableAliasFastHashes[thisStageNum] );
            prevStageTableData[thisStageNum] = _eagle_filter_join_get_prevdata( tables[thisStageNum], & prevRecordIdsByTable[thisStageNum], thisTableFields );
        }

        // Ensure the foreign table is ready to compare
        if ( prevStageTableData[foreignTableIdx] == NULL )
        {
            EagleTableFieldMap_Item foreignTableFields;

            foreignTableFields = eagle_tablefield_map_get_all_for_table(allStageTableMapsJoinOn, tableAliasFastHashes[foreignTableIdx] );
            prevStageTableData[foreignTableIdx] = _eagle_filter_join_get_prevdata( tables[foreignTableIdx], & prevRecordIdsByTable[ foreignTableIdx], foreignTableFields );
        }

#if 0
        if ( 0 )
        {

            // Refresh foreign table
            EagleTableFieldMap_Item foreignTableFields;
            foreignTableFields = eagle_tablefield_map_get_all_for_table(allStageTableMapsJoinOn, tableAliasFastHashes[foreignTableIdx] );

            record_id_t *newForeignIds;
            size_t       numNewForeignIds;

            didJoin = false;

            newForeignIds = _eagle_filter_join_evaluate_record_ids_group( tables[foreignTableIdx], tableAliasFastHashes,
                                thisStageNum, joinTypes[thisStageNum - 1 ],
                                true, false, // makeValuesUnique, onlyUsePrevData
                                prevStageTableData, stageTableMapJoinOnItems, joinOnFilters[ thisStageNum ]->group, EAGLEFILTER_MERGE_TYPE_AND,
                                RECORD_ID_LIST_ALL(prevRecordIdsByTable[ foreignTableIdx ]), RECORD_ID_LIST_SIZE(prevRecordIdsByTable[ foreignTableIdx] ),
                                & prevRecordIdsByTable[foreignTableIdx],
                                NULL, // skipThisComparison
                                &numNewForeignIds, &didJoin
            );

            if ( RECORD_ID_LIST_SIZE( prevRecordIdsByTable[ foreignTableIdx ] ) == numNewForeignIds )
            {
                debug_printf("No change on join from table %u to %u\n", thisStageNum, foreignTableIdx );

                je_free(newForeignIds);

            }
            else
            {
                debug_printf("Reduced number of records from %lu to %lu ( %lu )\n", RECORD_ID_LIST_SIZE(prevRecordIdsByTable[foreignTableIdx]), numNewForeignIds, RECORD_ID_LIST_SIZE(prevRecordIdsByTable[foreignTableIdx]) - numNewForeignIds );

                record_id_t_list_free( prevRecordIdsByTable[ foreignTableIdx ] );
                prevRecordIdsByTable[foreignTableIdx] = record_id_t_list_create( newForeignIds, numNewForeignIds );

                if ( prevStageTableData[foreignTableIdx ] )
                {
                    eagle_search_result_free( prevStageTableData[foreignTableIdx ] );
                    prevStageTableData[foreignTableIdx] = NULL; // Clear previous stage table data
                }
                prevStageTableData[foreignTableIdx] = _eagle_filter_join_get_prevdata( tables[foreignTableIdx], & prevRecordIdsByTable[ foreignTableIdx], foreignTableFields );
            }

        }
#endif
    }
#endif

    // This is a map of which tables were joined by a list of which other tables / stages
    uint16_t foreignJoinedByStages[ numTables] [ numTables ];
    uint16_t countForeignJoinedByStage[numTables];

    memset(countForeignJoinedByStage, 0x0, sizeof(uint16_t) * numTables );


    for ( int32_t thisStageNum=1; thisStageNum < numTables; thisStageNum++ )
    {
        EagleFilter_Comparison *thisAssociativeComparisonPtr;
        uint64_t joinFieldFastHash;
        uint64_t foreignFieldFastHash;
        uint64_t foreignTableNameFastHash;
        size_t foreignTableIdx;

        EagleQueryComponent_Field_Hashed foreignField;

        thisAssociativeComparisonPtr = joinOnAssociativeComparisons[ thisStageNum ];

        foreignTableIdx = foreignTableIdxsByStage[ thisStageNum ];

        foreignField = foreignAssociativeFieldsByStage [ thisStageNum ];

        if ( thisAssociativeComparisonPtr->leftSide.asFieldHashed.tableNameFastHash == tableAliasFastHashes[thisStageNum])
        {
            joinFieldFastHash = thisAssociativeComparisonPtr->leftSide.asFieldHashed.fieldNameFastHash;
        }
        else
        {
            joinFieldFastHash = thisAssociativeComparisonPtr->rightSide.asFieldHashed.fieldNameFastHash;
        }

        foreignFieldFastHash = foreignField.fieldNameFastHash;
        foreignTableNameFastHash = foreignField.tableNameFastHash;

        foreignJoinedByStages[ foreignTableIdx ] [ countForeignJoinedByStage[ foreignTableIdx ]++ ] = thisStageNum;

        // Ensure our fields are present
        /*if ( prevStageTableData[ thisStageNum ] == NULL )
        {
            EagleTableFieldMap_Item thisTableFields;

            thisTableFields = eagle_tablefield_map_get_all_for_table(allStageTableMapsJoinOn, tableAliasFastHashes[thisStageNum] );
            prevStageTableData[thisStageNum] = _eagle_filter_join_get_prevdata( tables[thisStageNum], & prevRecordIdsByTable[thisStageNum], thisTableFields );
        }*/

        // Ensure the foreign table is ready to compare
        if ( prevStageTableData[foreignTableIdx] == NULL )
        {
            EagleTableFieldMap_Item foreignTableFields;

            foreignTableFields = eagle_tablefield_map_get_all_for_table(allStageTableMapsJoinOn, tableAliasFastHashes[foreignTableIdx] );
            prevStageTableData[foreignTableIdx] = _eagle_filter_join_get_prevdata( tables[foreignTableIdx], & prevRecordIdsByTable[ foreignTableIdx], foreignTableFields );
        }


//        prevStageTableData[ thisStageNum ] = _eagle_filter_join_get_prevdata( tables[thisStageNum], prevRecordIdsByTable[ thisStageNum ], thisTableFields );

        record_id_t *associatedIds;
        size_t numAssociatedIds;

        didJoin = false;

        associatedIds = _eagle_filter_join_evaluate_record_ids_group_association( tables[thisStageNum], tableAliasFastHashes[ thisStageNum ], tableAliasFastHashes,
                            thisStageNum, joinTypes[thisStageNum - 1 ],
                            prevStageTableData, prevRecordIdsByTable, stageTableMapJoinOnItems, joinOnFilters[ thisStageNum ]->group, EAGLEFILTER_MERGE_TYPE_AND,
                            RECORD_ID_LIST_ALL(prevRecordIdsByTable[ thisStageNum ]), RECORD_ID_LIST_SIZE(prevRecordIdsByTable[ thisStageNum] ),
                            & prevRecordIdsByTable[thisStageNum],
                            &numAssociatedIds, &recordIdsAssociationInfoByStage[ thisStageNum ], &didJoin
        );


        record_id_t_list newRecordIdsForThisTable;

        newRecordIdsForThisTable = record_id_t_list_create( associatedIds, numAssociatedIds );

        newPrevRecordIdsPerTable[ thisStageNum ] = newRecordIdsForThisTable;

        bool didShrink;

        if ( RECORD_ID_LIST_SIZE(prevRecordIdsByTable[thisStageNum]) == numAssociatedIds )
        {
            debug_printf("No change in record ids on table %lu\n", thisStageNum );
            didShrink = false;
        }
        else
        {

            didShrink = true;

            debug_printf("FIRST Reduced number of records on table %u from %lu to %lu ( %lu )\n", thisStageNum, RECORD_ID_LIST_SIZE(prevRecordIdsByTable[thisStageNum]), numAssociatedIds, RECORD_ID_LIST_SIZE(prevRecordIdsByTable[thisStageNum]) - numAssociatedIds );

            record_id_t_list prevThisStageRecordIds;
            record_id_t_list newThisStageRecordIds;

            prevThisStageRecordIds = prevRecordIdsByTable[ thisStageNum ];
            newThisStageRecordIds = newRecordIdsForThisTable;

            EagleSet_PositiveUnique64_AddlDataMap *oldIdToIndexSet;

            oldIdToIndexSet = eagle_filter_join_build_old_id_to_index_set( prevThisStageRecordIds );

            if ( prevStageTableData[thisStageNum] != NULL )
            {
                EagleSearchResult *newFieldData;

                newFieldData = _eagle_filter_join_create_subset_searchresult( prevStageTableData[ thisStageNum ], newThisStageRecordIds, oldIdToIndexSet);

                eagle_search_result_free( prevStageTableData[thisStageNum ] );

                prevStageTableData[thisStageNum] = newFieldData;

            }


            prevRecordIdsByTable[thisStageNum] = newRecordIdsForThisTable;

            uint16_t *dependentTableNums;
            uint32_t numDependentTables;

            numDependentTables = (uint32_t) countForeignJoinedByStage[ thisStageNum ];
            dependentTableNums = foreignJoinedByStages[ thisStageNum ];

            for ( uint32_t depTableIdx=0; depTableIdx < numDependentTables; depTableIdx++)
            {
                uint32_t depTableNum;

                depTableNum = (uint32_t) dependentTableNums[ depTableIdx ];

                eagle_filter_join_records_association_rebuild_reindex_foreign( & recordIdsAssociationInfoByStage[ depTableNum ], prevThisStageRecordIds, newThisStageRecordIds, oldIdToIndexSet );

            }

            eagleset_positiveunique64_addldata_map_destroy( oldIdToIndexSet );

            record_id_t_list_free( prevThisStageRecordIds );


        }

        if ( didShrink && joinTypes[thisStageNum - 1] == EAGLE_JOIN_TYPE_INNER )
        {
            record_id_t *newForeignIds;
            size_t       numNewForeignIds;

            record_id_t *oldForeignIds;
            size_t       numOldForeignIds;

            oldForeignIds = RECORD_ID_LIST_ALL(prevRecordIdsByTable[foreignTableIdx]);
            numOldForeignIds = RECORD_ID_LIST_SIZE(prevRecordIdsByTable[foreignTableIdx]);

            numNewForeignIds = 0;

            record_id_t **thisAssocForeignIdxToMatchedIds;

            thisAssocForeignIdxToMatchedIds = recordIdsAssociationInfoByStage[ thisStageNum ].assocValueIdxToMatchedIds;

            newForeignIds = je_malloc( sizeof(record_id_t) * numOldForeignIds );

            for ( size_t origIdx=0; origIdx < numOldForeignIds; origIdx++ )
            {
                if ( thisAssocForeignIdxToMatchedIds[origIdx] == NULL )
                    continue;

                newForeignIds[ numNewForeignIds++ ] = oldForeignIds[origIdx ];
            }

            debug_printf("ABC: Reduced num foreign ids from %lu to %lu\n", numOldForeignIds, numNewForeignIds );


            if ( numNewForeignIds == numOldForeignIds )
            {
                debug_printf("No change on join from table %u to %u\n", thisStageNum, foreignTableIdx );

                je_free(newForeignIds);

            }
            else
            {
//                debug_printf("Reduced number of records on foreign table %u from %lu to %lu ( %lu )\n", foreignTableIdx, RECORD_ID_LIST_SIZE(prevRecordIdsByTable[foreignTableIdx]), numNewForeignIds, RECORD_ID_LIST_SIZE(prevRecordIdsByTable[foreignTableIdx]) - numNewForeignIds );

                record_id_t_list prevForeignRecordIds;
                record_id_t_list newForeignRecordIds;

                prevForeignRecordIds = record_id_t_list_create( oldForeignIds, numOldForeignIds );

//                record_id_t_list_free( prevRecordIdsByTable[ foreignTableIdx ] );
                prevRecordIdsByTable[foreignTableIdx] = newForeignRecordIds = record_id_t_list_create( newForeignIds, numNewForeignIds );

                EagleSet_PositiveUnique64_AddlDataMap *oldIdToIndexSet;

                oldIdToIndexSet = eagle_filter_join_build_old_id_to_index_set( prevForeignRecordIds );

                //if ( prevStageTableData[foreignTableIdx] != NULL ) // We fetched it above, so no need to check we unconditionally shrink it here
                EagleSearchResult *newForeignFieldData;

                newForeignFieldData = _eagle_filter_join_create_subset_searchresult( prevStageTableData[ foreignTableIdx ], newForeignRecordIds, oldIdToIndexSet );

                eagle_search_result_free( prevStageTableData[foreignTableIdx ] );

                prevStageTableData[foreignTableIdx] = newForeignFieldData;

//                prevStageTableData[foreignTableIdx] = _eagle_filter_join_get_prevdata( tables[foreignTableIdx], & prevRecordIdsByTable[ foreignTableIdx], foreignTableFields );


                uint16_t *dependentTableNums;
                uint32_t numDependentTables;

                numDependentTables = (uint32_t) countForeignJoinedByStage[ foreignTableIdx];
                dependentTableNums = foreignJoinedByStages[ foreignTableIdx];

                for ( size_t depTableIdx=0; depTableIdx < numDependentTables; depTableIdx++)
                {
                    uint32_t depTableNum;

                    depTableNum = (uint32_t)dependentTableNums[ depTableIdx ];

                    eagle_filter_join_records_association_rebuild_reindex_foreign( & recordIdsAssociationInfoByStage[ depTableNum ], prevForeignRecordIds, newForeignRecordIds, oldIdToIndexSet );

                }

                eagleset_positiveunique64_addldata_map_destroy( oldIdToIndexSet );

                record_id_t_list_free( prevForeignRecordIds );

            }

        }
        else if ( ! didShrink )
        {
            je_free(associatedIds);
        }

        // NOTE: steps
        // Our table is now limited in ids to just what is needed
        // Associated by foreign table index
        // Foreign table can be limited by running the reverse query non-associatively, and then we rebuild this association and any other associations referencing
        // the foreign table using our rebuild function against what must be a subset of the original record ids. boom.


//        record_id_t_list_free( prevRecordIdsByTable[ thisStageNum ] );

//        prevRecordIdsByTable[thisStageNum] = newRecordIdsForThisTable;



    }


    //je_free( foreignJoinStageToOnStagesMap );


    for ( uint32_t thisStageNum = 1; thisStageNum < numTables; thisStageNum++ )
    {
        record_id_t *allRecordIdsForThisStage;
        size_t       numRecordIdsForThisStage;

        allRecordIdsForThisStage = RECORD_ID_LIST_ALL( prevRecordIdsByTable[ thisStageNum ] );
        numRecordIdsForThisStage = RECORD_ID_LIST_SIZE( prevRecordIdsByTable[ thisStageNum ] );

        EagleSet_PositiveUnique64_AddlDataMap *recordIdToIdxMap;

        size_t recordIdIndexes[ numRecordIdsForThisStage ];

        for ( size_t i=0; i < numRecordIdsForThisStage; i++ )
        {
            recordIdIndexes[i] = i;
        }

        recordIdToIdxMap = eagleset_positiveunique64_addldata_map_create( allRecordIdsForThisStage, numRecordIdsForThisStage, recordIdIndexes );

        recordIdToIdxMapByStage[ thisStageNum ] = recordIdToIdxMap;
    }

    get_time_ms( associationTimestamps[3] );

    for ( uint32_t tertiaryStageNum=1; tertiaryStageNum < numTables; tertiaryStageNum++ )
    {
        for ( uint32_t tableNum=0; tableNum < tertiaryStageNum; tableNum++ )
        {
            eagle_filter_join_run_tertiary_join( joinProcessData, allStageTableMapsJoinOn, stageTableMapJoinOnItems, tertiaryStageNum, tableNum);
        }
    }
    get_time_ms( associationTimestamps[4] );

/*
    for ( int32_t thisStageNum=1; thisStageNum < numTables; thisStageNum++ )
    {
//        record_id_t_list_free( prevRecordIdsByTable[ thisStageNum ] );

//        prevRecordIdsByTable[ thisStageNum ] = newPrevRecordIdsPerTable[ thisStageNum ];

        EagleTableFieldMap_Item thisTableFields;

        thisTableFields = eagle_tablefield_map_get_all_for_table(allStageTableMapsJoinOn, tableAliasFastHashes[thisStageNum] );
        prevStageTableData[thisStageNum] = _eagle_filter_join_get_prevdata(tables[thisStageNum], prevRecordIdsByTable[thisStageNum], thisTableFields);

    }

*/
    // We now have associations for each stage the join field which yields the id

    /* For every main id, we need to walk all the tables. 44.
        *  Follow the reverse association on the next join, in the rbtree, using the associatedColumn hash. 44 -> (100, 101)
        *  For each result, duplicate the chain so we have (44 -> 100 -> 205),  (44 -> 100 -> 206), ( 44 -> 101 -> 209 ), ( 44 -> 101 -> 210 )
        *  If a join references an earlier table than direct previous, we need to merge or duplicate on that column in the chain
        *  Final list of chains gets broken up for fetch and backfill
    */

    size_t numMainRecords;

    numMainRecords = RECORD_ID_LIST_SIZE( prevRecordIdsByTable[0] );

    get_time_ms( associationTimestamps[5] );

    size_t numMatchedRows;

    numMatchedRows = 0;

    record_id_t_list newMainRecordIds;

    record_id_t **recordIdsPerRow;

    recordIdsPerRow = _eagle_filter_join_expand_row_stage( joinProcessData, recordIdsAssociationInfoByStage, recordIdToIdxMapByStage, foreignAssociativeFieldsByStage, &newMainRecordIds, &numMatchedRows );


    get_time_ms( associationTimestamps[6] );

    //Eagle_DelayedFree_Queue *delayedFreeQueue;
   // delayedFreeQueue = eagleDB->delayedFreeQueue;


    for ( uint32_t i=1; i < numTables; i++ )
    {
        // free
        record_ids_association_info_free( recordIdsAssociationInfoByStage[i] );
        eagleset_positiveunique64_addldata_map_destroy( recordIdToIdxMapByStage[i] );

        _EagleFilterJoin_TertiaryJoinOnRequiredIds_List requiredTertiaryJoinsByThisStage;

        requiredTertiaryJoinsByThisStage = tertiaryJoinOnRequiredIdsByStage[ i ];

        for ( uint32_t i=0; i < requiredTertiaryJoinsByThisStage.numTablesWithTertiaries; i++ )
        {
            _EagleFilterJoin_TertiaryJoinOnRequiredIds theseJoinOnRequiredIds;

            theseJoinOnRequiredIds = requiredTertiaryJoinsByThisStage.allTertiaryJoinOnRequiredIds[i];

            eagleset_positiveunique64_map_destroy( theseJoinOnRequiredIds.requiredIdsForTertiaryJoinSet );

        }
    }


    #ifdef DEBUG_FILTER_JOIN
      fprintf(stderr, "\n\n\nMATCHED %lu rows!\n----------------------------------\n\n", numMatchedRows);
    #endif

    eagle_tablefield_map_destroy( allStageTableMapsJoinOn );
//    eagle_keyedlistmap_destroy( foreignJoinStageToOnStagesMap );


    *outNewMainIds = newMainRecordIds;

    get_time_ms( associationTimestamps[7] );

    #ifdef DO_ASSOCIATION_TIMING
    pt_print_client_errorln( PT_STATSTR("Association times are: "),
            PT_STATSTR("\n\t0: "), PT_UINT64( associationTimestamps[0]), PT_STATSTR("  (start of function)"),
            PT_STATSTR("\n\t1: "), PT_UINT64( associationTimestamps[1]), PT_STATSTR("  (generated stage tablemap items)"),
            PT_STATSTR("\n\t2: "), PT_UINT64( associationTimestamps[2]), PT_STATSTR("  (refreshed data for on associations)"),
            PT_STATSTR("\n\t3: "), PT_UINT64( associationTimestamps[3]), PT_STATSTR("  (ran all join searches w/ associations)"),
            PT_STATSTR("\n\t4: "), PT_UINT64( associationTimestamps[4]), PT_STATSTR("  (completed tertiary join check)"),
            PT_STATSTR("\n\t5: "), PT_UINT64( associationTimestamps[5]), PT_STATSTR("  (created row association maps)"),
            PT_STATSTR("\n\t6: "), PT_UINT64( associationTimestamps[6]), PT_STATSTR("  (gathered rows, populated association maps)"),
            PT_STATSTR("\n\t7: "), PT_UINT64( associationTimestamps[7]), PT_STATSTR("  (return results)"),
            PT_STATSTR("\n\nTotal association time: "), PT_UINT64( associationTimestamps[7] - associationTimestamps[0] ), PT_STATSTR("ms\n")
    );
    #endif

    return recordIdsPerRow;

}

