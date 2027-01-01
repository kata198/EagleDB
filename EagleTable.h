/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleTable.h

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

    EagleTable - The "middle layer" in the records -> table -> db -> client set of layers.

        Handles all tasks relating to a table, including indexes, and operations against a single table.

        Called by EagleDB and EagleFilterJoin extensively, and others.

    Everything here is very optimized, but some parts are old. How indexes are stored may need refactor, it's still one of the original implementations.

    EagleTable's support concurrent access, deletes, and updates of all records. It will resolve the issues to the best of its ability, and provide truth according to time of query.

        There are no row-locks or dependency conflicts or cycles like in other databases.
        If you try to perform several concurrent updates on the same object at the exact same time, they will merge their differences and every active select will see an atomic state of the record fields.

**********************************************************************************/
#ifndef _EAGLE_TABLE_H
#define _EAGLE_TABLE_H

#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <pthread.h>

#include "EagleTypes.h"

#include "EagleAlign.h"

#include "EagleRBTree.h"

#include "EagleSet.h"
#include "HashMap.h"
#include "ChainMap.h"

#include "EagleDelayedFree.h"

#include "EagleQueryComponent.h"
#include "EagleSearchResult.h"
#include "EagleGenerator.h"

#include "EagleSchema.h"

#include "EaglePRN.h"

#define RECORDS_MAP_SIZE 4096
//#define RECORDS_MAP_SIZE 4

#define INDEXES_VALUE_MAP_SIZE 512
//#define INDEXES_VALUE_MAP_SIZE 4096

// Set to 1 to enable automatic runtime expansion of tables when they exceed a performance ratio
#define EAGLETABLE_ENABLED_AUTOMATIC_RUNTIME_EXPANSION 1



typedef struct
{

    // all
    uint64_t_list allLeftFieldNameFastHashes;

    // constants
    uint64_t *constantFieldNameFastHashes;
    uint32_t  numConstantFieldNameFastHashes;
    EagleQueryComponent_Constant_Hashed *constantFieldValueComponents;

    // TODO: Need to convert from constant field type to expected field type

    // calculations
    uint64_t   *calculationFieldNameFastHashes;
    EagleSchema_Field_Type *calculationLeftFieldTypes;
    uint32_t   numCalculationFieldNameFastHashes;
    EagleQueryComponent_Calculation *calculationFieldValueComponents;
    PRNCompiledExpression **compiledCalculations;

    // field copies
    uint64_t *fieldCopyFieldNameFastHashes;
    uint32_t  numFieldCopyFieldNameFastHashes;
    uint64_t *copySourceFieldNameFastHashes;

} EagleTable_UpdateInfo;


#if 0 // TODO: Make fields thread safe. You have this planned and stored somewhere.
typedef struct
{
    hashed_sized_ptr_t_list fields;

    uint64_t *fastHashToFieldIdx; // index is the same as fields, search fetchField against this list

} EagleTableRecord_FieldData; // TODO: Steal the name EagleTableRecord_Fields
#endif

typedef struct
{
    record_id_t _id; // _id - internal ID. TODO: Make this 128 bit or more

//    bool stale;

    // fields - The key hashes are the field name fast hashes, and the data is the values. Data hash is present.
    hashed_sized_ptr_t_list fields;

    uint64_t *fieldNameFastHashPositions;

} EagleTableRecord;

#define EAGLETABLE_RECORD_DUMP_OFFSET  (offsetof(EagleTableRecord, fields))


typedef enum {
    EAGLETABLE_INDEX_TYPE_BYTES = 1,
    EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED = 2,
    EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED = 3,
    EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT = 4,

} EagleTableIndex_Type_Enum;

typedef uint32_t EagleTableIndex_Type;

struct _EagleTableIndex_Struct;


#define EAGLETABLE_INDEX_FIELDS \
    struct _EagleTableIndex_Struct *next; \
    uint64_t fieldNameFastHash; \
    EagleTableIndex_Type indexType

struct _EagleTableIndex_Struct
{
    EAGLETABLE_INDEX_FIELDS;
};

typedef struct _EagleTableIndex_Struct EagleTableIndex;


typedef struct
{
    EAGLETABLE_INDEX_FIELDS;

    ChainMap *valueToIdsMap; // TODO: Make this an rbtree?

} EagleTableIndex_Bytes;


typedef struct
{
    EAGLETABLE_INDEX_FIELDS;

    union {
        EagleRBTree_signed *valueToIdsTreeSigned;
        EagleRBTree_unsigned *valueToIdsTreeUnsigned;
        EagleRBTree_float *valueToIdsTreeFloat;
    } tree;

} EagleTableIndex_Numeric64;


