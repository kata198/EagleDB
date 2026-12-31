/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDB.h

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

    EagleDB - The core DB layer ( records -> tables -> DB ) of Eagle.

                Provides the methods that act on multiple tables, and all
                  the interfaces to SQL/DB actions (like select, update, delete).

        Sits on top of EagleTable and EagleFilterJoin for implementation,
        but really sits on top of nearly everything outside the server/client.


        Methods are designed to perform optimized operations when possible, mark as such,
        with fallbacks to always-correct versions.

**********************************************************************************/
#ifndef _EAGLE_DB_H
#define _EAGLE_DB_H

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "EagleTypes.h"

#include "EagleFilter.h"
#include "EagleSort.h"
#include "EagleJoin.h"

#include "EagleSet.h"
#include "HashMap.h"
#include "EagleTable.h"
#include "EagleSearchResult.h"

#include "EagleLimit.h"

#include "EagleTableFieldMap.h"

#include "EagleSchema.h"

#include "EagleAlign.h"

#include "EagleDelayedFree.h"



#define TABLES_MAP_SIZE  8


typedef struct {

    HashMap *tables;

    Eagle_DelayedFree_Queue *delayedFreeQueue;

} EagleDB;


EagleDB *eagledb_create(void);

EagleDB *eagledb_load(EagleDumpItem *dbDump);
EagleDumpItem *eagledb_dump(EagleDB *eagleDB);

void eagledb_destroy(EagleDB *eagleDB);


void eagledb_reaper_launch(EagleDB *eagleDB);

EagleTable *eagledb_create_table(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t_list indexFieldNames, EagleTableIndex_Type *indexTypes, EagleSchema_Field_Collection *schemaFieldCollection);
bool eagledb_drop_table(EagleDB *eagleDB, sized_ptr_t tableName);

bool eagledb_optimize_table(EagleDB *eagleDB, sized_ptr_t tableName);

bool eagledb_add_index_by_name(EagleDB *eagleDB, sized_ptr_t tableName, EagleTableIndex_Type indexType, sized_ptr_t indexFieldName);
bool eagledb_remove_index_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t indexFieldName);

record_id_t eagledb_insert(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list fieldNameFastHashes, EagleQueryComponent_Constant *fieldValueConstants);
record_id_t *eagledb_insert_multi(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list fieldNameFastHashes, EagleQueryComponent_Constant **fieldValueConstants, size_t numRecords);

EagleTable *eagledb_get_table_by_name(EagleDB *eagleDB, sized_ptr_t tableName);

EagleSearchResult *eagledb_search_with_filters(EagleDB *eagleDB, sized_ptr_t tableName, EagleQueryComponent_List selectComponents, uint64_t *componentAliases, uint64_t *tableAliasFastHashes,
        EagleFilter *filter, EagleJoin_List *joins, EagleSortBy_Field_List *sortByFieldsList, EagleQueryComponent_List *groupByComponents, EagleLimit_Info limitInfo, EagleSchema_Field_Type *outFieldTypes);

//size_t eagledb_update_table_with_filters__old_batched(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list updateFieldNameFastHashes, sized_ptr_t_list updateFieldValues, EagleFilter *filter);
size_t eagledb_update_table_with_filters(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list updateFieldNameFastHashes, EagleQueryComponent_List updateFieldValueComponents, EagleFilter *filter);

size_t eagledb_delete_from_table_with_filters(EagleDB *eagleDB, sized_ptr_t tableName, EagleFilter *filter);


bool eagledb_add_generator_sequence_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName);
bool eagledb_remove_generator_sequence_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName);

bool eagledb_add_generator_uuid_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName);
bool eagledb_remove_generator_uuid_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName);

bool eagledb_schema_add_field_type_on_table(EagleDB *eagleDB, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType );
bool eagledb_schema_set_field_type_on_table(EagleDB *eagleDB, uint64_t tableNameFastHash, uint64_t fieldNameFastHash,  EagleSchema_Field_Type fieldType );
bool eagledb_schema_remove_field_type_on_table(EagleDB *eagleDB, uint64_t tableNameFastHash, uint64_t fieldNameFastHash);

EagleSchema_Field_Type eagledb_schema_get_field_type(EagleDB *eagleDB, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, bool *outFoundTable);
bool eagledb_schema_get_field_types(EagleDB *eagleDB, EagleQueryComponent_List queryComponents, EagleSchema_Field_Type *outFieldTypes);


// TODO: Probably shouldn't be global, exposed as part of join effort
record_id_t *_eagledb_filter_table_record_ids_comparison(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, record_id_t_list *allRecordIds, size_t *outNumIds);

EagleTableIndex *_eagledb_get_index_for_comparison(EagleTable *table, EagleFilter_Comparison comparison);



#endif

// vim: set ts=4 sw=4 st=4 expandtab :
