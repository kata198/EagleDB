/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleFilterJoin.h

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
                        But I ran out of time for version 1. TODO: Revisit this entire thing.

                        It does perform much faster than sqlite3, and faster than postgres in some cases, but slower than postgres in other cases.


**********************************************************************************/
#ifndef _EAGLE_FILTER_JOIN_H
#define _EAGLE_FILTER_JOIN_H

#include "EagleFilter.h"
#include "EagleQueryComponent.h"
#include "EagleTableFieldMap.h"

#include "EagleTypes.h"
#include "EagleAlign.h"

#include "EagleRBTree_unsigned_with0.h"

#include "EagleKeyedListMap.h"

#include "EagleSet.h"

typedef struct
{
    uint32_t tableNum;
    EagleSet_PositiveUnique64Map *requiredIdsForTertiaryJoinSet;

} _EagleFilterJoin_TertiaryJoinOnRequiredIds;

typedef struct
{
    uint32_t numTablesWithTertiaries;

    _EagleFilterJoin_TertiaryJoinOnRequiredIds *allTertiaryJoinOnRequiredIds;

} _EagleFilterJoin_TertiaryJoinOnRequiredIds_List;

typedef struct
{
    EagleDB *eagleDB;
    EagleTable **tables;
    uint64_t   *allTableFastHashes;
    uint64_t   *tableAliasFastHashes;

    EagleFilter **stageFilters;
    EagleFilter **joinOnFilters;

    EagleJoin_JoinType *joinTypes;
    EagleTableFieldMap **filterTableFieldMapsWhere;
    EagleTableFieldMap **filterTableFieldMapsJoinOn;
    uint32_t           *numWhereFilterFieldsByStage;
    uint32_t           **numJoinOnFilterFieldsByStage;

    record_id_t_list *prevRecordIdsByTable;
    record_id_t_list *prevMatchedJoinOnIdsByTable;
    EagleSearchResult **prevStageTableData;
    EagleSearchResult **prevJoinOnTableData;


    uint32_t     *foreignTableIdxsByStage;

    uint32_t     numTables;

    EagleFilter_Comparison **joinOnAssociativeComparisons;
    EagleQueryComponent_Field_Hashed *foreignAssociativeFieldsByStage;

    _EagleFilterJoin_TertiaryJoinOnRequiredIds_List *tertiaryJoinOnRequiredIdsByStage;

} EagleFilterJoin_ProcessData;

typedef char EagleFilterJoin_ProcessData_ExtraStack;


#define _eagle_filter_join_extrastack_get_size(_numTables) ( sizeof(EagleFilter *) * (_numTables) + sizeof(size_t) * (_numTables) + sizeof(EagleSearchResult *) * (_numTables) * 2 + sizeof(EagleFilter_Comparison *) * (_numTables) + sizeof(size_t) * (_numTables) + sizeof(EagleQueryComponent_Field_Hashed) * (_numTables) + sizeof(_EagleFilterJoin_TertiaryJoinOnRequiredIds_List) * (_numTables) )

#define eagle_filter_join_extrastack_alloc(_numTables) ( alloca( _eagle_filter_join_extrastack_get_size((_numTables)) ) )
#define eagle_filter_join_extrastack_zero(_extraStack, _numTables) ( memzero64( (_extraStack), _eagle_filter_join_extrastack_get_size((_numTables)) ) )

typedef struct
{
    record_id_t_list *recordIdsForRow;

} EagleFilterJoin_RecordIdsPerRow;

typedef struct
{
    EagleFilterJoin_RecordIdsPerRow *rowRecordIds;
    size_t      numRows;

} EagleFilterJoin_RowInfo;

EagleFilterJoin_ProcessData eagle_filter_join_process_data_create(EagleDB *eagleDB, EagleTable **tables,
            uint64_t *allTableFastHashes, uint64_t *tableAliasFastHashes, EagleFilter **stageFilters, EagleJoin_List joins,
            EagleTableFieldMap **filterTableFieldMapsWhere,
            EagleTableFieldMap **filterTableFieldMapsJoinOn,
            uint32_t           *numWhereFilterFieldsByStage,
            uint32_t           **numJoinOnFilterFieldsByStage,
            uint32_t             numTables,
            EagleFilterJoin_ProcessData_ExtraStack *extraStack // alloc with _alloc and clear with _zero above before passing
);

void eagle_filter_join_process_data_destroy(EagleFilterJoin_ProcessData *processData);

// prevStageTableData must be alloc'd already, sizeof num tables

// return is true to keep going, false if empty result
bool eagle_filter_join_process_stage_get_ids( EagleFilterJoin_ProcessData *processData, uint32_t stageNum );

record_id_t ** eagle_filter_join_process_stage_build_id_association_trees( EagleFilterJoin_ProcessData *joinProcessData, record_id_t_list *outNewMainIds);

#endif