// Cast an EagleTableIndex to EagleTableIndex_Bytes
#define AS_EAGLETABLE_INDEX_BYTES(_index)     ( (EagleTableIndex_Bytes*) _index )

// Cast an EagleTableIndex to EagleTableIndex_Numeric64
#define AS_EAGLETABLE_INDEX_NUMERIC64(_index)  ( (EagleTableIndex_Numeric64*) _index )

// Cast any subclass of EagleTableIndex back to EagleTableIndex
#define AS_EAGLETABLE_INDEX(_index)           ( (EagleTableIndex*) _index )


typedef struct
{
    record_id_t *recordIds;
    record_id_t *recordIdsNextFree;
    size_t recordIdsSize;

} EagleTable_RecordsInfo;


typedef struct
{
    pthread_mutex_t idMutex;

} EagleTable_Locks;


struct _EagleTable_Struct;


typedef struct {

    EagleGenerator_Sequence    *seqGenerator;
    EagleGenerator_Uuid        *uuidGenerator;

} EagleTable_Generators;

struct _EagleTable_Struct
{
    HashMap *records;

    EagleSchema_Field_Map *schemaFieldMap;

    size_t          numIndexes;
    EagleTableIndex *indexes; // TODO: Make this not a linked list


    _Atomic uint64_t nextInternalId;

    hashed_sized_ptr_t tableName;

    EagleTable_RecordsInfo *recordsInfo;

    EagleTable_Generators   generators;

    Eagle_DelayedFree_Queue  *delayedFreeQueue;

    EagleTable_Locks locks;
};


typedef struct _EagleTable_Struct EagleTable;

#define EAGLETABLE_DUMP_OFFSET  (offsetof(EagleTable, tableName))


EagleTable *eagletable_create(sized_ptr_t tableName, sized_ptr_t_list indexedFields, EagleTableIndex_Type *indexTypes, EagleSchema_Field_Collection *schemaFieldCollection);

void eagletable_set_delayedfree_queue( EagleTable *table, Eagle_DelayedFree_Queue *delayedFreeQueue);

void eagletable_destroy(EagleTable *table);

void eagletable_destroy_from_dfq(void *tablePtr);

EagleDumpItem *eagletable_dump(EagleTable *eagleTable);
EagleTable *eagletable_load(EagleDumpItem *eagleTableDump);

EagleTable *eagletable_reload(EagleTable *table);

EagleTableIndex *eagletable_index_create(EagleTableIndex_Type indexType, uint64_t fieldNameFastHash);
EagleTableIndex *eagletable_index_create_by_name(EagleTableIndex_Type indexType, sized_ptr_t fieldName);
EagleTableIndex* eagletable_index_create_from_tablescan(EagleTable *table, EagleTableIndex_Type indexType, uint64_t fieldNameFastHash);

void eagletable_index_destroy(EagleTableIndex *index);


bool eagletable_add_index(EagleTable *table, EagleTableIndex_Type indexType, uint64_t fieldNameFastHash);
bool eagletable_add_index_by_name(EagleTable *table, EagleTableIndex_Type indexType, sized_ptr_t fieldName);

bool eagletable_remove_index(EagleTable *table, uint64_t fieldNameFastHash);
bool eagletable_remove_index_by_name(EagleTable *table, sized_ptr_t fieldName);

EagleTable_RecordsInfo *eagletable_recordsinfo_create(size_t recordIdsSize);
void eagletable_recordsinfo_destroy(EagleTable_RecordsInfo *recordIdsInfo);

EagleDumpItem *eagletable_index_dump(EagleTableIndex *index);
EagleTableIndex *eagletable_index_load(EagleDumpItem *indexDump);

EagleTableIndex *eagletable_get_index_for_field(EagleTable *table, sized_ptr_t fieldName);
EagleTableIndex *eagletable_get_index_for_field_by_fasthash(EagleTable *table, uint64_t fieldNameFastHash);

ChainMap *eagletable_get_index_bytes_values_to_id_map_by_hash(EagleTable *table, uint64_t fieldNameFastHash);
ChainMap *eagletable_get_index_bytes_values_to_id_map(EagleTable *table, sized_ptr_t fieldName);

EagleTableRecord *eagletable_record_create(void);
EagleTableRecord eagletable_record_create_with_fieldhashes_and_values(uint64_t_list fieldNameFastHashes, sized_ptr_t_list fieldValues);
EagleTableRecord eagletable_record_create_with_hashed_field_data(hashed_sized_ptr_t_list hashedFieldData);
EagleTableRecord eagletable_record_create_with_field_names(sized_ptr_t_list fieldNames, sized_ptr_t_list fieldValues);

void eagletable_record_destroy(EagleTableRecord *item);

EagleDumpItem *eagletable_record_dump(EagleTableRecord *record);
EagleTableRecord eagletable_record_load(EagleDumpItem *dumpItem);

void eagletable_records_map_expand_if_needed(EagleTable *table, size_t expectedAdditionalNumItems);

record_id_t_list eagletable_get_all_record_ids(EagleTable *table);

///////// INSERT ///////////

uint64_t eagletable_insert_record(EagleTable *table, EagleTableRecord *record);

///////// UPDATE ///////////

//size_t eagletable_update_records_by_ids__old_batched(EagleTable *table, record_id_t_list recordIds, uint64_t_list updateFieldNameFastHashes, sized_ptr_t_list updateFieldValues);
size_t eagletable_update_records_by_ids(EagleTable *table, record_id_t_list recordIds, EagleTable_UpdateInfo *updateInfo);

//////////// SELECT ///////////////

EagleTableRecord *eagletable_get_record_by_id(EagleTable *table, record_id_t id);

/*
FieldData *eagletable_get_fields_by_record_id(EagleTable *table, record_id_t id, uint64_t_list fastHashFieldNames);

FieldData **eagletable_get_fields_by_record_ids(EagleTable *table, record_id_t_list recordIds, uint64_t_list fastHashFieldNames, size_t *outNumRecordsFetched);

// This function gets the internal database fields, and then makes a copy
FieldData **eagletable_get_fielddata_by_record_ids(EagleTable *table, record_id_t_list recordIds, uint64_t_list fastHashFieldNames, size_t *outNumRecordsFetched);
*/


EagleSearchResult *eagletable_load_fielddata_by_record_ids(EagleTable *table, record_id_t_list recordIds, uint64_t_list fastHashFieldNames, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult, size_t *outNumRecordsFetched);
EagleSearchResult *eagletable_load_fielddata_by_record_ids_strip_nulls(EagleTable *table, record_id_t_list *recordIdsPtr, uint64_t_list fastHashFieldNames, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult, size_t *outNumRecordsFetched);

EagleSearchResult *eagletable_backfill_fielddata_by_record_id(EagleTable *table, record_id_t recordId, size_t *fillTheseResultRows, size_t numRowsToFill, uint64_t_list fastHashFieldNames, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult);


EagleSearchResult *eagletable_load_aggregates_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t_list fastHashFieldNames, EagleQueryComponent_Field_AggregateType *aggregateTypes, size_t numRealSelectComponents, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult, size_t *outNumRecordsFetched);
EagleSearchResult *eagletable_load_aggregates_and_groups_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t_list fastHashFieldNames, EagleQueryComponent_Field_AggregateType *aggregateTypes, uint32_t *fillTheseFieldIdxs, EagleQueryComponent_List groupByComponents, uint64_t *componentAliases, EagleSearchResult *searchResult, size_t *outNumRecordsFetched);

EagleTableRecord_Field *eagletable_load_one_field_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t fastHashFieldName, size_t *outNumRecordsFetched);
NumericValue64 *eagletable_load_and_convert_one_field_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t fastHashFieldName, EagleSchema_Field_Type convertToType, bool *outIsValid);


/////////// DELETE //////////////
size_t eagletable_delete_records_by_ids(EagleTable *table, record_id_t_list recordIds);



/////////// GENERATORS ///////////

bool eagletable_generators_add_sequence_to_table(EagleTable *table, uint64_t fieldNameFastHash);
bool eagletable_generators_remove_sequence_from_table(EagleTable *table);
bool eagletable_generators_remove_sequence_from_table_by_hash(EagleTable *table, uint64_t fieldNameFastHash);

bool eagletable_generators_add_uuid_to_table(EagleTable *table, uint64_t fieldNameFastHash);
bool eagletable_generators_remove_uuid_from_table(EagleTable *table);
bool eagletable_generators_remove_uuid_from_table_by_hash(EagleTable *table, uint64_t fieldNameFastHash);

bool eagletable_generators_add_generated_fields(EagleTable *table, EagleTableRecord_Fields *origFieldsPtr);


//////////// SCHEMA /////////////
bool eagletable_schema_add_field_type( EagleTable *table, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType );
bool eagletable_schema_set_field_type( EagleTable *table, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType );
bool eagletable_schema_remove_field_type( EagleTable *table, uint64_t fieldNameFastHash);

void eagletable_schema_get_field_types( EagleTable *table, uint64_t_list fieldNameFastHashes, EagleSchema_Field_Type *outFieldTypes );
EagleSchema_Field_Type eagletable_schema_get_field_type( EagleTable *table, uint64_t fieldNameFastHash);


#endif


// vim: set ts=4 sw=4 st=4 expandtab :
