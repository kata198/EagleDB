/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDB.c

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


#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "eagle_opt.h"

#include "EagleSet.h"

#include "EagleDump.h"

#include "EagleRBTree.h"
#include "EagleRBTree_unsigned_with0.h"
#include "EagleRBTree_multi64hash.h"

#include "HashMap.h"
#include "ChainMap.h"

#include "EagleSort.h"
#include "PincerSort.h"

#include "EagleJoin.h"

#include "EagleTable.h"

#include "EaglePrint.h"

#include "EagleDynamicBuffer.h"

#include "EagleSearchResult.h"
#include "EagleLike.h"
#include "EagleDelayedFree.h"

#include "EagleTableFieldMap.h"

#include "EagleSchema.h"

#include "EagleDB.h"

#include "EagleFilterJoin.h"

#include "EagleFilter.h"

#include "eagle_time.h"

#include "EagleKeyedListMap.h"

#include "EaglePRN.h"

#include "jemalloc_or_slow.h"


//#define DO_SEARCH_TIMING

#ifndef DO_SEARCH_TIMING
#undef get_time_ms
#define get_time_ms(_x)
#endif


void eagledb_filter_hash_and_populate_tablefield_map( EagleTableFieldMap *tableFieldMap, EagleFilter *filter);

EagleDB *eagledb_create(void)
{
    EagleDB *eagleDB;

    eagleDB = je_malloc(sizeof(EagleDB));

    eagleDB->tables = hashmap_create(TABLES_MAP_SIZE);

    eagleDB->delayedFreeQueue = NULL;

    return eagleDB;

}

EagleDumpItem *eagledb_dump(EagleDB *eagleDB)
{
    // We are dumping a list of tables

    size_t numTables;

    HashItem **tablesItems;

    tablesItems = hashmap_get_all_items(eagleDB->tables, &numTables);

    if ( numTables == 0 )
    {
        EagleDumpItem *emptyDump = je_malloc( EAGLEDUMP_OFFSET_BYTES + sizeof(size_t));
        memzero64(emptyDump->bytes, sizeof(size_t));
        emptyDump->numBytes = sizeof(size_t);
        return emptyDump;
    }

    EagleDumpItem **tableDumps;
    size_t totalTablesDumpSize = 0;

    tableDumps = je_malloc( sizeof(EagleDumpItem*) * numTables);
    Multi64Hashes **tableKeyHashes;

    tableKeyHashes = je_malloc(sizeof(Multi64Hashes) * numTables);


    for(size_t i=0; i < numTables; i++ )
    {
        HashItem *thisItem = tablesItems[i];

        EagleTable *thisTable = ( (EagleTable**) thisItem->data )[0];

        tableKeyHashes[i] = &thisItem->keyHashes;

        tableDumps[i] = eagletable_dump( thisTable );

        totalTablesDumpSize += tableDumps[i]->numBytes;
    }

    size_t dumpSize = sizeof(size_t) + // numTables
        sizeof(Multi64Hashes) * numTables + // each key hash
        sizeof(size_t) * numTables + // each table dump size
        totalTablesDumpSize // table dumps
    ;

    EagleDumpItem *dbDumpItem = je_malloc( EAGLEDUMP_OFFSET_BYTES + dumpSize);
    dbDumpItem->numBytes = dumpSize;

    char *dbDumpBytesPtr = dbDumpItem->bytes;

    // num tables
    memcpy(dbDumpBytesPtr, &numTables, sizeof(size_t));
    dbDumpBytesPtr += sizeof(size_t);

    for(size_t i=0; i < numTables; i++ )
    {
        EagleDumpItem *thisTableDumpItem;
        size_t thisTableDumpItemSize;

        thisTableDumpItem = tableDumps[i];
        thisTableDumpItemSize = thisTableDumpItem->numBytes;

        // table key hashes
        memcpy(dbDumpBytesPtr, tableKeyHashes[i], sizeof(Multi64Hashes));
        dbDumpBytesPtr += sizeof(Multi64Hashes);

        // this table dump size
        memcpy(dbDumpBytesPtr, &thisTableDumpItemSize, sizeof(size_t));
        dbDumpBytesPtr += sizeof(size_t);

        // this table dump bytes
        memcpy(dbDumpBytesPtr, thisTableDumpItem->bytes, thisTableDumpItemSize);
        dbDumpBytesPtr += thisTableDumpItemSize;

        je_free(thisTableDumpItem);

    }

    size_t diffBytes;

    diffBytes = dbDumpBytesPtr - dbDumpItem->bytes;

    if ( diffBytes != dumpSize )
    {
        pt_print_stderr(PT_STATSTR("Size mismatch in EagleDB dump! Expected "),
            PT_UINT64( dumpSize ),
            PT_STATSTR(" bytes, but got "),
            PT_UINT64( diffBytes ),
            PT_STATSTR( " bytes!\n")
        );

    }


    je_free(tablesItems);
    je_free(tableKeyHashes);
    je_free(tableDumps);

    return dbDumpItem;
}

EagleDB *eagledb_load(EagleDumpItem *dbDump)
{
    EagleDB *eagleDB;

    eagleDB = eagledb_create();

    char *dbDumpBytesPtr = dbDump->bytes;

    size_t numTables;

    // num tables
    memcpy(&numTables, dbDumpBytesPtr, sizeof(size_t));
    dbDumpBytesPtr += sizeof(size_t);

    if ( numTables == 0 )
        return eagleDB;

    for ( size_t i=0; i < numTables; i++ )
    {
        EagleDumpItem *thisTableDump;
        EagleTable *thisTable;

        Multi64Hashes keyHashes;

        // key hashes
        memcpy(&keyHashes, dbDumpBytesPtr, sizeof(Multi64Hashes));
        dbDumpBytesPtr += sizeof(Multi64Hashes);

        thisTableDump = (EagleDumpItem*)dbDumpBytesPtr;
        dbDumpBytesPtr += EAGLEDUMP_OFFSET_BYTES + thisTableDump->numBytes;

        thisTable = eagletable_load(thisTableDump);

        HashItem *thisHashItem;

        thisHashItem = hashitem_create_with_hashes(sized_ptr_t_create(&thisTable, sizeof(void*)), keyHashes);

        hashmap_insert_item_nolock(eagleDB->tables, thisHashItem);

    }


    return eagleDB;
}


void eagledb_destroy(EagleDB *eagleDB)
{
    HashItem **allTableItems;
    size_t numTables;

    allTableItems = hashmap_get_all_items(eagleDB->tables, &numTables);

    for( size_t i=0; i < numTables; i++ )
    {
        EagleTable **tablePtr = (EagleTable**)allTableItems[i]->data;
        eagletable_destroy( tablePtr[0] );
    }

    je_free(allTableItems);

    hashmap_destroy(eagleDB->tables);

    eagle_delayedfree_queue_destroy( eagleDB->delayedFreeQueue );

    je_free(eagleDB);
}

void eagledb_reaper_launch(EagleDB *eagleDB)
{
    Eagle_DelayedFree_Queue *delayedFreeQueue;

    if ( unlikely(eagleDB->delayedFreeQueue != NULL ) )
    {
        eagle_delayedfree_reaper_stop_and_join( eagleDB->delayedFreeQueue );
    }

    delayedFreeQueue = eagleDB->delayedFreeQueue = eagle_delayedfree_queue_create();

    eagle_delayedfree_reaper_start( & eagleDB->delayedFreeQueue );

    EagleTable ***tablePtrs;
    size_t numTables;

    tablePtrs = (EagleTable ***) hashmap_get_all_values(eagleDB->tables, &numTables);

    for ( size_t i=0; i < numTables; i++ )
    {
        EagleTable **tablePtr = tablePtrs[i];

        eagletable_set_delayedfree_queue( *tablePtr, delayedFreeQueue );
    }

    je_free(tablePtrs);

}


EagleTable *eagledb_create_table(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t_list indexFieldNames, EagleTableIndex_Type *indexTypes, EagleSchema_Field_Collection *schemaFieldCollection)
{

    HashItem *existingEagleTableHashItem = hashmap_find_item_by_key(eagleDB->tables, tableName);

    if ( existingEagleTableHashItem != NULL )
    {
        // TODO: Table Exists, wut do?  Modify indexes? Clean exit? Error?
        return NULL;
    }

    EagleTable *newTable;
    HashItem *tableHashItem;
    Multi64Hashes keyHashes = { .fastHash = FAST_HASH_FUNC_SPTR(tableName), .xxHash = { .low64=0, .high64=0 } , .sourceSize=sizeof(void*)};

    newTable = eagletable_create( tableName, indexFieldNames, indexTypes, schemaFieldCollection);

    eagletable_set_delayedfree_queue( newTable, eagleDB->delayedFreeQueue );

    tableHashItem = hashitem_create_with_hashes(sized_ptr_t_create(&newTable, sizeof(void*)), keyHashes);

    hashmap_insert_item(eagleDB->tables, tableHashItem);

    // Add our table as a direct pointer, so we don't store the objecct itself
//    hashmap_insert(eagleDB->tables, tableName, sized_ptr_t_create(&newTable, sizeof(void*)));

    return newTable;
}

bool eagledb_optimize_table(EagleDB *eagleDB, sized_ptr_t tableName)
{

    uint64_t fastHash;

    fastHash = FAST_HASH_FUNC_SPTR(tableName);


    HashItem *oldTableHashItem = hashmap_find_item_by_fast_hash(eagleDB->tables, fastHash);
    if ( oldTableHashItem == NULL )
    {
        // Table does not exist
        pt_print_client_error(
            PT_STATSTR("Error: Failed to optimize table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(". Did not find old table on first search\n")
        );
        return false;
    }

    EagleTable **oldTablePtr;

    oldTablePtr = (EagleTable**) oldTableHashItem->data;

    EagleTable *oldTable;

    oldTable = *oldTablePtr;


    EagleTable *newTable;

    newTable = eagletable_reload(oldTable);

    HashItem *newTableHashItem;

    newTableHashItem = hashitem_create_with_hashes(sized_ptr_t_create(&newTable, sizeof(void*)), oldTableHashItem->keyHashes);

    HashItem *swappedItem;

    swappedItem = hashmap_swap_item_by_fasthash( eagleDB->tables, fastHash, newTableHashItem);

    if ( !swappedItem )
    {
        pt_print_client_error(
            PT_STATSTR("Error: Failed to optimize table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(". Did not find old table.\n")
        );

        return false;
    }
    else if ( swappedItem != oldTableHashItem )
    {
        pt_print_client_error(
            PT_STATSTR("Error: Failed to optimize table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(". Swapped table did not match old table? Race condition detected \n")
        );
        return false;
    }

    eagle_delayedfree( eagleDB->delayedFreeQueue, oldTable, eagletable_destroy_from_dfq, 30);
    eagle_delayedfree( eagleDB->delayedFreeQueue, swappedItem, je_free, 15 );

    return true;
}

bool eagledb_drop_table(EagleDB *eagleDB, sized_ptr_t tableName)
{
    HashItem *existingEagleTableHashItem = hashmap_remove_by_fasthash(eagleDB->tables, FAST_HASH_FUNC_SPTR(tableName));

    if ( existingEagleTableHashItem == NULL )
    {
        // No table
        pt_print_client_error(
            PT_STATSTR("ERROR: Cannot drop table. No such table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR("\n")
        );
        return false;
    }

    EagleTable **oldTablePtr;

    oldTablePtr = (EagleTable**)existingEagleTableHashItem->data;

    EagleTable *oldTable;

    oldTable = *oldTablePtr;

    eagletable_destroy ( oldTable );

    return true;
}


bool eagledb_add_generator_sequence_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);
    if ( unlikely(!table) )
    {
        pt_print_client_error(
            PT_STATSTR("ERROR: Tried to add a sequence generator to a non-existent table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" !\n")
        );

        return false;
    }

    bool wasSuccess;

    uint64_t generatorFieldNameFastHash;

    generatorFieldNameFastHash = FAST_HASH_FUNC_SPTR( generatorFieldName );

    // TODO: We need to validate that they aren't adding this onto an existing field, and if they are that the data is fit (and we update our nextNum),
    //           otherwise we refuse to add it.
    wasSuccess = eagletable_generators_add_sequence_to_table( table, generatorFieldNameFastHash );

    if ( !wasSuccess )
    {
        // This is the only case we fail right now, message may have to be updated later if more reasons why
        pt_print_client_error(
            PT_STATSTR("ERROR: Failed to add uuid generator '"),
            PT_SIZED_PTR(generatorFieldName),
            PT_STATSTR("' to table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" ! Generator already exists\n")
        );

        return false;
    }

    return wasSuccess;

}

bool eagledb_remove_generator_sequence_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);
    if ( unlikely(!table) )
    {
        pt_print_client_error(
            PT_STATSTR("Error: Tried to remove a sequence generator from a non-existent table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" !\n")
        );

        return false;
    }

    bool wasSuccess;

    if ( SIZED_PTR_IS_NULL(generatorFieldName) == false )
    {
        uint64_t generatorFieldNameFastHash;

        generatorFieldNameFastHash = FAST_HASH_FUNC_SPTR( generatorFieldName );

        wasSuccess = eagletable_generators_remove_sequence_from_table_by_hash( table, generatorFieldNameFastHash );
    }
    else
    {
        wasSuccess = eagletable_generators_remove_sequence_from_table( table );
    }

    if ( !wasSuccess )
    {
        // This is the only case we fail right now, message may have to be updated later if more reasons why
        pt_print_client_error(
            PT_STATSTR("ERROR: Failed to remove sequence generator '"),
            PT_SIZED_PTR(generatorFieldName),
            PT_STATSTR("' to table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" ! Generator already exists\n") // is this true? There are other means. Need to work on error propigation
        );

        return false;
    }

    return wasSuccess;

}

bool eagledb_add_generator_uuid_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);
    if ( unlikely(!table) )
    {
        pt_print_client_error(
            PT_STATSTR("ERROR: Tried to add a UUID generator to a non-existent table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" !\n")
        );

        return false;
    }

    bool wasSuccess;

    uint64_t generatorFieldNameFastHash;

    generatorFieldNameFastHash = FAST_HASH_FUNC_SPTR( generatorFieldName );

    wasSuccess = eagletable_generators_add_uuid_to_table( table, generatorFieldNameFastHash );

    if ( !wasSuccess )
    {
        // This is the only case we fail right now, message may have to be updated later if more reasons why
        pt_print_client_error(
            PT_STATSTR("ERROR: Failed to remove UUID generator '"),
            PT_SIZED_PTR(generatorFieldName),
            PT_STATSTR("' to table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" ! Generator already exists\n") // is this true? There are other means. Need to work on error propigation
        );



        return false;
    }

    return wasSuccess;

}

bool eagledb_remove_generator_uuid_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t generatorFieldName)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);
    if ( unlikely(!table) )
    {
        pt_print_client_error(
            PT_STATSTR("ERROR: Tried to remove a UUID generator to a non-existent table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" !\n")
        );

        return false;
    }

    bool wasSuccess;

    if ( SIZED_PTR_IS_NULL(generatorFieldName) == false )
    {
        uint64_t generatorFieldNameFastHash;

        generatorFieldNameFastHash = FAST_HASH_FUNC_SPTR( generatorFieldName );

        wasSuccess = eagletable_generators_remove_uuid_from_table_by_hash( table, generatorFieldNameFastHash );
    }
    else
        wasSuccess = eagletable_generators_remove_uuid_from_table( table );

    if ( !wasSuccess )
    {
        // This is the only case we fail right now, message may have to be updated later if more reasons why
        pt_print_client_error(
            PT_STATSTR("ERROR: Failed to remove UUID generator '"),
            PT_SIZED_PTR(generatorFieldName),
            PT_STATSTR("' to table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" !\n") // TODO: Give a better error message
        );

        return false;
    }

    return wasSuccess;

}


bool eagledb_add_index_by_name(EagleDB *eagleDB, sized_ptr_t tableName, EagleTableIndex_Type indexType, sized_ptr_t indexFieldName)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);
    if ( unlikely(!table) )
    {
        pt_print_client_error(
            PT_STATSTR("ERROR: Tried to add an index to a non-existent table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" !\n")
        );

        return false;
    }

    bool wasSuccess;

    wasSuccess = eagletable_add_index_by_name( table, indexType, indexFieldName );

    if ( !wasSuccess )
    {
        // This is the only case we fail right now, message may have to be updated later if more reasons why
        pt_print_client_error(
            PT_STATSTR("ERROR: Failed to add index '"),
            PT_SIZED_PTR(indexFieldName),
            PT_STATSTR("' to table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" ! Index already exists!\n")
        );

        return false;
    }

    return wasSuccess;

}

bool eagledb_remove_index_by_name(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t indexFieldName)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);
    if ( unlikely(!table) )
    {
        pt_print_client_error(
            PT_STATSTR("ERROR: Tried to remove an index from a non-existent table "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" !\n")
        );
        return false;
    }

    bool wasSuccess;

    wasSuccess = eagletable_remove_index_by_name( table, indexFieldName );

    if ( !wasSuccess )
    {
        // This is the only case we fail right now, message may have to be updated later if more reasons why
        pt_print_client_error(
            PT_STATSTR("ERROR: Failed to remove index '"),
            PT_SIZED_PTR(indexFieldName),
            PT_STATSTR("' from table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR(" ! Index does not exist!\n")
        );
        return false;
    }

    return wasSuccess;

}

EagleTable *eagledb_get_table_by_fasthash(EagleDB *eagleDB, uint64_t tableNameFastHash)
{
    EagleTable **tablePtr;

    tablePtr = hashmap_find_value_by_fast_hash(eagleDB->tables, tableNameFastHash);;

    if ( ! tablePtr || !tablePtr[0] )
        return NULL;

    return tablePtr[0];
}

EagleTable *eagledb_get_table_by_name(EagleDB *eagleDB, sized_ptr_t tableName)
{
    return eagledb_get_table_by_fasthash(eagleDB, FAST_HASH_FUNC_SPTR ( tableName ) );
}

record_id_t eagledb_insert(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list fieldNameFastHashes, EagleQueryComponent_Constant *fieldValueConstants)
{
    // TODO: Reimplement single insert?
    record_id_t *insertedIds = eagledb_insert_multi(eagleDB, tableName, fieldNameFastHashes, &fieldValueConstants, 1);

    record_id_t ret;

    if ( !insertedIds )
        ret = 0;
    else
    {
        ret = insertedIds[0];
        je_free(insertedIds);
    }


    return ret;
}

/*    EagleTable *table;

    table = eagledb_get_table(eagleDB, tableName, tableNameSize);

    record_id_t eagleId;


    if ( unlikely( table == NULL ) )
    {
        // TODO CREATE ON INSERT. GOOD IDEA?

        // Create with no indexes, they can be added later.
        table = eagledb_create_table(eagleDB, tableName, tableNameSize, NULL, NULL, 0);
    }

    // TODO: Refactor this to use the stack instead of creating this on the heap
    EagleTableRecord *newRecord = eagletable_record_create_with_fields( sized_ptr_t_create_local(fieldNames, fieldNameSizes), sized_ptr_t_create_local(fieldValues, fieldValueSizes) );

    eagleId = eagletable_insert_record(table, newRecord);

    return eagleId;
*/
//}

record_id_t *eagledb_insert_multi(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list fieldNameFastHashes, EagleQueryComponent_Constant **fieldValueConstants, size_t numRecords)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);

    if (  table == NULL )
    {
        pt_print_client_error(
            PT_STATSTR("ERROR: Tried to insert "),
            PT_UINT64(numRecords),
            PT_STATSTR(" records into table '"),
            PT_SIZED_PTR(tableName),
            PT_STATSTR("' which does not exist!\n")
        );

        return 0;

    }

    uint32_t numFields;

    numFields = (uint32_t) U64_LIST_SIZE( fieldNameFastHashes );

    if ( unlikely(numFields == 0 || numRecords == 0 ) )
    {
        pt_print_client_error( PT_STATSTR("Tried to insert a record with 0 fields. No-can-do, buckaroo!\n"));
        return 0;
    }

    #ifdef EAGLETABLE_ENABLED_AUTOMATIC_RUNTIME_EXPANSION
      // AUTOMATIC EXPANSION NOTE: THIS CURRENTLY ACQUIRES A GLOBAL WRITE LOCK ON THE DB, EVERYTHING ELSE WILL DRAIN AND SPIN UNTIL COMPLETE
      eagletable_records_map_expand_if_needed( table, numRecords );
    #endif

    // Convert whatever input we got into expected types
    EagleSchema_Field_Type fieldTypes[ numFields ];
    memset(fieldTypes, 0x0, sizeof(EagleSchema_Field_Type) * numFields );

    sized_ptr_t_list *fieldValuesForInsert;

    char *fieldValuesForInsertBlock;

    fieldValuesForInsertBlock = je_malloc( (sizeof(sized_ptr_t_list) * numRecords) +
                                            (sizeof(sized_ptr_t) * numRecords * numFields)
    );

    fieldValuesForInsert = (sized_ptr_t_list *) fieldValuesForInsertBlock;

    fieldValuesForInsertBlock += sizeof( sized_ptr_t_list) * numRecords;

    size_t blockSize = sizeof(sized_ptr_t) * numFields;

    for ( size_t i=0; i < numRecords; i++ )
    {
        fieldValuesForInsert[i].numItems = numFields;
        fieldValuesForInsert[i].items = (sized_ptr_t *) fieldValuesForInsertBlock;


        fieldValuesForInsertBlock += blockSize;
    }


    eagletable_schema_get_field_types(table, fieldNameFastHashes, fieldTypes );

    for ( size_t recordNum=0; recordNum < numRecords; recordNum++ )
    {

        sized_ptr_t_list theseFieldValuesForInsertData = fieldValuesForInsert[recordNum];

        for ( uint32_t fieldNum=0; fieldNum < numFields; fieldNum++ )
        {
            EagleSchema_Field_Type thisFieldType;

            thisFieldType = fieldTypes[ fieldNum ];

            EagleQueryComponent_Constant *thisConstantPtr;
            EagleQueryComponent_Constant thisConstant;

            thisConstantPtr = & fieldValueConstants[ recordNum ] [ fieldNum ];

            thisConstant = *thisConstantPtr;

            if ( thisFieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
            {
                // Bytes is the ultimate wildcard! Do whatever you want, I don't care. No conversion for you!
                SIZED_PTR_LIST_ITEM(theseFieldValuesForInsertData, fieldNum)  = thisConstant.data;
                continue;
            }



            if ( unlikely( SIZED_PTR_SIZE(thisConstant.data) ) == 0 )
            {
                SIZED_PTR_LIST_ITEM(theseFieldValuesForInsertData, fieldNum ) = (sized_ptr_t){0};
                continue; // Nothing to do on a null field
            }

            if ( unlikely( SIZED_PTR_SIZE(thisConstant.data) != sizeof(uint64_t) ) )
            {
                _cowardly_refuse:
                pt_print_client_error( PT_STATSTR("Cowardly refusing to insert a non-numeric64 value into a numeric64 field.\n") );

                return 0; // Just kill the process in error

                // Zero-out the value. Ensure we don't insert an empty record later
                memset(thisConstantPtr, 0x0, sizeof(EagleQueryComponent_Constant) );
                continue;
            }

            EagleSchema_Field_Type providedFieldType;

            providedFieldType = thisConstant.dataType;

            if ( unlikely(providedFieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES ) )//|| providedFieldType == EAGLE_SCHEMA_FIELD_TYPE_NULL
            {
                goto _cowardly_refuse;
            }

            switch ( thisFieldType )
            {
                case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
                {

                    if ( providedFieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
                    {
                        int64_t insertingValue;

                        insertingValue = *( SIZED_PTR_AS(thisConstant.data, int64_t *) ); // Safe, we already have asserted it is not null

                        if ( unlikely(insertingValue < 0 ) )
                        {
                            pt_print_client_error( PT_STATSTR("Tried to insert a negative value ( "), PT_INT64( insertingValue ), PT_STATSTR ( " ) into unsigned field!\n"));
                            return 0;
                        }

                    }
                    else if ( providedFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                    {
                        // Downcast their float, or error on negative
                        double insertingValue;

                        insertingValue = *( SIZED_PTR_AS(thisConstant.data, double *) );
                        if ( unlikely(insertingValue < 0 ) )
                        {
                            pt_print_client_error( PT_STATSTR("Tried to insert a negative value ( "), PT_INT64( insertingValue ), PT_STATSTR ( " ) into unsigned field!\n"));
                            return 0;
                        }

                        *( SIZED_PTR_AS(thisConstant.data, uint64_t*) ) = (uint64_t) insertingValue;

                    }

                    break;
                }

                case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
                {
                    // We could check for range here against unsigned

                    if ( providedFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                    {
                        // Downcast their float
                        double insertingValue;

                        insertingValue = *( SIZED_PTR_AS(thisConstant.data, double *) );

                        *( SIZED_PTR_AS(thisConstant.data, int64_t *) ) = (int64_t) insertingValue;

                    }

                    break;
                }
                case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                {
                    // We could check for range here against doubles

                    if ( providedFieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
                    {
                        uint64_t insertingValue;

                        insertingValue = *( SIZED_PTR_AS(thisConstant.data, uint64_t *) );

                        *( SIZED_PTR_AS(thisConstant.data, double *) ) = (double) insertingValue;

                    }
                    else if ( providedFieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
                    {
                        int64_t insertingValue;

                        insertingValue = *( SIZED_PTR_AS(thisConstant.data, int64_t *) );

                        *( SIZED_PTR_AS(thisConstant.data, double *) ) = (double) insertingValue;
                    }

                    break;
                }

                default:
                    pt_print_client_error( PT_STATSTR("Unknown field type in insert.\n") );
                    return 0;

            } // switch on this field type

            SIZED_PTR_LIST_ITEM(theseFieldValuesForInsertData,  fieldNum ) = thisConstant.data;

        } // for each field

    } // for each fieldset (per record)


    // TODO: This is really old and we never ended up using these... just get rid of returning the internal ID, I guess.
    record_id_t *eagleIds;

    eagleIds = je_malloc( sizeof(record_id_t) * numRecords );

    for ( size_t recordNum=0; recordNum < numRecords; recordNum++ )
    {
        sized_ptr_t_list thisRecordFieldValues;

        thisRecordFieldValues = fieldValuesForInsert[recordNum];


        EagleTableRecord newRecord = eagletable_record_create_with_fieldhashes_and_values(fieldNameFastHashes, thisRecordFieldValues);
        eagleIds[recordNum] = eagletable_insert_record(table, &newRecord);

    }

    je_free(fieldValuesForInsert ); // This frees the whole block

    return eagleIds;

}


static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_equals(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, record_id_t_list *allRecordIds, size_t *outNumIds)
{
    sized_ptr_t compareData = comparison.rightSide.asConstant.data;


    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    size_t newNumMatchedRecordIds;

    EagleTableRecord_Field *results;

    results = eagletable_load_one_field_by_record_ids(table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, &newNumMatchedRecordIds);


    // TODO: What if results is null?

    record_id_t *manualFilteredRecordIds;

    bool isCompareDataNull;

    isCompareDataNull = SIZED_PTR_IS_NULL(compareData );

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * newNumMatchedRecordIds);
    size_t numManualFilteredRecordIds = 0;

    if ( likely( ! isCompareDataNull ) )
    {
        Multi64Hashes compareHashes;
        calculate_multi_hashes( compareData, &compareHashes );

        // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
        for ( size_t i=0; i < numLeftRecordIds; i++ )
        {
            if ( unlikely( HASHED_SIZED_PTR_IS_NULL(results[i]) ) )
                continue;

            if ( memcmp( &compareHashes, & HASHED_SIZED_PTR_HASH_DATA( results[i] ), sizeof(Multi64Hashes) ) == 0 )
            {
                manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                numManualFilteredRecordIds++;
            }

        }
    }
    else
    {

        // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
        for ( size_t i=0; i < numLeftRecordIds; i++ )
        {
            if ( HASHED_SIZED_PTR_IS_NULL( results[i] ) )
            {
                manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                numManualFilteredRecordIds++;
            }

        }
    }

    je_free(results);

    *outNumIds = numManualFilteredRecordIds;

    if ( unlikely(numManualFilteredRecordIds == 0 ) )
    {
        je_free(manualFilteredRecordIds);
        return NULL;
    }

    return manualFilteredRecordIds;

}

static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_in__constants(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds,  size_t *outNumIds)
{
    EagleQueryComponent_Constant constantSide;
    bool foundConstantSide;

    EagleQueryComponent_ConstantList constantListSide;
    bool foundConstantListSide;

    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
    {
        constantSide = comparison.leftSide.asConstant;

        if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST )
        {
            constantListSide = comparison.rightSide.asConstantList;
        }
        else
        {
            pt_print_stderr(PT_STATSTR("Got __in query, expected one side to be constant one to be constant list. Left was constant, right was: "),
                    PT_UINT64((uint64_t)comparison.rightSide.componentType),
                    PT_STATSTR("\n")
            );
            *outNumIds = 0;
            return NULL;
        }
    }
    else if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
    {
        constantSide = comparison.rightSide.asConstant;

        if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST )
        {
            constantListSide = comparison.leftSide.asConstantList;
        }
        else
        {
            pt_print_stderr(PT_STATSTR("Got __in query, expected one side to be constant one to be constant list. Right was constant, left was: "),
                    PT_UINT64((uint64_t)comparison.leftSide.componentType),
                    PT_STATSTR("\n")
            );
            *outNumIds = 0;
            return NULL;
        }
    }
    else
    {

        // If both sides are constant lists, call constant lists function. TODO: Make less indirection?

        pt_print_stderr(PT_STATSTR("Got __in query with unsupported types! leftSide is: "),
                            PT_UINT64( (uint64_t)comparison.leftSide.componentType),
                            PT_STATSTR(" and rightSide is: "),
                            PT_UINT64( (uint64_t)comparison.rightSide.componentType),
                            PT_STATSTR("\n")
        );
        *outNumIds = 0;
        return NULL;
    }

    size_t numItems;
    sized_ptr_t *items;

    numItems = constantListSide.numItems;
    items    = constantListSide.items;

    Multi64Hashes *allHashes;

    allHashes = constantListSide.itemDataHashes;

    Multi64Hashes constantSideHash;

    calculate_multi_hashes( constantSide.data, &constantSideHash );
    bool foundIt = false;

    if ( allHashes == NULL )
    {

        // TODO: Run a few in parallel, maybe use avx2 impl
        for ( size_t i=0; i < numItems; i++ )
        {
            Multi64Hashes thisHash;

            calculate_multi_hashes( items[i], &thisHash );

            foundIt = ( memcmp( & thisHash, &constantSideHash, sizeof(Multi64Hashes) ) == 0 );
            if ( foundIt )
                break;

        }

    }
    else
    {
        find_multi64_in_list( constantSideHash, allHashes, constantListSide.numItems, &foundIt);
    }

    if ( likely(foundIt) )
    {
        // TODO: If left record ids is null, do we return all record ids?
        *outNumIds = numLeftRecordIds;
        return leftRecordIds;
    }
    else
    {
        *outNumIds = 0;
        return NULL;
    }

}


static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_in(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, record_id_t_list *allRecordIds, size_t *outNumIds)
{

    // TODO: Implement _WITHDUPS and make unique for regular _IN

    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;

    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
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
        return _eagledb_filter_table_record_ids_comparison_manual_in__constants(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
    }

    if ( rightSide.componentType != EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST )
    {
        pt_print_client_error(PT_STATSTR("Expected a list for manual __in filter. Failing query.\n") );
        *outNumIds = 0;
        return NULL;
    }
    else if ( rightSide.asConstantList.numItems == 0 )
    {
        pt_print_stderr(PT_STATSTR("Got __in filter for a list of 0 items.. I guess valid, but probably a mistake.\n") );
        *outNumIds = 0;
        return NULL;
    }

    bool withDups;

    withDups = !! ( comparison.operationType == EAGLEFILTER_COMPARISON_OPERATION_IN_WITHDUP );


    uint64_t fieldNameFastHash;

    fieldNameFastHash = leftSide.asFieldHashed.fieldNameFastHash;

    size_t numItems;
    sized_ptr_t *items;

    numItems = rightSide.asConstantList.numItems;
    items    = rightSide.asConstantList.items;

    Multi64Hashes *allHashes; // = NULL;
    bool calculatedHashes;


    allHashes = rightSide.asConstantList.itemDataHashes;
    size_t numAllHashes = 0;

    Eagle_DelayedFree_Queue *delayedFreeQueue;
    delayedFreeQueue = table->delayedFreeQueue;

    if ( ! withDups )
    {
        EagleRBTree_multi64hash *allHashesTree;

        allHashesTree = eagle_rbtree_create_multi64hash();
        if ( allHashes == NULL )
        {
            allHashes = je_malloc( sizeof(Multi64Hashes) * numItems );
            numAllHashes = 0;

            for ( size_t i=0; i < numItems; i++ )
            {
                bool wasUnique;

                Multi64Hashes thisItemHash;
                calculate_multi_hashes( items[i], & thisItemHash );

                wasUnique = eagle_rbtree_insert_nolock_multi64hash(allHashesTree, thisItemHash, 1, true);

                if ( wasUnique )
                {
                    allHashes[ numAllHashes++ ] = thisItemHash;
                }

            }

        }
        else
        {
            Multi64Hashes *uniqueHashes;

            uniqueHashes = je_malloc( sizeof(Multi64Hashes) * numItems );
            numAllHashes = 0;

            for ( size_t i=0; i < numItems; i++ )
            {
                bool wasUnique;

                Multi64Hashes thisItemHash;
                thisItemHash = allHashes[i];

                wasUnique = eagle_rbtree_insert_nolock_multi64hash(allHashesTree, thisItemHash, 1, true);

                if ( wasUnique )
                {
                    uniqueHashes[ numAllHashes++ ] = thisItemHash;
                }

            }

            allHashes = uniqueHashes;

        }

        eagle_delayedfree( delayedFreeQueue, allHashesTree, eagle_rbtree_destroy_ptr_multi64hash, 3 );

        calculatedHashes = true; // we need to free later


    }
    else
    {
        // with dups, no unique split
        if ( allHashes == NULL )
        {
            allHashes = je_malloc( sizeof(Multi64Hashes) * numItems );
            numAllHashes = 0;

            for ( size_t i=0; i < numItems; i++ )
            {
                Multi64Hashes thisItemHash;
                calculate_multi_hashes( items[i], & thisItemHash );

                allHashes[ numAllHashes++ ] = thisItemHash;
            }

            calculatedHashes = true;

        }
        else
        {
            numAllHashes = rightSide.asConstantList.numItems;

            calculatedHashes = false;

        }

    }


    size_t newNumMatchedRecordIds;

    EagleTableRecord_Field     *results;
    EagleRBTree_multi64hash    *resultHashToRecordIdsTree;

    // TODO: Can this be left record ids? Can we use prevStageTableData instead, when available?
    results = eagletable_load_one_field_by_record_ids(table, *allRecordIds, fieldNameFastHash, &newNumMatchedRecordIds);

    resultHashToRecordIdsTree = eagle_rbtree_create_multi64hash();

    record_id_t *allRecordIdsData;
    size_t      numAllRecordIds;

    allRecordIdsData = RECORD_ID_LIST_ALL(*allRecordIds);
    numAllRecordIds  = RECORD_ID_LIST_SIZE(*allRecordIds);

    // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
    for ( size_t i=0; i < numAllRecordIds; i++ )
    {
        if ( unlikely( HASHED_SIZED_PTR_IS_NULL(results[i]) ) )
            continue;

//        fprintf(stderr, "Adding relation from %lu -> %lu\n", * HASHED_SIZED_PTR_AS( results[i], uint64_t *), allRecordIdsData[i]);

        eagle_rbtree_insert_nolock_multi64hash( resultHashToRecordIdsTree, HASHED_SIZED_PTR_HASH_DATA( results[i] ), allRecordIdsData[i], false );
    }

    record_id_t *theseMatchedRecordIds;
    size_t       numTheseMatchedRecordIds;

    theseMatchedRecordIds = eagle_rbtree_find_record_ids_value_in_multi64hash( resultHashToRecordIdsTree, allHashes, numAllHashes, & numTheseMatchedRecordIds );

/*
    fprintf(stderr, "YYYYYYYYYYYYYYYYYYYYYYYYY MANUAL\n\n");
    for ( size_t i=0; i < numTheseMatchedRecordIds; i++ )
    {
        fprintf(stderr, "\t%lu\n", theseMatchedRecordIds[i]);
    }
    fprintf(stderr, "!!!!YYYYYYYYYYYYYYYYYYYYY MANUAL\n\n");
*/

    eagle_delayedfree( delayedFreeQueue, resultHashToRecordIdsTree, eagle_rbtree_destroy_ptr_multi64hash, 3 );

    if ( calculatedHashes )
        je_free(allHashes);

    je_free(results);

    *outNumIds = numTheseMatchedRecordIds;

    return theseMatchedRecordIds;
}

static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_notin(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds)
{
    // TODO: Implement _WITHDUPS and make unique for regular _IN

    if ( comparison.rightSide.componentType != EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST )
    {
        pt_print_client_error(PT_STATSTR("Expected a list for manual __notin filter. Failing query.\n") );
        *outNumIds = 0;
        return NULL;
    }
    else if ( comparison.rightSide.asConstantList.numItems == 0 )
    {
        pt_print_stderr(PT_STATSTR("Got __in filter for a list of 0 items.. I guess valid, but probably a mistake.\n") );
        *outNumIds = 0;
        return NULL;
    }

    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    size_t numItems;
    sized_ptr_t *items;

    numItems = comparison.rightSide.asConstantList.numItems;
    items    = comparison.rightSide.asConstantList.items;

    Multi64Hashes *allHashes;
    bool calculatedHashes = false;

    allHashes = comparison.rightSide.asConstantList.itemDataHashes;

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

    size_t newNumMatchedRecordIds;

    EagleTableRecord_Field *results;

    results = eagletable_load_one_field_by_record_ids(table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, &newNumMatchedRecordIds);


    // TODO: What if results is null?

    record_id_t *manualFilteredRecordIds;

    bool hasANull = false; // TODO: Handle NULL in list

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * newNumMatchedRecordIds);
    size_t numManualFilteredRecordIds = 0;

    // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
    for ( size_t i=0; i < numLeftRecordIds; i++ )
    {
        if ( unlikely( HASHED_SIZED_PTR_IS_NULL(results[i]) ) )
            continue;

        if ( ! multi64_in_list( HASHED_SIZED_PTR_HASH_DATA( results[i] ), allHashes, numItems ) )
        {
            manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
            numManualFilteredRecordIds++;
        }

    }

    je_free(results);

    if ( calculatedHashes )
        je_free( allHashes );


    *outNumIds = numManualFilteredRecordIds;

    if ( unlikely(numManualFilteredRecordIds == 0 ) )
    {
        je_free(manualFilteredRecordIds);
        return NULL;
    }

    return manualFilteredRecordIds;
}


static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_notequals(EagleTable *table, EagleFilter_Comparison comparison, record_id_t *leftRecordIds, size_t numLeftRecordIds, record_id_t_list *allRecordIds, size_t *outNumIds)
{
    sized_ptr_t compareData = comparison.rightSide.asConstant.data;


    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    size_t newNumMatchedRecordIds;

    EagleTableRecord_Field *results;

    results = eagletable_load_one_field_by_record_ids(table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, &newNumMatchedRecordIds);


    record_id_t *manualFilteredRecordIds;

    bool isCompareDataNull;

    isCompareDataNull = SIZED_PTR_IS_NULL(compareData );



    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * newNumMatchedRecordIds);
    size_t numManualFilteredRecordIds = 0;

    // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds

    if ( likely( ! isCompareDataNull ) )
    {
        Multi64Hashes compareHashes;
        calculate_multi_hashes( compareData, &compareHashes );

        for ( size_t i=0; i < numLeftRecordIds; i++ )
        {
            if ( unlikely( HASHED_SIZED_PTR_IS_NULL(results[i]) ) )
                continue;

            if ( memcmp( &compareHashes, & HASHED_SIZED_PTR_HASH_DATA(results[i]), sizeof(Multi64Hashes) ) != 0 )
            {
                manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                numManualFilteredRecordIds++;
            }

        }
    }
    else
    {

        if ( leftRecordIds == NULL )
        {
            // For manual path, we know this is already allocated
            leftRecordIds = RECORD_ID_LIST_ALL(*allRecordIds);
            numLeftRecordIds = RECORD_ID_LIST_SIZE(*allRecordIds);
        }

        // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
        for ( size_t i=0; i < numLeftRecordIds; i++ )
        {
            if ( ! HASHED_SIZED_PTR_IS_NULL(results[i]) )
            {
                manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                numManualFilteredRecordIds++;
            }

        }

        // if ( used all record ids )
        //leftRecordIds = NULL;
        //numLeftRecordIds = 0;

    }

    je_free(results);

    *outNumIds = numManualFilteredRecordIds;

    if ( unlikely(numManualFilteredRecordIds == 0 ) )
    {
        je_free(manualFilteredRecordIds);
        return NULL;
    }

    return manualFilteredRecordIds;

}

static record_id_t *_eagledb_filter_table_record_ids_comparison_equals(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, EagleTableIndex *fieldIndex, record_id_t_list *allRecordIds, size_t *outNumIds)
{
    // TODO: REWRITE THIS SO LEFT ISNT ALWAYS A FETCH FIELD?



    // Get the index HashMap for this field name (leftSideValue)

    switch ( fieldIndex->indexType )
    {

        case EAGLETABLE_INDEX_TYPE_BYTES:
        {

            ChainMap *fieldValueToIdsMap = AS_EAGLETABLE_INDEX_BYTES(fieldIndex)->valueToIdsMap;

            size_t numTheseMatchedIds;

            // TODO: REWRITE RIGHT SIDE TO SUPPORT OTHER THAN CONSTANT VALUE?
            // Find ids by the requested value. NOTE: We get back a list of pointers we need to dereference
            record_id_t *theseMatchedIds;
            if ( likely( SIZED_PTR_SIZE(comparison.rightSide.asConstant.data) > 0 ) )
            {
                theseMatchedIds = (record_id_t *) chainmap_find_derefed_values_by_key(fieldValueToIdsMap, comparison.rightSide.asConstant.data, &numTheseMatchedIds);
            }
            else
            {
                record_id_t *nonNullIds;
                size_t numNonNullIds;

                nonNullIds = (record_id_t*) chainmap_get_all_derefed_values( fieldValueToIdsMap, &numNonNullIds );

                uint64_t *otherList;
                size_t    numOtherList;

                if ( leftRecordIds == NULL )
                {
                    // If no left ids, diff against all
                    if ( likely( RECORD_ID_LIST_IS_NULL(*allRecordIds) ) )
                        *allRecordIds = eagletable_get_all_record_ids(table);

                    otherList = RECORD_ID_LIST_ALL(*allRecordIds);
                    numOtherList = RECORD_ID_LIST_SIZE(*allRecordIds);
                }
                else
                {
                    otherList = (uint64_t*)leftRecordIds;
                    numOtherList = numLeftRecordIds;
                }

                theseMatchedIds = eagleset_positiveunique64_difference_list(otherList, numOtherList, nonNullIds, numNonNullIds, &numTheseMatchedIds);

                je_free(nonNullIds);

            }

            if ( unlikely(numTheseMatchedIds == 0 ) )
            {
                *outNumIds = 0;
                return NULL;
            }

            *outNumIds = numTheseMatchedIds;

            return theseMatchedIds;

            break;
        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        {

            EagleRBTree_unsigned *fieldValueToIdsTreeUnsigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeUnsigned;

            uint64_t searchValueUnsigned;
            bool     wasReadValueSuccessUnsigned;
            bool     isSearchValueNullUnsigned;

            searchValueUnsigned = sized_ptr_t_as_uint64( comparison.rightSide.asConstant.data, &isSearchValueNullUnsigned, &wasReadValueSuccessUnsigned);

            if ( ! wasReadValueSuccessUnsigned )
            {
                // prints to stderr in the above function, so just return null.
                *outNumIds = 0;

                pt_print_client_error(
                    PT_STATSTR("ERROR: Panic: User tried to use a numeric _eq search with an invalid value! (maybe as a string?)\n")
                );

                return NULL;
            }

            if ( likely( isSearchValueNullUnsigned == false ) )
            {
                return (record_id_t*) eagle_rbtree_find_record_ids_value_eq_unsigned(fieldValueToIdsTreeUnsigned, searchValueUnsigned, outNumIds);
            }
            else
            {
                // TODO: Diff this against left record ids
                record_id_t *nonNullIds;
                size_t numNonNullIds;

                nonNullIds = (record_id_t*)eagle_rbtree_find_all_record_ids_unsigned(fieldValueToIdsTreeUnsigned, & numNonNullIds);

                uint64_t *otherList;
                size_t    numOtherList;

                if ( leftRecordIds == NULL )
                {
                    // If no left ids, diff against all
                    if ( likely( RECORD_ID_LIST_IS_NULL(*allRecordIds) ) )
                        *allRecordIds = eagletable_get_all_record_ids(table);

                    otherList = RECORD_ID_LIST_ALL(*allRecordIds);
                    numOtherList = RECORD_ID_LIST_SIZE(*allRecordIds);
                }
                else
                {
                    otherList = (uint64_t*)leftRecordIds;
                    numOtherList = numLeftRecordIds;
                }

                record_id_t *theseMatchedIds;
                theseMatchedIds = eagleset_positiveunique64_difference_list(otherList, numOtherList, nonNullIds, numNonNullIds, outNumIds);

                je_free(nonNullIds);

                return theseMatchedIds;

            }
            break;

        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        {

            EagleRBTree_signed *fieldValueToIdsTreeSigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeSigned;

            int64_t searchValueSigned;
            bool     wasReadValueSuccessSigned;
            bool     isSearchValueNullSigned;

            searchValueSigned = sized_ptr_t_as_int64( comparison.rightSide.asConstant.data, &isSearchValueNullSigned, &wasReadValueSuccessSigned);

            // TODO: IS NULL IS VALID HERE

            if ( ! wasReadValueSuccessSigned )
            {
                // prints to stderr in the above function, so just return null.
                *outNumIds = 0;

                pt_print_client_error(
                    PT_STATSTR("ERROR: Panic: User tried to use a numeric _eq search with an invalid value! (maybe as a string?)\n")
                );

                return NULL;
            }

            if ( likely( isSearchValueNullSigned == false ) )
                return (record_id_t*) eagle_rbtree_find_record_ids_value_eq_signed(fieldValueToIdsTreeSigned, searchValueSigned, outNumIds);
            else
            {
                // TODO: Diff this against left record ids
                record_id_t *nonNullIds;
                size_t numNonNullIds;

                nonNullIds = (record_id_t*)eagle_rbtree_find_all_record_ids_signed(fieldValueToIdsTreeSigned, &numNonNullIds);

                uint64_t *otherList;
                size_t    numOtherList;

                if ( leftRecordIds == NULL )
                {
                    // If no left ids, diff against all
                    if ( likely( RECORD_ID_LIST_IS_NULL(*allRecordIds) ) )
                        *allRecordIds = eagletable_get_all_record_ids(table);

                    otherList = RECORD_ID_LIST_ALL(*allRecordIds);
                    numOtherList = RECORD_ID_LIST_SIZE(*allRecordIds);
                }
                else
                {
                    otherList = (uint64_t*)leftRecordIds;
                    numOtherList = numLeftRecordIds;
                }

                record_id_t *theseMatchedIds;
                theseMatchedIds = eagleset_positiveunique64_difference_list(otherList, numOtherList, nonNullIds, numNonNullIds, outNumIds);

                je_free(nonNullIds);

                return theseMatchedIds;

            }
            break;

        }

    }

    fprintf(stderr, "Unsupported index type for equals: %u\n", fieldIndex->indexType);
    return NULL;

}

static record_id_t *_eagledb_filter_table_record_ids_comparison_in(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, EagleTableIndex *fieldIndex, size_t *outNumIds)
{

    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;

    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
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
//    fprintf(stderr, "in filter on %lu items\n", rightSide.asConstantList.numItems);

    // Get the index HashMap for this field name (leftSideValue)

    bool withDups;

    withDups = !! ( comparison.operationType == EAGLEFILTER_COMPARISON_OPERATION_IN_WITHDUP );

    switch ( fieldIndex->indexType )
    {

        case EAGLETABLE_INDEX_TYPE_BYTES:
        {

            ChainMap *fieldValueToIdsMap = AS_EAGLETABLE_INDEX_BYTES(fieldIndex)->valueToIdsMap;

            size_t numTheseMatchedIds;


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


            Multi64Hashes_SplitBuckets *splitBuckets;

            splitBuckets = chainmap_splitbuckets_create( fieldValueToIdsMap, allHashes, numItems );

            record_id_t *theseMatchedIds;

            if ( withDups )
            {
                // TODO: Implement an ordered splitbucket so we can compare directly with the id list
                pt_print_client_error(PT_STATSTR("ERROR: IN_WITHDUPS not currently supported on `bytes` fields. Running non-dup result... Check back later!\n"));
            }

            theseMatchedIds = (record_id_t *) chainmap_splitbuckets_find_derefed_values_by_keyhashes( fieldValueToIdsMap, splitBuckets, &numTheseMatchedIds);

            hashmap_splitbuckets_destroy( splitBuckets );

            if ( calculatedHashes )
                je_free( allHashes );


            if ( unlikely(numTheseMatchedIds == 0 ) )
            {
                *outNumIds = 0;
                return NULL;
            }

            *outNumIds = numTheseMatchedIds;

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
                }
                else
                {
                    allValues[numAllValues] = searchValueUnsigned;
                    numAllValues++;
                }
            }

            if ( ! withDups )
            {
                uint64_t *uniqueValues;

                uniqueValues = eagleset_make_unique( allValues, numAllValues, &numAllValues );

                je_free(allValues);

                allValues = uniqueValues;
            }

            record_id_t *theseMatchedIds;

            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_unsigned(fieldValueToIdsTreeUnsigned, allValues, numAllValues, outNumIds );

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
                }
                else
                {
                    allValues[numAllValues] = searchValueSigned;
                    numAllValues++;
                }
            }

            if ( ! withDups )
            {
                uint64_t *uniqueValues;

                uniqueValues = eagleset_make_unique( (uint64_t*)allValues, numAllValues, &numAllValues );

                je_free(allValues);

                allValues = (int64_t*)uniqueValues;

            }

//            fprintf(stderr, "\tIntersecting with %lu values\n", numAllValues);

            record_id_t *theseMatchedIds;

            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_signed(fieldValueToIdsTreeSigned, allValues, numAllValues, outNumIds );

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
    }

    fprintf(stderr, "Unsupported index type for __in: %u\n", fieldIndex->indexType);
    return NULL;

}

static record_id_t *_eagledb_filter_table_record_ids_comparison_notin(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, EagleTableIndex *fieldIndex, record_id_t_list *allRecordIds, size_t *outNumIds)
{

    // TODO: Implement _WITHDUPS and make unique for regular _IN

    if ( comparison.rightSide.componentType != EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST )
    {
        pt_print_client_error(PT_STATSTR("Expected a list for indexed __notin filter. Failing query.\n") );
        *outNumIds = 0;
        return NULL;
    }
    else if ( comparison.rightSide.asConstantList.numItems == 0 )
    {
        pt_print_stderr(PT_STATSTR("Got __in filter for a list of 0 items.. I guess valid, but probably a mistake.\n") );
        *outNumIds = 0;
        return NULL;
    }

    record_id_t *theseMatchedIds;
    size_t numTheseMatchedIds;

    // Get the index HashMap for this field name (leftSideValue)

    switch ( fieldIndex->indexType )
    {

        case EAGLETABLE_INDEX_TYPE_BYTES:
        {

            ChainMap *fieldValueToIdsMap = AS_EAGLETABLE_INDEX_BYTES(fieldIndex)->valueToIdsMap;


            size_t numItems;
            sized_ptr_t *items;

            numItems = comparison.rightSide.asConstantList.numItems;
            items    = comparison.rightSide.asConstantList.items;

            Multi64Hashes *allHashes;
            bool calculatedHashes = false;

            allHashes = comparison.rightSide.asConstantList.itemDataHashes;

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

            Multi64Hashes_SplitBuckets *splitBuckets;

            splitBuckets = chainmap_splitbuckets_create( fieldValueToIdsMap, allHashes, numItems );



            theseMatchedIds = (record_id_t *) chainmap_splitbuckets_find_derefed_values_by_keyhashes( fieldValueToIdsMap, splitBuckets, &numTheseMatchedIds);

            hashmap_splitbuckets_destroy( splitBuckets );

            if ( calculatedHashes )
                je_free(allHashes);

            if ( unlikely(numTheseMatchedIds == 0 ) )
            {
                *outNumIds = 0;
                return NULL;
            }

            break;
        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        {
            EagleRBTree_unsigned *fieldValueToIdsTreeUnsigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeUnsigned;

            size_t numItems;
            sized_ptr_t *items;

            numItems = comparison.rightSide.asConstantList.numItems;
            items    = comparison.rightSide.asConstantList.items;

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
                }
                else
                {
                    allValues[numAllValues] = searchValueUnsigned;
                    numAllValues++;
                }
            }

            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_unsigned(fieldValueToIdsTreeUnsigned, allValues, numAllValues, &numTheseMatchedIds);

            je_free(allValues);

        }

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        {
            EagleRBTree_signed *fieldValueToIdsTreeSigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeSigned;

            size_t numItems;
            sized_ptr_t *items;

            numItems = comparison.rightSide.asConstantList.numItems;
            items    = comparison.rightSide.asConstantList.items;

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
                }
                else
                {
                    allValues[numAllValues] = searchValueSigned;
                    numAllValues++;
                }
            }

            theseMatchedIds = (record_id_t *) eagle_rbtree_find_record_ids_value_in_signed(fieldValueToIdsTreeSigned, allValues, numAllValues, &numTheseMatchedIds );

            je_free(allValues);

            break;
        }

        default:
        {


            fprintf(stderr, "Invalid index type for __notin\n");

            *outNumIds = 0;
            return NULL;

            break;
        }
    }


    const record_id_t *useLeftRecordIds;
    size_t    numUseLeftRecordIds;

    if ( leftRecordIds != NULL )
    {
        // If we have left record ids available, diff against them
        useLeftRecordIds = leftRecordIds;
        numUseLeftRecordIds = numLeftRecordIds;
    }
    else
    {

        if ( RECORD_ID_LIST_IS_NULL(*allRecordIds) )
            *allRecordIds = eagletable_get_all_record_ids(table);

        useLeftRecordIds = RECORD_ID_LIST_ALL(*allRecordIds);
        numUseLeftRecordIds = RECORD_ID_LIST_SIZE(*allRecordIds);;

        //freeUseLeft = true;

    }

    // apply the AND and intersect against the current running list.
    //  TODO: Support more than AND
    record_id_t *matchedRecordIds;
    size_t numMatchedRecordIds;

    matchedRecordIds = eagleset_positiveunique64_difference_list(useLeftRecordIds, numUseLeftRecordIds, theseMatchedIds, numTheseMatchedIds, &numMatchedRecordIds);

    //  free our tmp list of unrolled pointers
    je_free(theseMatchedIds);

//    if ( freeUseLeft )
//        je_free( (void*) useLeftRecordIds );

    if ( numMatchedRecordIds == 0 )
    {
        *outNumIds = 0;
        return NULL;
    }


    *outNumIds = numMatchedRecordIds;
    return matchedRecordIds;


}


static record_id_t *_eagledb_filter_table_record_ids_comparison_notequals(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, EagleTableIndex *fieldIndex, record_id_t_list *allRecordIds, size_t *outNumIds)
{
    // TODO: Assume right is a constant


    record_id_t *theseMatchedIds;
    size_t numTheseMatchedIds;


    switch ( fieldIndex->indexType )
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:

            // TODO: Make this a function
            ChainMap *fieldValueToIdsMap = eagletable_get_index_bytes_values_to_id_map(table, comparison.leftSide.asFieldHashed.fieldName);
            if ( unlikely(fieldValueToIdsMap == NULL ) )
            {
                // TODO: No null terminator
                fprintf(stderr, "PANIC! no index for %s\n", SIZED_PTR_AS(comparison.leftSide.asFieldHashed.fieldName, char*));
                return NULL;
            }


            // Check if it is a null check. I
            if ( likely( SIZED_PTR_SIZE( comparison.rightSide.asConstant.data) > 0 ) )
                theseMatchedIds  = (record_id_t*)chainmap_find_derefed_values_by_key(fieldValueToIdsMap, comparison.rightSide.asConstant.data, &numTheseMatchedIds);
            else
            {
                // IS NOT NULL check. Grab all record id values in this index, those are the ones which are not null.
                return (record_id_t*)chainmap_get_all_derefed_values( fieldValueToIdsMap, outNumIds);
            }

            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:

            EagleRBTree_unsigned *fieldValueToIdsTreeUnsigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeUnsigned;


            uint64_t searchValueUnsigned;
            bool     wasReadValueSuccessUnsigned;
            bool     isSearchValueNullUnsigned;

            searchValueUnsigned = sized_ptr_t_as_uint64( comparison.rightSide.asConstant.data, &isSearchValueNullUnsigned, &wasReadValueSuccessUnsigned);

            if ( ! wasReadValueSuccessUnsigned )
            {
                fprintf(stderr, "Panic: User tried to do numeric _ne search on an invalid value!\n");
                *outNumIds = 0;
                return NULL;
            }

            if ( ! isSearchValueNullUnsigned )
            {
                // These will be diffed against left side or all record ids to produce the result
                theseMatchedIds  = eagle_rbtree_find_record_ids_value_eq_unsigned( fieldValueToIdsTreeUnsigned, searchValueUnsigned, &numTheseMatchedIds);

            }
            else
            {
                // IS NOT NULL check. Grab all record id values in this index, those are the ones which are not null.
                return (record_id_t*)eagle_rbtree_find_all_record_ids_unsigned(fieldValueToIdsTreeUnsigned, outNumIds);
            }


            break;


        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:

            EagleRBTree_signed *fieldValueToIdsTreeSigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeSigned;


            int64_t searchValueSigned;
            bool     wasReadValueSuccessSigned;
            bool     isSearchValueNullSigned;

            searchValueSigned = sized_ptr_t_as_int64( comparison.rightSide.asConstant.data, &isSearchValueNullSigned, &wasReadValueSuccessSigned);

            if ( ! wasReadValueSuccessSigned )
            {
                fprintf(stderr, "Panic: User tried to do numeric _ne search on an invalid value!\n");
                *outNumIds = 0;
                return NULL;
            }

            if ( ! isSearchValueNullSigned )
            {
                // These will be diffed against left side or all record ids to produce the result
                theseMatchedIds  = eagle_rbtree_find_record_ids_value_eq_signed( fieldValueToIdsTreeSigned, searchValueSigned, &numTheseMatchedIds);

            }
            else
            {
                // IS NOT NULL check. Grab all record id values in this index, those are the ones which are not null.
                return (record_id_t*)eagle_rbtree_find_all_record_ids_signed(fieldValueToIdsTreeSigned, outNumIds);
            }


            break;

        default:


            fprintf(stderr, "Invalid index type for <>\n");

            *outNumIds = 0;
            return NULL;

            break;
    }


    const record_id_t *useLeftRecordIds;
    size_t    numUseLeftRecordIds;

    if ( leftRecordIds != NULL )
    {
        // If we have left record ids available, diff against them
        useLeftRecordIds = leftRecordIds;
        numUseLeftRecordIds = numLeftRecordIds;
    }
    else
    {

        if ( RECORD_ID_LIST_IS_NULL(*allRecordIds) )
            *allRecordIds = eagletable_get_all_record_ids(table);

        useLeftRecordIds = RECORD_ID_LIST_ALL(*allRecordIds);
        numUseLeftRecordIds = RECORD_ID_LIST_SIZE(*allRecordIds);;

        //freeUseLeft = true;

    }

    // apply the AND and intersect against the current running list.
    //  TODO: Support more than AND
    record_id_t *matchedRecordIds;
    size_t numMatchedRecordIds;

    matchedRecordIds = eagleset_positiveunique64_difference_list(useLeftRecordIds, numUseLeftRecordIds, theseMatchedIds, numTheseMatchedIds, &numMatchedRecordIds);

    //  free our tmp list of unrolled pointers
    je_free(theseMatchedIds);

//    if ( freeUseLeft )
//        je_free( (void*) useLeftRecordIds );

    if ( numMatchedRecordIds == 0 )
    {
        *outNumIds = 0;
        return NULL;
    }


    *outNumIds = numMatchedRecordIds;
    return matchedRecordIds;


}

// parent function of all the < > >= etc
static inline record_id_t *_eagledb_filter_table_record_ids_comparison_numeric64_unsigned(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds, EagleTableIndex *fieldIndex, EagleRBTree_SearchFunction_unsigned *rbtreeFuncPtr)
{
    // TODO: REWRITE THIS SO LEFT ISNT ALWAYS A FETCH FIELD?

    // Get the index HashMap for this field name (leftSideValue)

    switch ( fieldIndex->indexType )
    {

        case EAGLETABLE_INDEX_TYPE_BYTES:

            // TODO: NO NULL TERMINATOR
            fprintf(stderr, "Invalid index type '%s' for numeric64 comparison. Cannot use Bytes. Must use a Numeric64 index!\n", SIZED_PTR_AS(comparison.leftSide.asFieldHashed.fieldName, char*));
            *outNumIds = 0;
            return NULL;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:

            EagleRBTree_unsigned *fieldValueToIdsTreeUnsigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeUnsigned;

            uint64_t searchValueUnsigned;
            bool     wasReadValueSuccessUnsigned;
            bool     isSearchValueNullUnsigned;

            searchValueUnsigned = sized_ptr_t_as_uint64( comparison.rightSide.asConstant.data, &isSearchValueNullUnsigned, &wasReadValueSuccessUnsigned);

            if ( ! wasReadValueSuccessUnsigned )
            {
                // prints to stderr in the above function, so just return null.
                *outNumIds = 0;
                return NULL;
            }

            return (record_id_t*) rbtreeFuncPtr(fieldValueToIdsTreeUnsigned, searchValueUnsigned, outNumIds);

            break;

    }

    // TODO: No null terminator
    fprintf(stderr, "Unsupported index type on '%s' for numeric64 operation : %u\n", SIZED_PTR_AS(comparison.leftSide.asFieldHashed.fieldName, char*), fieldIndex->indexType);
    return NULL;

}

static inline record_id_t *_eagledb_filter_table_record_ids_comparison_range_numeric64_signed(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds, EagleTableIndex *fieldIndex, EagleFilter_Comparison_Operation_Type operationType)
{
    // We are known to have expected index type at this point

    // Get the index HashMap for this field name (leftSideValue)

    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;

    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
        {
            leftSide = comparison.leftSide;
            rightSide = comparison.rightSide;
        }
        else
        {
            goto _input_type_error;
        }
    }
    else if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
        {
            leftSide = comparison.rightSide;
            rightSide = comparison.leftSide;
        }
        else
        {
            goto _input_type_error;
        }
    }
    else
    {
        goto _input_type_error;
    }

    if ( 0 )
    {
        _input_type_error:
        pt_print_client_error( PT_STATSTR("Expected a field and a constant\n"));
        *outNumIds = 0;
        return NULL;
    }


    EagleSchema_Field_Type constantType;

    constantType = rightSide.asConstant.dataType;

    bool wasValueNull;
    bool wasValueConverted;

    NumericValue64 constantValue;

    switch ( constantType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:

            constantValue.asDouble = sized_ptr_t_as_double ( rightSide.asConstant.data, &wasValueNull,  &wasValueConverted );
            break;

        default:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:

            constantValue.asInt    = sized_ptr_t_as_int64( rightSide.asConstant.data, &wasValueNull, &wasValueConverted );
            break;
    }


    if ( wasValueNull || ! wasValueConverted )
    {
        // Tried to compare against NULL or some invalid value
        pt_print_client_error( PT_STATSTR("Tried to do range operation against a NULL or invalid value.\n") );
        *outNumIds = 0;
        return NULL;
    }


    EagleRBTree_signed *fieldValueToIdsTreeSigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeSigned;

    record_id_t *results;


    switch( operationType )
    {
        case EAGLEFILTER_COMPARISON_OPERATION_LT:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lt_force_double_signed( fieldValueToIdsTreeSigned, constantValue.asDouble, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lt_signed( fieldValueToIdsTreeSigned, constantValue.asInt , outNumIds);
            }
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_LTE:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lte_force_double_signed( fieldValueToIdsTreeSigned, constantValue.asDouble, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lte_signed( fieldValueToIdsTreeSigned, constantValue.asInt, outNumIds );
            }
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_GT:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gt_force_double_signed( fieldValueToIdsTreeSigned, constantValue.asDouble, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gt_signed( fieldValueToIdsTreeSigned, constantValue.asInt, outNumIds );
            }
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_GTE:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gte_force_double_signed( fieldValueToIdsTreeSigned, constantValue.asDouble, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gte_signed( fieldValueToIdsTreeSigned, constantValue.asInt, outNumIds );
            }
            break;
        }
        default:
            break;
    }

    pt_print_client_errorln( PT_STATSTR("Unsupported index type on field \""), PT_SIZED_PTR( leftSide.asFieldHashed.fieldName ), PT_STATSTR("\" for numeric64 operation: "), PT_UINT64(fieldIndex->indexType) );
    *outNumIds = 0;
    return NULL;

}

static inline record_id_t *_eagledb_filter_table_record_ids_comparison_range_numeric64_unsigned(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds, EagleTableIndex *fieldIndex, EagleFilter_Comparison_Operation_Type operationType)
{
    // We are known to have expected index type at this point


    // Get the index HashMap for this field name (leftSideValue)

    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;

    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
        {
            leftSide = comparison.leftSide;
            rightSide = comparison.rightSide;
        }
        else
        {
            goto _input_type_error;
        }
    }
    else if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
        {
            leftSide = comparison.rightSide;
            rightSide = comparison.leftSide;
        }
        else
        {
            goto _input_type_error;
        }
    }
    else
    {
        goto _input_type_error;
    }

    if ( 0 )
    {
        _input_type_error:
        pt_print_client_error( PT_STATSTR("Expected a field and a constant\n"));
        *outNumIds = 0;
        return NULL;
    }


    EagleSchema_Field_Type constantType;

    constantType = rightSide.asConstant.dataType;

    bool wasValueNull;
    bool wasValueConverted;

    NumericValue64 constantValue;

    switch ( constantType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:

            constantValue.asDouble = sized_ptr_t_as_double ( rightSide.asConstant.data, &wasValueNull,  &wasValueConverted );
            break;


        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:

            constantValue.asInt    = sized_ptr_t_as_int64( rightSide.asConstant.data, &wasValueNull, &wasValueConverted );
            break;

        default:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            constantValue.asUint  = sized_ptr_t_as_uint64( rightSide.asConstant.data, &wasValueNull, &wasValueConverted );
            break;
    }


    if ( wasValueNull || ! wasValueConverted )
    {
        // Tried to compare against NULL or some invalid value
        pt_print_client_error( PT_STATSTR("Tried to do range operation against a NULL or invalid value.\n") );
        *outNumIds = 0;
        return NULL;
    }


    EagleRBTree_unsigned *fieldValueToIdsTreeUnsigned = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeUnsigned;

    record_id_t *results;


    switch( operationType )
    {
        case EAGLEFILTER_COMPARISON_OPERATION_LT:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lt_force_double_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asDouble, outNumIds );
            }
            else if (unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lt_force_int64_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asInt, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lt_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asUint, outNumIds );
            }
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_LTE:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lte_force_double_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asDouble, outNumIds );
            }
            else if (unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lte_force_int64_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asInt, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_lte_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asUint, outNumIds );
            }
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_GT:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gt_force_double_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asDouble, outNumIds );
            }
            else if (unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gt_force_int64_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asInt, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gt_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asUint, outNumIds );
            }
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_GTE:
        {
            if ( unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gte_force_double_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asDouble, outNumIds );
            }
            else if (unlikely(constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED ))
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gte_force_int64_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asInt, outNumIds );
            }
            else
            {
                return (record_id_t *) eagle_rbtree_find_record_ids_value_gte_unsigned( fieldValueToIdsTreeUnsigned, constantValue.asUint, outNumIds );
            }
            break;
        }
        default:
            break;
    }

    pt_print_client_errorln( PT_STATSTR("Unsupported index type on field \""), PT_SIZED_PTR( leftSide.asFieldHashed.fieldName ), PT_STATSTR("\" for numeric64 operation: "), PT_UINT64(fieldIndex->indexType) );
    *outNumIds = 0;
    return NULL;

}

static inline record_id_t *_eagledb_filter_table_record_ids_comparison_range_numeric64_float(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds, EagleTableIndex *fieldIndex, EagleFilter_Comparison_Operation_Type operationType)
{
    // We are known to have expected index type at this point


    // Get the index HashMap for this field name (leftSideValue)

    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;

    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
        {
            leftSide = comparison.leftSide;
            rightSide = comparison.rightSide;
        }
        else
        {
            goto _input_type_error;
        }
    }
    else if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_CONSTANT )
        {
            leftSide = comparison.rightSide;
            rightSide = comparison.leftSide;
        }
        else
        {
            goto _input_type_error;
        }
    }
    else
    {
        goto _input_type_error;
    }

    if ( 0 )
    {
        _input_type_error:
        pt_print_client_error( PT_STATSTR("Expected a field and a constant\n"));
        *outNumIds = 0;
        return NULL;
    }


    EagleSchema_Field_Type constantType;

    constantType = rightSide.asConstant.dataType;

    bool wasValueNull;
    bool wasValueConverted;

    NumericValue64 constantValue;

    switch ( constantType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:

            constantValue.asDouble = sized_ptr_t_as_double ( rightSide.asConstant.data, &wasValueNull,  &wasValueConverted );
            break;


        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:

            constantValue.asInt    = sized_ptr_t_as_int64( rightSide.asConstant.data, &wasValueNull, &wasValueConverted );
            constantValue.asDouble = (double) constantValue.asInt;
            break;

        default:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            constantValue.asUint  = sized_ptr_t_as_uint64( rightSide.asConstant.data, &wasValueNull, &wasValueConverted );
            constantValue.asDouble = (double) constantValue.asUint;
            break;
    }


    if ( wasValueNull || ! wasValueConverted )
    {
        // Tried to compare against NULL or some invalid value
        pt_print_client_error( PT_STATSTR("Tried to do range operation against a NULL or invalid value.\n") );
        *outNumIds = 0;
        return NULL;
    }


    EagleRBTree_float *fieldValueToIdsTreeFloat = AS_EAGLETABLE_INDEX_NUMERIC64(fieldIndex)->tree.valueToIdsTreeFloat;

    record_id_t *results;


    switch( operationType )
    {
        case EAGLEFILTER_COMPARISON_OPERATION_LT:
        {
            return (record_id_t *) eagle_rbtree_find_record_ids_value_lt_float( fieldValueToIdsTreeFloat, constantValue.asDouble, outNumIds );
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_LTE:
        {
            return (record_id_t *) eagle_rbtree_find_record_ids_value_lte_float( fieldValueToIdsTreeFloat, constantValue.asDouble, outNumIds );
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_GT:
        {
            return (record_id_t *) eagle_rbtree_find_record_ids_value_gt_float( fieldValueToIdsTreeFloat, constantValue.asDouble, outNumIds );
            break;
        }
        case EAGLEFILTER_COMPARISON_OPERATION_GTE:
        {
            return (record_id_t *) eagle_rbtree_find_record_ids_value_gte_float( fieldValueToIdsTreeFloat, constantValue.asDouble, outNumIds );
            break;
        }
        default:
            break;
    }

    pt_print_client_errorln( PT_STATSTR("Unsupported index type on field \""), PT_SIZED_PTR( leftSide.asFieldHashed.fieldName ), PT_STATSTR("\" for numeric64 operation: "), PT_UINT64(fieldIndex->indexType) );
    *outNumIds = 0;
    return NULL;

}

// TODO: Can we refactor this better? for choosing signed or unsigned version of rbtree?
EagleTableIndex *_eagledb_get_index_for_comparison(EagleTable *table, EagleFilter_Comparison comparison)
{
    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
        return eagletable_get_index_for_field_by_fasthash( table, comparison.leftSide.asFieldHashed.fieldNameFastHash );

    if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
        return eagletable_get_index_for_field_by_fasthash( table, comparison.rightSide.asFieldHashed.fieldNameFastHash );

    return NULL;
}

static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_lt(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds)
{

    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    EagleSchema_Field_Type fieldType;

    fieldType = eagletable_schema_get_field_type(table, fieldNameFastHash );

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;

    record_id_t *manualFilteredRecordIds;

    EagleSchema_Field_Type constantType;

    constantType = comparison.rightSide.asConstant.dataType;

    if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        constantType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;


    bool comparisonIsNull;
    bool comparisonSuccessfulRead;

    uint64_t comparisonValueBox[1];

    uint64_t *comparisonValueBoxAsUint = (uint64_t *) comparisonValueBox;
    int64_t  *comparisonValueBoxAsInt  = (int64_t  *) comparisonValueBox;
    double   *comparisonValueBoxAsDouble = (double *) comparisonValueBox;

    // Extract constant field as its own type
    switch( constantType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            *comparisonValueBoxAsUint = sized_ptr_t_as_uint64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
            *comparisonValueBoxAsDouble = sized_ptr_t_as_double( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;

        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        default:
            *comparisonValueBoxAsInt = sized_ptr_t_as_int64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
    }

    if ( unlikely( ! comparisonSuccessfulRead ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Failed to load comparison, not a number.\n")
        );
        *outNumIds = 0;
        return NULL;
    }

    if ( unlikely( comparisonIsNull ) )
    {
        pt_print_client_error(PT_STATSTR("FATAL: Cannot compare null as a number.\n"));
        *outNumIds = 0;
        return NULL;
    }

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * numLeftRecordIds);
    size_t numManualFilteredRecordIds = 0;



    EagleSchema_Field_Type convertToType;

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsUint;
        }
        else if (constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsInt;
        }

        convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
    }
    else if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else
        {
            convertToType = constantType;
        }
        // int64 will happen automatically, overflow is the difference.
    }
    else // EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsInt = (int64_t) *comparisonValueBoxAsUint; // force the overflow here to preserve sign for valid values
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
        else
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
    }

    NumericValue64 *convertedFieldValues;
    bool           successfulConversion[ numLeftRecordIds ];

    convertedFieldValues = eagletable_load_and_convert_one_field_by_record_ids( table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, convertToType, successfulConversion);


    switch( convertToType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
        {
            uint64_t comparisonValue = *comparisonValueBoxAsUint;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                uint64_t leftSideValue;

                leftSideValue = convertedFieldValues[i].asUint;

                if ( leftSideValue < comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }
            }
            break;
        }
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
        {
            double comparisonValue = *comparisonValueBoxAsDouble;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                double leftSideValue;

                leftSideValue = convertedFieldValues[i].asDouble;

                if ( leftSideValue < comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }
        default:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        {
            int64_t comparisonValue = *comparisonValueBoxAsInt;

            // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                int64_t leftSideValue;
                bool leftSideIsNull;
                bool leftSideSuccessfulRead;


                leftSideValue = convertedFieldValues[i].asInt;

                if ( leftSideValue < comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }

    } // switch on field type



    je_free(convertedFieldValues);

    *outNumIds = numManualFilteredRecordIds;

    if ( numManualFilteredRecordIds == 0 )
        return NULL;

    manualFilteredRecordIds = je_realloc(manualFilteredRecordIds, sizeof(record_id_t) * numManualFilteredRecordIds );

    return manualFilteredRecordIds;

}


static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_lte(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds)
{

    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    EagleSchema_Field_Type fieldType;

    fieldType = eagletable_schema_get_field_type(table, fieldNameFastHash );

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;

    record_id_t *manualFilteredRecordIds;

    EagleSchema_Field_Type constantType;

    constantType = comparison.rightSide.asConstant.dataType;

    if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        constantType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;


    bool comparisonIsNull;
    bool comparisonSuccessfulRead;

    uint64_t comparisonValueBox[1];

    uint64_t *comparisonValueBoxAsUint = (uint64_t *) comparisonValueBox;
    int64_t  *comparisonValueBoxAsInt  = (int64_t  *) comparisonValueBox;
    double   *comparisonValueBoxAsDouble = (double *) comparisonValueBox;

    // Extract constant field as its own type
    switch( constantType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            *comparisonValueBoxAsUint = sized_ptr_t_as_uint64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
            *comparisonValueBoxAsDouble = sized_ptr_t_as_double( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;

        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        default:
            *comparisonValueBoxAsInt = sized_ptr_t_as_int64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
    }

    if ( unlikely( ! comparisonSuccessfulRead ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Failed to load comparison, not a number.\n")
        );
        *outNumIds = 0;
        return NULL;
    }

    if ( unlikely( comparisonIsNull ) )
    {
        pt_print_client_error(PT_STATSTR("FATAL: Cannot compare null as a number.\n"));
        *outNumIds = 0;
        return NULL;
    }

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * numLeftRecordIds);
    size_t numManualFilteredRecordIds = 0;



    EagleSchema_Field_Type convertToType;

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsUint;
        }
        else if (constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsInt;
        }

        convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
    }
    else if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else
        {
            convertToType = constantType;
        }
        // int64 will happen automatically, overflow is the difference.
    }
    else // EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsInt = (int64_t) *comparisonValueBoxAsUint; // force the overflow here to preserve sign for valid values
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
        else
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
    }

    NumericValue64 *convertedFieldValues;
    bool           successfulConversion[ numLeftRecordIds ];

    convertedFieldValues = eagletable_load_and_convert_one_field_by_record_ids( table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, convertToType, successfulConversion);


    switch( convertToType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
        {
            uint64_t comparisonValue = *comparisonValueBoxAsUint;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                uint64_t leftSideValue;

                leftSideValue = convertedFieldValues[i].asUint;

                if ( leftSideValue <= comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
        {
            double comparisonValue = *comparisonValueBoxAsDouble;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                double leftSideValue;

                leftSideValue = convertedFieldValues[i].asDouble;

                if ( leftSideValue <= comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }
        default:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        {
            int64_t comparisonValue = *comparisonValueBoxAsInt;

            // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                int64_t leftSideValue;
                bool leftSideIsNull;
                bool leftSideSuccessfulRead;


                leftSideValue = convertedFieldValues[i].asInt;

                if ( leftSideValue <= comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }

    } // switch on field type



    je_free(convertedFieldValues);

    *outNumIds = numManualFilteredRecordIds;

    if ( numManualFilteredRecordIds == 0 )
        return NULL;

    manualFilteredRecordIds = je_realloc(manualFilteredRecordIds, sizeof(record_id_t) * numManualFilteredRecordIds );

    return manualFilteredRecordIds;

}


static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_gt(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds)
{

    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    EagleSchema_Field_Type fieldType;

    fieldType = eagletable_schema_get_field_type(table, fieldNameFastHash );

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;

    record_id_t *manualFilteredRecordIds;

    EagleSchema_Field_Type constantType;

    constantType = comparison.rightSide.asConstant.dataType;

    if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        constantType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;


    bool comparisonIsNull;
    bool comparisonSuccessfulRead;

    uint64_t comparisonValueBox[1];

    uint64_t *comparisonValueBoxAsUint = (uint64_t *) comparisonValueBox;
    int64_t  *comparisonValueBoxAsInt  = (int64_t  *) comparisonValueBox;
    double   *comparisonValueBoxAsDouble = (double *) comparisonValueBox;

    // Extract constant field as its own type
    switch( constantType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            *comparisonValueBoxAsUint = sized_ptr_t_as_uint64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
            *comparisonValueBoxAsDouble = sized_ptr_t_as_double( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;

        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        default:
            *comparisonValueBoxAsInt = sized_ptr_t_as_int64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
    }

    if ( unlikely( ! comparisonSuccessfulRead ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Failed to load comparison, not a number.\n")
        );
        *outNumIds = 0;
        return NULL;
    }

    if ( unlikely( comparisonIsNull ) )
    {
        pt_print_client_error(PT_STATSTR("FATAL: Cannot compare null as a number.\n"));
        *outNumIds = 0;
        return NULL;
    }

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * numLeftRecordIds);
    size_t numManualFilteredRecordIds = 0;



    EagleSchema_Field_Type convertToType;

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsUint;
        }
        else if (constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsInt;
        }

        convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
    }
    else if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else
        {
            convertToType = constantType;
        }
        // int64 will happen automatically, overflow is the difference.
    }
    else // EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsInt = (int64_t) *comparisonValueBoxAsUint; // force the overflow here to preserve sign for valid values
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
        else
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
    }

    NumericValue64 *convertedFieldValues;
    bool           successfulConversion[ numLeftRecordIds ];

    convertedFieldValues = eagletable_load_and_convert_one_field_by_record_ids( table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, convertToType, successfulConversion);


    switch( convertToType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
        {
            uint64_t comparisonValue = *comparisonValueBoxAsUint;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                uint64_t leftSideValue;

                leftSideValue = convertedFieldValues[i].asUint;

                if ( leftSideValue > comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
        {
            double comparisonValue = *comparisonValueBoxAsDouble;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                double leftSideValue;

                leftSideValue = convertedFieldValues[i].asDouble;

                if ( leftSideValue > comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }
        default:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        {
            int64_t comparisonValue = *comparisonValueBoxAsInt;

            // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                int64_t leftSideValue;
                bool leftSideIsNull;
                bool leftSideSuccessfulRead;


                leftSideValue = convertedFieldValues[i].asInt;

                if ( leftSideValue > comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }

    } // switch on field type



    je_free(convertedFieldValues);

    *outNumIds = numManualFilteredRecordIds;

    if ( numManualFilteredRecordIds == 0 )
        return NULL;

    manualFilteredRecordIds = je_realloc(manualFilteredRecordIds, sizeof(record_id_t) * numManualFilteredRecordIds );

    return manualFilteredRecordIds;

}
static record_id_t *_eagledb_filter_table_record_ids_comparison_manual_gte(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds)
{

    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    EagleSchema_Field_Type fieldType;

    fieldType = eagletable_schema_get_field_type(table, fieldNameFastHash );

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        fieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;

    record_id_t *manualFilteredRecordIds;

    EagleSchema_Field_Type constantType;

    constantType = comparison.rightSide.asConstant.dataType;

    if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_BYTES )
        constantType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;


    bool comparisonIsNull;
    bool comparisonSuccessfulRead;

    uint64_t comparisonValueBox[1];

    uint64_t *comparisonValueBoxAsUint = (uint64_t *) comparisonValueBox;
    int64_t  *comparisonValueBoxAsInt  = (int64_t  *) comparisonValueBox;
    double   *comparisonValueBoxAsDouble = (double *) comparisonValueBox;

    // Extract constant field as its own type
    switch( constantType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            *comparisonValueBoxAsUint = sized_ptr_t_as_uint64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
            *comparisonValueBoxAsDouble = sized_ptr_t_as_double( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;

        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        default:
            *comparisonValueBoxAsInt = sized_ptr_t_as_int64( comparison.rightSide.asConstant.data, &comparisonIsNull, &comparisonSuccessfulRead );
            break;
    }

    if ( unlikely( ! comparisonSuccessfulRead ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Failed to load comparison, not a number.\n")
        );
        *outNumIds = 0;
        return NULL;
    }

    if ( unlikely( comparisonIsNull ) )
    {
        pt_print_client_error(PT_STATSTR("FATAL: Cannot compare null as a number.\n"));
        *outNumIds = 0;
        return NULL;
    }

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * numLeftRecordIds);
    size_t numManualFilteredRecordIds = 0;



    EagleSchema_Field_Type convertToType;

    if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsUint;
        }
        else if (constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
        {
            *comparisonValueBoxAsDouble = (double) *comparisonValueBoxAsInt;
        }

        convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
    }
    else if ( fieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else
        {
            convertToType = constantType;
        }
        // int64 will happen automatically, overflow is the difference.
    }
    else // EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED
    {
        if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
        }
        else if ( constantType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
        {
            *comparisonValueBoxAsInt = (int64_t) *comparisonValueBoxAsUint; // force the overflow here to preserve sign for valid values
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
        else
        {
            convertToType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
        }
    }

    NumericValue64 *convertedFieldValues;
    bool           successfulConversion[ numLeftRecordIds ];

    convertedFieldValues = eagletable_load_and_convert_one_field_by_record_ids( table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, convertToType, successfulConversion);


    switch( convertToType )
    {
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
        {
            uint64_t comparisonValue = *comparisonValueBoxAsUint;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                uint64_t leftSideValue;

                leftSideValue = convertedFieldValues[i].asUint;

                if ( leftSideValue >= comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }
        case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
        {
            double comparisonValue = *comparisonValueBoxAsDouble;

            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                double leftSideValue;

                leftSideValue = convertedFieldValues[i].asDouble;

                if ( leftSideValue >= comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }
        default:
        case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
        {
            int64_t comparisonValue = *comparisonValueBoxAsInt;

            // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
            for ( size_t i=0; i < numLeftRecordIds; i++ )
            {
                if ( unlikely( ! successfulConversion[ i ] ) )
                    continue;

                int64_t leftSideValue;
                bool leftSideIsNull;
                bool leftSideSuccessfulRead;


                leftSideValue = convertedFieldValues[i].asInt;

                if ( leftSideValue >= comparisonValue )
                {
                    manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
                    numManualFilteredRecordIds++;
                }

            }
            break;
        }

    } // switch on field type



    je_free(convertedFieldValues);

    *outNumIds = numManualFilteredRecordIds;

    if ( numManualFilteredRecordIds == 0 )
        return NULL;

    manualFilteredRecordIds = je_realloc(manualFilteredRecordIds, sizeof(record_id_t) * numManualFilteredRecordIds );

    return manualFilteredRecordIds;

}
static record_id_t *_eagledb_filter_table_record_ids_comparison_like(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds)
{

    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    size_t newNumMatchedRecordIds;

    EagleTableRecord_Field *results;

    results = eagletable_load_one_field_by_record_ids(table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, &newNumMatchedRecordIds);


    record_id_t *manualFilteredRecordIds;

    sized_ptr_t likeStr = comparison.rightSide.asConstant.data;

    EagleLike_CompiledMatch *compiledMatch;

    compiledMatch = alloca( EAGLELIKE_COMPILEDMATCH_SIZE( likeStr ) );

    // TODO: Have a success / failure for parsing the string?
    eaglelike_compiledmatch_create( likeStr, compiledMatch );

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * newNumMatchedRecordIds);
    size_t numManualFilteredRecordIds = 0;

    // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
    for ( size_t i=0; i < numLeftRecordIds; i++ )
    {
        sized_ptr_t fieldValue = HASHED_SIZED_PTR_AS_SIZED_PTR( results[i] );

        if ( eaglelike_does_str_match( compiledMatch, fieldValue ) )
        {
            manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
            numManualFilteredRecordIds++;
        }
    }

    je_free(results);

    *outNumIds = numManualFilteredRecordIds;

    if ( numManualFilteredRecordIds == 0 )
    {
        je_free(manualFilteredRecordIds);
        return NULL;
    }

    return manualFilteredRecordIds;

}

static record_id_t *_eagledb_filter_table_record_ids_comparison_notlike(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, size_t *outNumIds)
{

    uint64_t fieldNameFastHash;

    fieldNameFastHash = comparison.leftSide.asFieldHashed.fieldNameFastHash;

    size_t newNumMatchedRecordIds;

    EagleTableRecord_Field *results;

    // TODO: this function should take allRecordIds, and if leftRecordIds is null then use allRecordIds


    results = eagletable_load_one_field_by_record_ids(table, record_id_t_list_create(leftRecordIds, numLeftRecordIds), fieldNameFastHash, &newNumMatchedRecordIds);


    record_id_t *manualFilteredRecordIds;

    sized_ptr_t likeStr = comparison.rightSide.asConstant.data;

    EagleLike_CompiledMatch *compiledMatch;

    compiledMatch = alloca( EAGLELIKE_COMPILEDMATCH_SIZE( likeStr ) );

    // TODO: Have a success / failure for parsing the string?
    eaglelike_compiledmatch_create( likeStr, compiledMatch );

    manualFilteredRecordIds = je_malloc( sizeof(record_id_t) * newNumMatchedRecordIds);
    size_t numManualFilteredRecordIds = 0;

    // TODO: Assume numLeftRecordIds != newNumMatchedRecordIds
    for ( size_t i=0; i < numLeftRecordIds; i++ )
    {
        sized_ptr_t fieldValue = HASHED_SIZED_PTR_AS_SIZED_PTR( results[i] );

        if ( ! eaglelike_does_str_match( compiledMatch, fieldValue ) )
        {
            manualFilteredRecordIds[numManualFilteredRecordIds] = leftRecordIds[i];
            numManualFilteredRecordIds++;
        }
    }

    je_free(results);

    *outNumIds = numManualFilteredRecordIds;

    if ( numManualFilteredRecordIds == 0 )
    {
        je_free(manualFilteredRecordIds);
        return NULL;
    }

    return manualFilteredRecordIds;

}

static record_id_t *_eagledb_filter_table_record_ids_comparison_range_indexed(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, EagleTableIndex *fieldIndex, EagleFilter_Comparison_Operation_Type operationType, size_t *outNumIds)
{
    EagleTableIndex_Type indexType;

    indexType = fieldIndex->indexType;

    if ( unlikely(indexType == EAGLETABLE_INDEX_TYPE_BYTES ) )
    {
        pt_print_client_error( PT_STATSTR("Attempted to use a range operation on a BYTES index: NOT SUPPORTED\n") );
        *outNumIds = 0;
        return NULL;
    }

    switch( indexType )
    {
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
            return _eagledb_filter_table_record_ids_comparison_range_numeric64_signed(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds, fieldIndex, comparison.operationType);
            break;
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
            return _eagledb_filter_table_record_ids_comparison_range_numeric64_unsigned(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds, fieldIndex, comparison.operationType);
            break;
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
            return _eagledb_filter_table_record_ids_comparison_range_numeric64_float(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds, fieldIndex, comparison.operationType);
            break;
    }

    pt_print_client_error( PT_STATSTR("Unknown index type: "), PT_UINT64( (uint64_t)indexType ), PT_STATSTR("!\n"));
    *outNumIds = 0;
    return NULL;

}

record_id_t *_eagledb_filter_table_record_ids_comparison(EagleTable *table, EagleFilter_Comparison comparison, const record_id_t *leftRecordIds, size_t numLeftRecordIds, record_id_t_list *allRecordIds, size_t *outNumIds)
{

    // TODO: Check that at least one field is present, otherwise we need to divert to constant filtering methods
    //           (which need to be created)


    uint64_t thisTableNameFastHash = HASHED_SIZED_PTR_HASH_KEY(table->tableName);

    // TODO: Need to refactor hashing to be additive rather than replacing. For now, we hash before calling
    if ( comparison.leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.leftSide.asFieldHashed.useTableFastHash != thisTableNameFastHash )
        {
            *outNumIds = numLeftRecordIds;
            return leftRecordIds;
        }
    }

    if ( comparison.rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        if ( comparison.rightSide.asFieldHashed.useTableFastHash != thisTableNameFastHash )
        {
            *outNumIds = numLeftRecordIds;
            return leftRecordIds;
        }
    }

    EagleTableIndex *fieldIndex;

    fieldIndex = _eagledb_get_index_for_comparison(table, comparison);

    if ( likely(fieldIndex != NULL ) )
    {

        switch ( comparison.operationType )
        {
            case EAGLEFILTER_COMPARISON_OPERATION_EQUALS:
                return _eagledb_filter_table_record_ids_comparison_equals(table, comparison, leftRecordIds, numLeftRecordIds, fieldIndex, allRecordIds, outNumIds);
                break;

            case EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS:
                return _eagledb_filter_table_record_ids_comparison_notequals(table, comparison, leftRecordIds, numLeftRecordIds, fieldIndex, allRecordIds, outNumIds);
                break;

            case EAGLEFILTER_COMPARISON_OPERATION_LT:
            case EAGLEFILTER_COMPARISON_OPERATION_LTE:
            case EAGLEFILTER_COMPARISON_OPERATION_GT:
            case EAGLEFILTER_COMPARISON_OPERATION_GTE:
                return _eagledb_filter_table_record_ids_comparison_range_indexed(table, comparison, leftRecordIds, numLeftRecordIds, fieldIndex, comparison.operationType, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_LIKE:
                return _eagledb_filter_table_record_ids_comparison_like(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_NOTLIKE:
                return _eagledb_filter_table_record_ids_comparison_notlike(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;

            case EAGLEFILTER_COMPARISON_OPERATION_IN:
            case EAGLEFILTER_COMPARISON_OPERATION_IN_WITHDUP:
                return _eagledb_filter_table_record_ids_comparison_in(table, comparison, leftRecordIds, numLeftRecordIds, fieldIndex, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_NOTIN:
            case EAGLEFILTER_COMPARISON_OPERATION_NOTIN_WITHDUP:
                return _eagledb_filter_table_record_ids_comparison_notin(table, comparison, leftRecordIds, numLeftRecordIds, fieldIndex, allRecordIds, outNumIds);
                break;


        }

        fprintf(stderr, "Panic: Unknown operation type %d specified!\n", comparison.operationType);

        *outNumIds = 0;
        return NULL;

    }
    else
    {
//        pt_print_stderr(1, PT_STATSTR("Wahh, no index detected. Doing manual search.\n"));
        // Manual searching


        // For manual search, we need a list of all record ids to start with, if we have no left list available from previous filters
        if ( likely(leftRecordIds == NULL ))
        {
            if ( likely( RECORD_ID_LIST_IS_NULL(*allRecordIds) ) )
                *allRecordIds = eagletable_get_all_record_ids(table);

            leftRecordIds = RECORD_ID_LIST_ALL(*allRecordIds);
            numLeftRecordIds = RECORD_ID_LIST_SIZE(*allRecordIds);
//            printf("Got %lu all record ids\n", numLeftRecordIds);
        }

        record_id_t *ret = NULL;


        switch ( comparison.operationType )
        {
            case EAGLEFILTER_COMPARISON_OPERATION_EQUALS:
                return _eagledb_filter_table_record_ids_comparison_manual_equals(table, comparison, leftRecordIds, numLeftRecordIds, allRecordIds, outNumIds);
                break;

            case EAGLEFILTER_COMPARISON_OPERATION_NOTEQUALS:
                return _eagledb_filter_table_record_ids_comparison_manual_notequals(table, comparison, leftRecordIds, numLeftRecordIds, allRecordIds, outNumIds);
                break;

            case EAGLEFILTER_COMPARISON_OPERATION_LT:

                return _eagledb_filter_table_record_ids_comparison_manual_lt(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_LTE:
                return _eagledb_filter_table_record_ids_comparison_manual_lte(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_GT:
                return _eagledb_filter_table_record_ids_comparison_manual_gt(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_GTE:
                return _eagledb_filter_table_record_ids_comparison_manual_gte(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_LIKE:
                return _eagledb_filter_table_record_ids_comparison_like(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_NOTLIKE:
                return _eagledb_filter_table_record_ids_comparison_notlike(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;

            case EAGLEFILTER_COMPARISON_OPERATION_IN:
            case EAGLEFILTER_COMPARISON_OPERATION_IN_WITHDUP:
                return _eagledb_filter_table_record_ids_comparison_manual_in(table, comparison, leftRecordIds, numLeftRecordIds, allRecordIds, outNumIds);
                break;
            case EAGLEFILTER_COMPARISON_OPERATION_NOTIN:
            case EAGLEFILTER_COMPARISON_OPERATION_NOTIN_WITHDUP:
                return _eagledb_filter_table_record_ids_comparison_manual_notin(table, comparison, leftRecordIds, numLeftRecordIds, outNumIds);
                break;

        }

        return ret;

    }

}

record_id_t *_eagledb_filter_table_record_ids_group(EagleTable *table, EagleFilter_Group filterGroup, EagleFilter_Merge_Type firstMergeType, record_id_t *leftRecordIds, size_t numLeftRecordIds, record_id_t_list *allRecordIds, size_t *outNumIds)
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
        return leftRecordIds;

    record_id_t *origLeftRecordIds;

    origLeftRecordIds = leftRecordIds;

    // TODO: Make a list of negative filters when leftRecordIds=NULL and move them to the end of the line.
    //         Same result within a group, but we will prevent operations using the master list of record ids (expensive)

    EagleFilter_Merge_Type leftMergeType = firstMergeType;

    for ( size_t i=0; i < filterGroup.numGroupMembers; i++ )
    {
        EagleFilter_Group_Member thisGroupMember;
        EagleFilter memberFilter;
        record_id_t *theseMatchedRecordIds;
        size_t    numTheseMatchedRecordIds;

        thisGroupMember = filterGroup.groupMembers[i];

        memberFilter = thisGroupMember.member;

        // Grab merge type from the previous
        leftMergeType = thisGroupMember.mergeTypeLeft;

        // If a comparison, run that comparison
        if ( likely(memberFilter.filterType == EAGLEFILTER_TYPE_COMPARISON ) )
        {
            if ( likely(leftMergeType == EAGLEFILTER_MERGE_TYPE_AND ) )
            {
                if ( unlikely(numLeftRecordIds == 0 ) )
                    // We have AND'd to 0 record ids, so until we hit an OR or a subgroup, just skip filters.
                    continue;

                theseMatchedRecordIds = _eagledb_filter_table_record_ids_comparison(table, memberFilter.comparison,
                        leftRecordIds, numLeftRecordIds,
                        allRecordIds, &numTheseMatchedRecordIds
                );
            }
            else //( leftMergeType == EAGLEFILTER_MERGE_TYPE_OR )
            {
                if ( RECORD_ID_LIST_IS_NULL( *allRecordIds ) )
                    *allRecordIds = eagletable_get_all_record_ids(table);

                theseMatchedRecordIds = _eagledb_filter_table_record_ids_comparison(table, memberFilter.comparison,
                        RECORD_ID_LIST_ALL(*allRecordIds), RECORD_ID_LIST_SIZE(*allRecordIds),
                        allRecordIds, &numTheseMatchedRecordIds
                );
            }
        }
        else
        {
            // Otherwise, descend
            theseMatchedRecordIds = _eagledb_filter_table_record_ids_group(table, memberFilter.group, leftMergeType,
                    leftRecordIds, numLeftRecordIds,
                    allRecordIds, &numTheseMatchedRecordIds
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
                    mergedRecordIds = eagleset_positiveunique64_intersect_list(leftRecordIds, numLeftRecordIds, theseMatchedRecordIds, numTheseMatchedRecordIds, &numMergedRecordIds);
                }

                // TODO: Is this still needed?
                if ( theseMatchedRecordIds != leftRecordIds )
                    // Free our current set of ids
                    je_free(theseMatchedRecordIds);

                // Free our old running state if we are allowed (not the argument passed, not the global record ids)
                if ( likely(leftRecordIds != origLeftRecordIds && leftRecordIds != RECORD_ID_LIST_ALL(*allRecordIds) ) )
                    je_free(leftRecordIds);

                // Set our running state with the new list
                leftRecordIds = mergedRecordIds;
                numLeftRecordIds = numMergedRecordIds;

            }
            else
            {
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
    } // for each group memembers

    *outNumIds = numLeftRecordIds;
    return leftRecordIds;

}

record_id_t *eagledb_search_table_with_filters_get_ids(EagleDB *eagleDB, EagleTable *table, EagleFilter *filter, size_t *outNumRecords)
{

// TODO: Probably need a TableFieldData which also lists table name origin as well, for when fieldnames overlap

    if ( unlikely(filter == NULL) )
    {
        // select requested fields from ALL records in this table
        record_id_t_list allIdsList;
        uint64_t *allIds;
        size_t numAllIds;

        allIdsList = eagletable_get_all_record_ids(table);
        allIds = RECORD_ID_LIST_ALL(allIdsList);
        numAllIds = RECORD_ID_LIST_SIZE(allIdsList);

        // NOTE: THIS COUNT INCLUDES DELETED DATA, TODO FIX ME
        *outNumRecords = numAllIds;

        return allIds;
    }

    /*
 *{enum:ExpressionType}
    if ExpressionType == LOGICAL:
        {enum:MergeOperationType}
        {size_t:numChildren}
        { foreach 0..numChildren }
            goto Expression
      elif ExpressionType == COMPARISON:
             {enum:fieldType}
             {size_t:leftSize}
             {char[leftSize]:bytes}
             {enum:ComparisonOperationType}
             {size_t:rightSize}
             {char[rightSize]:bytes}
*/



    // TODO: Can we have the old NULL path available for when we don't need fetch all ids first?

    record_id_t_list allRecordIds[1];

    *allRecordIds = RECORD_ID_LIST_NULL;

//    allRecordIds = eagletable_get_all_record_ids(table);

    size_t numMatchedRecordIds = 0;
    record_id_t *matchedRecordIds = NULL;


    // TODO: SQL server/client enforces always a root group
    if ( unlikely(filter->filterType == EAGLEFILTER_TYPE_COMPARISON ))
    {
        // Just one comparison
        //matchedRecordIds = _eagledb_filter_table_record_ids_comparison(table, filter->comparison, RECORD_ID_LIST_ALL(allRecordIds), RECORD_ID_LIST_SIZE(allRecordIds), &numMatchedRecordIds);
        matchedRecordIds = _eagledb_filter_table_record_ids_comparison(table, filter->comparison, NULL, 0, allRecordIds, &numMatchedRecordIds);
    }
    else if ( filter->filterType == EAGLEFILTER_TYPE_GROUP )
    {
        // Apply the merge group, recursively
        matchedRecordIds = _eagledb_filter_table_record_ids_group(table, filter->group, EAGLEFILTER_MERGE_TYPE_NONE, NULL, 0, allRecordIds, &numMatchedRecordIds);
    }

//    record_id_t_list_free(allRecordIds);

    *outNumRecords = numMatchedRecordIds;

    if ( ! RECORD_ID_LIST_IS_NULL( *allRecordIds ) )
    {
        if ( RECORD_ID_LIST_ALL( *allRecordIds ) != matchedRecordIds )
        {
            record_id_t_list_free(*allRecordIds);
            allRecordIds->recordIds = NULL;
        }
    }

    if ( unlikely(numMatchedRecordIds == 0 ) )
    {
        return NULL;
    }

    return matchedRecordIds;

}


#if 0
static bool is_uint64_in_list(uint64_t needle, uint64_t *haystack, size_t numItems)
{
    bool isFound = false;

    for ( size_t i=0; i < numItems; i++ )
    {
        isFound = ! (haystack[i] ^ needle );
        numItems *= ! isFound;
    }
    return isFound;
}
#endif

// branchless, but is it faster in this case?
static size_t find_uint64_in_list(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind)
{
    bool didFind = false;

    size_t retIdx = 0;

//    size_t itemResult;

    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
/*        itemResult = ! (haystack[idx] ^ needle );
        didFind += itemResult;
        retIdx  += itemResult * idx;

        numItems *= ! didFind;
*/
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

static bool is_uint64_in_list1(uint64_t needle, uint64_t *haystack, size_t numItems)
{
    size_t retIdx = 0;

    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        if ( haystack[idx] == needle)
        {
            return true;
        }
    }

    return false;
}

static size_t find_uint64_in_u64list(uint64_t needle, uint64_t_list haystack, bool *outDidFind)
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

static EagleSearchResult *_eagledb_calculate_multi_aggregate_results(EagleQueryComponent_List selectComponents, EagleSchema_Field_Type *storedFieldTypes, size_t numSelectAggregates, EagleTableRecord_Field **rows, size_t numResultRows, EagleSearchResult *aggregateResult, size_t aggregateResultIdx)
{
    char *aggregateDataBlock;

    size_t numSelectComponents;

    numSelectComponents = EAGLE_QUERY_COMPONENT_LIST_SIZE(selectComponents);


    if ( aggregateResult == NULL )
    {
        // Allocate a new result for 1 row
        aggregateResult = eagle_search_result_alloc( 1, numSelectComponents);
    }

    // Allocate an aggregate data block to store the data for our aggregates
    aggregateDataBlock = eagle_search_result_alloc_datablock( aggregateResult, sizeof(uint64_t) * numSelectAggregates );

    bool hasData = !!( numResultRows > 0 );

    EagleTableRecord_Field *firstRow;
    if ( likely(hasData) )
    {
        firstRow = rows[0];
    }
    else
    {
        firstRow = alloca( sizeof(EagleTableRecord_Field) * numSelectComponents );
        memzero64(firstRow, sizeof(EagleTableRecord_Field) * numSelectComponents);
    }

    EagleTableRecord_Field *resultRow;

    resultRow = aggregateResult->rows[ aggregateResultIdx ];

    //   To match  other SQLs (sqlite3), for min/max we should find that record and use its values
    //        for any field queries with the aggregate, e.x. select id, max(age) from users should return the id of the max user


// TODO: Convert this into a series of functions

    for ( size_t selectFieldNum=0; selectFieldNum < numSelectComponents; selectFieldNum++ )
    {
        EagleQueryComponent *thisComponent = & EAGLE_QUERY_COMPONENT_LIST_ITEM( selectComponents, selectFieldNum);

        EagleQueryComponent_Field_AggregateType componentType;

        if ( thisComponent->componentType == EAGLE_QUERY_COMPONENT_TYPE_CALCULATION )
        {
            componentType = thisComponent->asCalculation.aggregateType;
        }
        else
        {
            componentType = thisComponent->asFieldHashed.aggregateType;
        }

        switch( componentType )
        {
            case EAGLE_QUERY_COMPONENT_FIELD_NORMAL:
            {

                // TODO: This does not work correctly. firstRow needs to be after the aggregates are applied, not before.
                resultRow[selectFieldNum] = firstRow[selectFieldNum];

                break;
            }

            case EAGLE_QUERY_COMPONENT_FIELD_COUNT:
            {

                uint64_t *countDataPtr = (uint64_t *)aggregateDataBlock;
                aggregateDataBlock += sizeof(uint64_t);

                if ( thisComponent->asFieldHashed.fieldNameFastHash == PRECALC_FAST_HASH_STAR )
                {
                    // COUNT(*) is total number of results
                    *countDataPtr = numResultRows;
                }
                else
                {
                    // COUNT(field) is total number of non-null field in results

                    // TODO: We need to also match on a table name
                    uint64_t tmpCount = 0;
                    for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                    {
                        if ( likely( ! TABLE_RECORD_FIELD_IS_NULL( rows[rowNum] [ selectFieldNum ] ) ) )
                            tmpCount += 1;
                    }
                    *countDataPtr = tmpCount;
                }

                resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, countDataPtr, sizeof(uint64_t));

                break;
            }

            case EAGLE_QUERY_COMPONENT_FIELD_SUM:
            {

                switch ( storedFieldTypes [ selectFieldNum ] )
                {

                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
                    {

                        int64_t *sumDataPtr = (int64_t *)aggregateDataBlock;
                        aggregateDataBlock += sizeof(int64_t);

                        int64_t tmpSum = 0;

                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            int64_t fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_int64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                        }

                        *sumDataPtr = tmpSum;

                        resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, sumDataPtr, sizeof(int64_t));

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
                    {

                        uint64_t *sumDataPtr = (uint64_t *)aggregateDataBlock;
                        aggregateDataBlock += sizeof(uint64_t);

                        uint64_t tmpSum = 0;

                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            uint64_t fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_uint64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                        }

                        *sumDataPtr = tmpSum;

                        resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, sumDataPtr, sizeof(uint64_t));

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                    {

                        double *sumDataPtr = (double *)aggregateDataBlock;
                        aggregateDataBlock += sizeof(double);

                        double tmpSum = 0;

                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            double fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_double( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                        }

                        *sumDataPtr = tmpSum;

                        resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, sumDataPtr, sizeof(double));

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_BYTES:
                    {
                        // If bytes, we are not indexed. Assume it is int64_t, and additionally check that we successfully converted.

                        int64_t *sumDataPtr = (int64_t *)aggregateDataBlock;
                        aggregateDataBlock += sizeof(int64_t);

                        int64_t tmpSum = 0;

                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            int64_t fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_int64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            if ( unlikely( isFieldRecordValueNull || ! didFieldRecordValueConvert ) )
                                continue;

                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                        }

                        *sumDataPtr = tmpSum;

                        resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, sumDataPtr, sizeof(double));

                        break;
                    }
                    default:

                    {
                        // TODO: EagleSQL_common should handle this validation earlier in the process
                        pt_print_client_error( PT_STATSTR("Cannot perform SUM on a field of type 'BYTES'. Use `SET FIELD TYPE` to change it.\n"));
                        return NULL;
                        break;
                    }


                }

                break;

            } // case SUM AGGREGATE

            case EAGLE_QUERY_COMPONENT_FIELD_MAX:
            {

                if ( unlikely(hasData == false ) )
                {
                    resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                    break;
                }

                int64_t *maxDataPtr = (int64_t *)aggregateDataBlock;
                aggregateDataBlock += sizeof(int64_t);

                bool    maxFoundAnyUsableData = false;
                int64_t curMax = INT64_MIN;
                for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                {
                    int64_t fieldRecordValue;
                    bool isFieldRecordValueNull;
                    bool didFieldRecordValueConvert;

                    fieldRecordValue = sized_ptr_t_as_int64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                            &isFieldRecordValueNull, &didFieldRecordValueConvert
                    );
                    if ( likely( ! isFieldRecordValueNull && didFieldRecordValueConvert ) )
                    {
                        maxFoundAnyUsableData = true;

                        if ( fieldRecordValue > curMax )
                            curMax = fieldRecordValue;
                    }
                }

                if ( unlikely( maxFoundAnyUsableData == false ) )
                {
                    resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                    // just leave our block allocated pointer alone, it's faster than to manage it
                    break;
                }

                *maxDataPtr = curMax;

                resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, maxDataPtr, sizeof(int64_t));
                break;

            }

            case EAGLE_QUERY_COMPONENT_FIELD_MIN:
            {

                if ( unlikely(hasData == false ) )
                {
                    resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                    break;
                }

                int64_t *minDataPtr = (int64_t *)aggregateDataBlock;
                aggregateDataBlock += sizeof(int64_t);

                bool    minFoundAnyUsableData = false;
                int64_t curMin = INT64_MAX;
                for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                {
                    int64_t fieldRecordValue;
                    bool isFieldRecordValueNull;
                    bool didFieldRecordValueConvert;

                    fieldRecordValue = sized_ptr_t_as_int64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                            &isFieldRecordValueNull, &didFieldRecordValueConvert
                    );
                    if ( likely(! isFieldRecordValueNull && didFieldRecordValueConvert ) )
                    {
                        minFoundAnyUsableData = true;

                        if ( fieldRecordValue < curMin )
                            curMin = fieldRecordValue;
                    }
                }

                if ( unlikely( minFoundAnyUsableData == false ) )
                {
                    resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                    // just leave our block allocated pointer alone, it's faster than to manage it
                    break;
                }

                *minDataPtr = curMin;

                resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, minDataPtr, sizeof(int64_t));
                break;
            }
            case EAGLE_QUERY_COMPONENT_FIELD_AVG:
            {
//                printf("On 7\n");
                double *avgDataPtr = (double *)aggregateDataBlock;
                aggregateDataBlock += sizeof(double);

                double tmpSum = 0;
                size_t numItemsConsidered = 0;

                switch ( storedFieldTypes [ selectFieldNum ] )
                {

                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
                    {

                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            int64_t fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_int64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            if ( unlikely(isFieldRecordValueNull ) )
                                continue;


                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                            numItemsConsidered += 1;
                        }

                        // Don't divide by zero. If the result was going to be a divide by zero, the AVG is null.
                        if ( likely( numItemsConsidered > 0 ) )
                        {
                            *avgDataPtr = tmpSum / numItemsConsidered;

                            resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, avgDataPtr, sizeof(double));
                        }
                        else
                        {
                            resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                        }

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
                    {

                        // TODO: Unsigned int should accumulate into a uint64_t, which then is converted to a double in the last step?
                        //         Does that work to support larger value calculations? Investigate.
                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            uint64_t fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_uint64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            if ( unlikely(isFieldRecordValueNull ) )
                                continue;

                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                            numItemsConsidered += 1;
                        }

                        // Don't divide by zero. If the result was going to be a divide by zero, the AVG is null.
                        if ( likely( numItemsConsidered > 0 ) )
                        {
                            *avgDataPtr = tmpSum / numItemsConsidered;

                            resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, avgDataPtr, sizeof(double));
                        }
                        else
                        {
                            resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                        }

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                    {

                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            double fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_double( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            if ( unlikely(isFieldRecordValueNull ) )
                                continue;

                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                            numItemsConsidered += 1;

                        }

                        // Don't divide by zero. If the result was going to be a divide by zero, the AVG is null.
                        if ( likely( numItemsConsidered > 0 ) )
                        {
                            *avgDataPtr = tmpSum / numItemsConsidered;

                            resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, avgDataPtr, sizeof(double));
                        }
                        else
                        {
                            resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                        }

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_BYTES:
                    {
                        // If it's BYTES, then the field must not have a defined type. Assume it is an int64_t, and actually check that we were able to convert.

                        for ( size_t rowNum=0; rowNum < numResultRows; rowNum++ )
                        {
                            int64_t fieldRecordValue;
                            bool isFieldRecordValueNull;
                            bool didFieldRecordValueConvert;

                            fieldRecordValue = sized_ptr_t_as_int64( TABLE_RECORD_FIELD_AS_SIZED_PTR( rows[ rowNum ] [ selectFieldNum ] ),
                                                    &isFieldRecordValueNull, &didFieldRecordValueConvert
                            );

                            if ( unlikely(isFieldRecordValueNull ) )
                                continue;

                            if ( unlikely(didFieldRecordValueConvert == false ) )
                                continue;

                            // Just ignore failures to parse for now. Maybe we will alert if failed to convert
                            tmpSum += fieldRecordValue;
                            numItemsConsidered += 1;

                        }

                        // Don't divide by zero. If the result was going to be a divide by zero, the AVG is null.
                        if ( likely( numItemsConsidered > 0 ) )
                        {
                            *avgDataPtr = tmpSum / numItemsConsidered;

                            resultRow[selectFieldNum] = hashed_sized_ptr_t_create( FAST_HASH_FUNC, avgDataPtr, sizeof(int64_t));
                        }
                        else
                        {
                            resultRow[selectFieldNum] = HASHED_SIZED_PTR_NULL;
                        }

                        break;
                    }
                    default:

                    {
                        // TODO: EagleSQL_common should handle this validation earlier in the process
                        pt_print_client_error( PT_STATSTR("Cannot perform SUM on a field of type "), PT_UINT64((uint64_t)storedFieldTypes[selectFieldNum]),
                            PT_STATSTR(" . Use `SET FIELD TYPE` to change it.\n")
                        );
                        return NULL;
                        break;
                    }


                }

                break;

            } // case aggregate type AVG

        } // switch componentType

    } // foreach select components

    return aggregateResult;

}

typedef struct
{
    uint32_t startIdx;
    uint32_t endIdx;

} Two32s;

static EagleTableRecord_Field *** _eagledb_rows_split_into_distinct( EagleTableRecord_Field **rows, size_t numRows, size_t distinctFieldIdx, size_t **outDistinctGroupSizes, size_t *outNumDistinct )
{
    EagleRBTree_multi64hash *distinctHashTree;

    distinctHashTree = eagle_rbtree_create_multi64hash();

    Multi64Hashes fieldHash;

    for ( size_t rowNum=0; rowNum < numRows; rowNum++ )
    {
        EagleTableRecord_Field *thisRow;

        thisRow = rows[rowNum];

        if ( ! thisRow )
            continue;

        fieldHash = TABLE_RECORD_FIELD_HASH_DATA( thisRow[distinctFieldIdx] );

        eagle_rbtree_insert_nolock_multi64hash( distinctHashTree, fieldHash, (uint64_t) ( rows[rowNum] ), false );

    }

    EagleRBTree_Node_multi64hash **allDistinctHashNodes;
    size_t numDistinctHashNodes;
    size_t totalNumDistinctHashRows;

    allDistinctHashNodes = eagle_rbtree_collect_all_nodes_multi64hash( distinctHashTree, &numDistinctHashNodes, &totalNumDistinctHashRows );

    EagleTableRecord_Field ***ret;
    size_t *distinctGroupSizes;

    ret = je_malloc( (sizeof(EagleTableRecord_Field **) * ( numDistinctHashNodes ) ) + sizeof(size_t) * numDistinctHashNodes );

    distinctGroupSizes = (size_t*) ( ((char*)ret) + ( sizeof(EagleTableRecord_Field **) * (numDistinctHashNodes) ) );

    for ( size_t i=0; i < numDistinctHashNodes; i++ )
    {
        EagleTableRecord_Field **theseRows;

        EagleRBTree_Node_multi64hash *thisDistinctHashNode;

        thisDistinctHashNode = allDistinctHashNodes[i];

        size_t numRowsAtThisNode;


        numRowsAtThisNode = thisDistinctHashNode->recordIdsInfo->numRecordIds;

        theseRows = je_malloc( sizeof( void* ) * numRowsAtThisNode );

        memcpy( theseRows, thisDistinctHashNode->recordIdsInfo->recordIds, numRowsAtThisNode * sizeof(void*));

        distinctGroupSizes[i] = numRowsAtThisNode;

        ret[i] = theseRows;
    }

    eagle_rbtree_destroy_multi64hash( distinctHashTree );
    je_free(allDistinctHashNodes);

    *outNumDistinct        = numDistinctHashNodes;
    *outDistinctGroupSizes = distinctGroupSizes;

    return ret;

}

static EagleTableRecord_Field *** _eagledb_rows_split_into_distinct_multi( EagleTableRecord_Field **rows, size_t numRows, uint64_t_list distinctFieldIdxs, size_t **outDistinctGroupSizes, size_t *outNumDistinct )
{
    EagleTableRecord_Field ***ret;

    EagleTableRecord_Field ***prevResult;
    EagleTableRecord_Field ***curResult;

    size_t numDistinctFieldIdxs;

    numDistinctFieldIdxs = U64_LIST_SIZE(distinctFieldIdxs);


    size_t *prevDistinctGroupSizes;
    size_t *curDistinctGroupSizes;

    size_t numInCurResult;
    size_t numInPrevResult;

    size_t thisDistinctFieldIdx;

    thisDistinctFieldIdx = U64_LIST_ITEM( distinctFieldIdxs, 0 );


    prevResult = _eagledb_rows_split_into_distinct( rows, numRows, thisDistinctFieldIdx, &prevDistinctGroupSizes, &numInPrevResult);

    if ( unlikely( numDistinctFieldIdxs == 1 ) )
    {
        *outDistinctGroupSizes = prevDistinctGroupSizes;
        *outNumDistinct = numInPrevResult;

        return prevResult;
    }


    EagleTableRecord_Field *** nextResult = NULL;
    size_t                     numInNextResult = 0;

    size_t                    * nextDistinctGroupSizes;

/*    ret = je_malloc( (sizeof(EagleTableRecord_Field **) * ( numInPrevResult ) ) + sizeof(size_t) * numInPrevResult );

    distinctGroupSizes = (size_t*) ( ((char*)ret) + ( sizeof(EagleTableRecord_Field **) * (numInPrevResult ) ) );
*/

    size_t nextDistinctFieldIdx;

    nextDistinctFieldIdx = 1;

    do
    {
        if ( nextResult != NULL )
        {
            for ( size_t i=0; i < numInPrevResult; i++ )
            {
                je_free( prevResult[i] );
            }
            je_free(prevResult);

            prevResult = nextResult;
            prevDistinctGroupSizes = nextDistinctGroupSizes;
            numInPrevResult = numInNextResult;

        }


        numInNextResult = 0;
        nextResult = je_malloc( (sizeof(EagleTableRecord_Field **) * numRows ) + sizeof(size_t) * numRows );
        nextDistinctGroupSizes = (size_t*) ( ((char*)nextResult + ( sizeof(EagleTableRecord_Field **) * (numRows ) ) ) );

        thisDistinctFieldIdx = U64_LIST_ITEM( distinctFieldIdxs, nextDistinctFieldIdx );

        for ( size_t i=0; i < numInPrevResult; i++ )
        {
            EagleTableRecord_Field ** theseRows;
            size_t                    numTheseRows;

            theseRows = prevResult[i];
            numTheseRows = prevDistinctGroupSizes[i];

            curResult = _eagledb_rows_split_into_distinct( theseRows, numTheseRows, thisDistinctFieldIdx, &curDistinctGroupSizes, &numInCurResult );

            for ( size_t curResultIdx=0; curResultIdx < numInCurResult; curResultIdx ++ )
            {
                nextResult[ numInNextResult ] = curResult [ curResultIdx ];
                nextDistinctGroupSizes[ numInNextResult ] = curDistinctGroupSizes[ curResultIdx ];

                numInNextResult++;

            //    je_free( curResult[ curResultIdx ] ); // don't free this, we are going to reuse it. will be freed as prev
            }

            je_free(curResult);

        }

    } while( ++nextDistinctFieldIdx < numDistinctFieldIdxs );

    for ( size_t i=0; i < numInPrevResult; i++ )
    {
        je_free( prevResult[i] );
    }
    je_free(prevResult);

    ret = nextResult;

    *outNumDistinct = numInNextResult;
    *outDistinctGroupSizes = nextDistinctGroupSizes;

    return ret;
}


// TODO: Can we just make a select method that inserts into the result list in sorted order?
static bool _eagledb_sort_rows(EagleTable **allTables, uint64_t_list allTableFastHashesList, EagleTableRecord_Field **matchedRecords, size_t numMatchedRecords, size_t limitNumRecords, EagleSchema_Field_Type *selectComponentFieldTypes, size_t numSelectComponents, EagleTableFieldMap *tableFieldMap,
                                                uint64_t *componentAliases, EagleSortBy_Field_List *sortByFieldsList, size_t *outNumMatchedRecords )
{

    // Sort the results

    size_t maxResultRows;

    if ( limitNumRecords != 0 )
        maxResultRows = limitNumRecords < numMatchedRecords ? limitNumRecords : numMatchedRecords;
    else
        maxResultRows = numMatchedRecords;

    EagleTableRecord_Field ** sortedRows;

    size_t numSortByFields = sortByFieldsList->numFields;

    EagleSortBy_Field *sortByFieldsData;

    size_t allSortByFieldIdxs[ numSortByFields ];

    sortByFieldsData = sortByFieldsList->fields;

    EagleSchema_Field_Type sortComponentFieldTypes[ numSortByFields ];

    memset(sortComponentFieldTypes, 0x0, sizeof(EagleSchema_Field_Type) * numSortByFields );


    for ( int i=0; i < numSortByFields; i++ )
    {
        uint64_t thisTableNameFastHash = sortByFieldsData[i].fieldComponentHashed.tableNameFastHash;
        uint64_t thisFieldNameFastHash = sortByFieldsData[i].fieldComponentHashed.fieldNameFastHash;;

        size_t matchIdx;

        if ( componentAliases != NULL)
        {
            bool didMatchAlias;

            matchIdx = find_uint64_in_list( thisFieldNameFastHash, componentAliases, numSelectComponents, &didMatchAlias );

            if ( didMatchAlias )
            {
                allSortByFieldIdxs[ i ] = matchIdx;

                sortComponentFieldTypes[i] = selectComponentFieldTypes[ matchIdx ]; // copy the schema from the aliased field

                continue;
            }
        }


        bool didMatch;


        matchIdx = eagle_tablefield_map_find_field_fill_idx( tableFieldMap,
                        thisTableNameFastHash, thisFieldNameFastHash,
                        &didMatch
        );

        // TODO: This will never hit because we forcibly add all of the sort fields to the table field map, so you can sort on fields not selected.
        //           Just remove it?
        if ( unlikely ( ! didMatch ) )
        {
            pt_print_client_error(
                PT_STATSTR("ERROR: Sort on a field not present in any tables. Failed on: "),
                PT_SIZED_PTR( sortByFieldsData[i].fieldComponentHashed.fieldName ),
                PT_STATSTR("\n")
            );

            *outNumMatchedRecords = 0;
            return false;

        }

        allSortByFieldIdxs[ i ] = matchIdx;

        if ( likely( matchIdx < numSelectComponents ) )
        {
            sortComponentFieldTypes[i] = selectComponentFieldTypes[ matchIdx ]; // copy the schema from matched field
        }
        else
        {
            uint64_t thisUseTableFastHash;

            // This is a GHOST sort. Gather a field type if we have one available, or default to BYTES
            size_t refedTableIdx;
            bool   foundRefedTable;


            thisUseTableFastHash = sortByFieldsData[i].fieldComponentHashed.useTableFastHash;

            refedTableIdx = find_uint64_in_u64list( thisUseTableFastHash, allTableFastHashesList, &foundRefedTable );

            if ( ! foundRefedTable )
            {
                if ( U64_LIST_SIZE( allTableFastHashesList ) != 1 )
                {
                    pt_print_client_error( PT_STATSTR("SORT BY field \""), PT_SIZED_PTR(sortByFieldsData[i].fieldComponentHashed.tableName), PT_STATSTR("."), PT_SIZED_PTR(sortByFieldsData[i].fieldComponentHashed.fieldName), PT_STATSTR("\" not present in SELECT list must be fully qualified tableName.fieldName or as an alias. Ambigious as just a field name.\n"));
                    *outNumMatchedRecords = 0;
                    return false;
                }

                refedTableIdx = 0; // Otherwise, default to the left table... SQL Client should already handle this, but do it again...
            }

            sortComponentFieldTypes[i] = eagletable_schema_get_field_type( allTables[ refedTableIdx ], thisFieldNameFastHash );


        }

    }

    pincersort_find_topn_rows( matchedRecords, numMatchedRecords, uint64_t_list_create(numSortByFields, allSortByFieldIdxs), sortComponentFieldTypes, sortByFieldsList, maxResultRows, outNumMatchedRecords);


    return true;
}

// TODO: Check here if the table doesn't exist?
static ssize_t _eagledb_filter_determine_order_comparison( uint64_t_list allTableFastHashesList, EagleFilter_Comparison comparison )
{
    EagleQueryComponent leftSide;
    EagleQueryComponent rightSide;


    size_t determinedOrder = 0;

    leftSide = comparison.leftSide;
    rightSide = comparison.rightSide;

    if ( leftSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        bool foundIt;
        size_t leftComparisonOrder;

        leftComparisonOrder = find_uint64_in_u64list( leftSide.asFieldHashed.tableNameFastHash, allTableFastHashesList, &foundIt);

        if ( ! foundIt )
        {
            pt_print_client_errorln(PT_STATSTR("Failed to find table name in all table names. Left side."), PT_UINT64((uint64_t)leftSide.asFieldHashed.tableNameFastHash));
            return -1;
        }


        determinedOrder = leftComparisonOrder;

    }

    if ( rightSide.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        bool foundIt;
        size_t rightComparisonOrder;

        rightComparisonOrder = find_uint64_in_u64list( rightSide.asFieldHashed.tableNameFastHash, allTableFastHashesList, &foundIt);

        if ( ! foundIt )
        {
            pt_print_client_error(PT_STATSTR("Failed to find table name in all table names. Right side. \n"));
            return -1;
        }

        determinedOrder = rightComparisonOrder > determinedOrder ? rightComparisonOrder : determinedOrder;
    }

    return determinedOrder;

}

static ssize_t _eagledb_filter_determine_order_group( uint64_t_list allTableFastHashesList, EagleFilter_Group group )
{
    EagleFilter_Group_Member thisGroupMember;

    EagleFilter              thisMemberFilter;

    ssize_t determinedOrder = 0;
    size_t  maxOrder = U64_LIST_SIZE(allTableFastHashesList) - 1;

    size_t numGroupMembers;

    numGroupMembers = group.numGroupMembers;

    for ( size_t i=0; i < numGroupMembers; i++ )
    {
        size_t thisMemberOrder = 0;

        thisGroupMember = group.groupMembers[i];

        thisMemberFilter = thisGroupMember.member;

        if ( thisMemberFilter.filterType == EAGLEFILTER_TYPE_COMPARISON )
        {
            thisMemberOrder = _eagledb_filter_determine_order_comparison( allTableFastHashesList, thisMemberFilter.comparison);

        }
        else // is a group
        {
            thisMemberOrder = _eagledb_filter_determine_order_group( allTableFastHashesList, thisMemberFilter.group );
        }

        if ( thisMemberOrder < 0 )
            return -1;

        if ( thisMemberOrder > determinedOrder )
        {
            determinedOrder = thisMemberOrder;
            if ( determinedOrder == maxOrder )
                return determinedOrder;
        }
    }

    return determinedOrder;

}

static ssize_t _eagledb_filter_determine_order( uint64_t_list allTableFastHashesList, EagleFilter filterItem )
{
    if ( filterItem.filterType == EAGLEFILTER_TYPE_GROUP )
        return _eagledb_filter_determine_order_group( allTableFastHashesList, filterItem.group );
    else
        return _eagledb_filter_determine_order_comparison( allTableFastHashesList, filterItem.comparison );
}


static bool _eagledb_filter_split_filter_for_joins( uint64_t_list allTableFastHashesList, EagleFilter oldMainFilter, EagleJoin_List oldJoinList, EagleFilter **outNewMainFilter, EagleFilter **outStageFilters, EagleDynamicBuffer *dynamicBuffer)
{
    size_t numJoins;
    size_t numTables;

    numJoins = EAGLE_JOIN_LIST_SIZE( oldJoinList );
    numTables = numJoins + 1;

    EagleFilter *newMainFilter;
    EagleFilter *newJoinFilters; // TODO: Can this just be on stack?

    EagleJoin_List newJoinList;


    size_t origNumMainGroupMembers;

    newJoinFilters = eagle_dynamic_buffer_alloc( dynamicBuffer, sizeof(EagleFilter) * numJoins );


    EagleFilter_Group *newRootGroup = NULL; // = NULL needed because gcc doesn't see this is bound by determinedOrder == 0 never intersecting with newNumFiltersPerStage[0] != 0
    EagleFilter_Group_Member *origRootGroupMembers;

    origNumMainGroupMembers = oldMainFilter.group.numGroupMembers;


    origRootGroupMembers = oldMainFilter.group.groupMembers;


    ssize_t determinedOrders[ origNumMainGroupMembers ];
    size_t  newNumFiltersPerStage[ numTables ];

    memset(newNumFiltersPerStage, 0x0, sizeof(size_t) * numTables );

    for ( size_t mainGroupMemberIdx=0; mainGroupMemberIdx < origNumMainGroupMembers; mainGroupMemberIdx++ )
    {
        EagleFilter_Group_Member thisMember;
        ssize_t determinedOrder;

        thisMember = origRootGroupMembers[ mainGroupMemberIdx ];

        determinedOrder = _eagledb_filter_determine_order( allTableFastHashesList, thisMember.member );

        if ( unlikely(determinedOrder < 0 ) )
            return false;

        determinedOrders[ mainGroupMemberIdx ] = determinedOrder;
        newNumFiltersPerStage[ determinedOrder ] += 1;
    }

    size_t newNumMainGroupMembers;

    newNumMainGroupMembers = newNumFiltersPerStage[0];

    if ( newNumMainGroupMembers == 0 )
    {
        newMainFilter = NULL;
        outStageFilters[0] = NULL;
    }
    else
    {

        newMainFilter = eagle_dynamic_buffer_alloc( dynamicBuffer, sizeof(EagleFilter) ); // TODO: This can just be a one-level pointer and override the stack variable

        newMainFilter->filterType = EAGLEFILTER_TYPE_GROUP;


        newMainFilter->group.groupMembers = eagle_dynamic_buffer_alloc( dynamicBuffer, sizeof(EagleFilter_Group_Member) * (newNumMainGroupMembers) );
        newMainFilter->group.numGroupMembers = newNumMainGroupMembers;

        newRootGroup = & newMainFilter->group;

        outStageFilters[0] = newMainFilter;

    }

    // Allocate the stage filter and main group for each stage, or NULL it.
    for ( size_t joinNum=0; joinNum < numJoins; joinNum++ )
    {
        if ( newNumFiltersPerStage[ joinNum + 1 ] == 0 )
        {
            outStageFilters[ joinNum + 1 ] = NULL;
        }
        else
        {

            EagleFilter newStageFilter;
            EagleFilter *newStageFilterPtr;
            size_t numGroupMembers;

            newStageFilter = eaglefilter_group_create();

            newStageFilterPtr = eagle_dynamic_buffer_alloc( dynamicBuffer, sizeof(EagleFilter) );

            numGroupMembers = newNumFiltersPerStage[joinNum + 1];

            newStageFilter.group.groupMembers = eagle_dynamic_buffer_alloc( dynamicBuffer, sizeof(EagleFilter_Group_Member) * numGroupMembers );
            newStageFilter.group.numGroupMembers = numGroupMembers;

            *newStageFilterPtr = newStageFilter;

            outStageFilters[joinNum + 1] = newStageFilterPtr;

        }
    }

    // reset newNumFiltersPerStage to use as the index
    memset(newNumFiltersPerStage, 0x0, sizeof(size_t) * numTables );

    for ( size_t mainGroupMemberIdx=0; mainGroupMemberIdx < origNumMainGroupMembers; mainGroupMemberIdx++ )
    {
        EagleFilter_Group_Member thisMember;
        ssize_t determinedOrder;

        thisMember = origRootGroupMembers[ mainGroupMemberIdx ];

        determinedOrder = determinedOrders[ mainGroupMemberIdx ];

        if ( thisMember.mergeTypeLeft == EAGLEFILTER_MERGE_TYPE_NONE )
            thisMember.mergeTypeLeft = EAGLEFILTER_MERGE_TYPE_AND;

        if ( thisMember.member.filterType == EAGLEFILTER_TYPE_GROUP )
        {
            if ( thisMember.member.group.groupMembers[0].mergeTypeLeft == EAGLEFILTER_MERGE_TYPE_NONE )
                thisMember.member.group.groupMembers[0].mergeTypeLeft = EAGLEFILTER_MERGE_TYPE_AND;
        }

        if ( determinedOrder == 0 )
        {
            newRootGroup->groupMembers[ newNumFiltersPerStage[0]++ ] = thisMember; // TODO: Is mergeLeftType going to be correct here in all circumstances?
            if ( newNumFiltersPerStage[0] == 1 )
                newRootGroup->groupMembers[0].mergeTypeLeft = EAGLEFILTER_MERGE_TYPE_NONE;


        }
        else
        {
            EagleFilter *moveToStageFilter;

            moveToStageFilter = outStageFilters[ determinedOrder ];

            moveToStageFilter->group.groupMembers[ newNumFiltersPerStage[determinedOrder]++ ] = thisMember;
            if ( newNumFiltersPerStage[ determinedOrder] == 1 )
                moveToStageFilter->group.groupMembers[0].mergeTypeLeft = EAGLEFILTER_MERGE_TYPE_NONE;

        }

    }

    *outNewMainFilter = newMainFilter;

    return true;

}

static void __eagledb_filter_hash_and_populate_tablefield_map_comparison ( EagleTableFieldMap *tableFieldMap, EagleFilter_Comparison *comparisonPtr, uint64_t_list allTableFastHashesList, uint32_t *outNumFieldsPerTable )
{
    EagleQueryComponent *leftSidePtr;
    EagleQueryComponent *rightSidePtr;

    leftSidePtr = & comparisonPtr->leftSide;

    switch ( leftSidePtr->componentType )
    {
        case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:

            uint64_t leftTableNameFastHash;

            leftTableNameFastHash = leftSidePtr->asFieldHashed.tableNameFastHash;

            eagle_tablefield_map_insert_unique( tableFieldMap, leftTableNameFastHash, leftSidePtr->asFieldHashed.fieldNameFastHash );


            if ( outNumFieldsPerTable )
            {

                bool foundIt;

                size_t matchIdx;

                matchIdx = find_uint64_in_u64list(leftTableNameFastHash, allTableFastHashesList, &foundIt );

                if ( likely(foundIt) )
                    outNumFieldsPerTable[ matchIdx ] += 1;

            }

            break;

        default:

            break; // ignore constant and constant list

    }

    rightSidePtr = & comparisonPtr->rightSide;

    switch ( rightSidePtr->componentType )
    {
        case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:

            uint64_t rightTableNameFastHash;

            rightTableNameFastHash = rightSidePtr->asFieldHashed.tableNameFastHash;

            eagle_tablefield_map_insert_unique( tableFieldMap, rightSidePtr->asFieldHashed.tableNameFastHash, rightSidePtr->asFieldHashed.fieldNameFastHash );

            if ( outNumFieldsPerTable )
            {

                bool foundIt;

                size_t matchIdx;

                matchIdx = find_uint64_in_u64list(rightTableNameFastHash, allTableFastHashesList, &foundIt );

                if ( likely(foundIt) )
                    outNumFieldsPerTable[ matchIdx ] += 1;
            }

            break;

        default:

            break;

    }
}

static void __eagledb_filter_hash_and_populate_tablefield_map_group ( EagleTableFieldMap *tableFieldMap, EagleFilter_Group *filterGroupPtr, uint64_t_list allTableFastHashesList, uint32_t *outNumFieldsPerTable )
{
    size_t filterGroupSize;

    filterGroupSize = filterGroupPtr->numGroupMembers;

    for ( size_t i=0; i < filterGroupSize; i++ )
    {
        EagleFilter *thisGroupMemberPtr;

        thisGroupMemberPtr = & filterGroupPtr->groupMembers[i].member;

        if ( likely(thisGroupMemberPtr->filterType == EAGLEFILTER_TYPE_COMPARISON ) )
        {
            __eagledb_filter_hash_and_populate_tablefield_map_comparison( tableFieldMap, & thisGroupMemberPtr->comparison, allTableFastHashesList, outNumFieldsPerTable );
        }
        else
        {
            __eagledb_filter_hash_and_populate_tablefield_map_group( tableFieldMap, & thisGroupMemberPtr->group, allTableFastHashesList, outNumFieldsPerTable );
        }

    }

}

static void eagledb_filter_hash_and_populate_tablefield_map_get_fieldcount( EagleTableFieldMap *tableFieldMap, EagleFilter *filter, uint64_t_list allTableFastHashesList, uint32_t *outNumFieldsPerTable )
{
    if ( !filter )
        return;

    if ( likely(filter->filterType == EAGLEFILTER_TYPE_GROUP ) )
    {
        __eagledb_filter_hash_and_populate_tablefield_map_group( tableFieldMap, & filter->group, allTableFastHashesList, outNumFieldsPerTable );
    }
    else
    {
        __eagledb_filter_hash_and_populate_tablefield_map_comparison( tableFieldMap, &filter->comparison, allTableFastHashesList, outNumFieldsPerTable );
    }


}

void eagledb_filter_hash_and_populate_tablefield_map( EagleTableFieldMap *tableFieldMap, EagleFilter *filter )
{
    return eagledb_filter_hash_and_populate_tablefield_map_get_fieldcount( tableFieldMap, filter, U64_LIST_NULL, NULL );
}

EagleSearchResult *eagledb_join_with_filters(EagleDB *eagleDB, sized_ptr_t tableName,
        EagleFilter *filter, EagleJoin_List *joins, EagleSortBy_Field_List *sortByFieldsList, size_t limitNumRecords,

        EagleTableFieldMap *selectFieldMap,
        EagleTableFieldMap *filterFieldMap,
        uint64_t     *allTableFastHashes,
        uint64_t     *tableAliasFastHashes,
        EagleTable **allTables,

        size_t *outNumRecords,
        record_id_t_list *outMatchedRecordIds)
{

    EagleSearchResult *searchResult;

    record_id_t_list matchedRecordIds;
    size_t numMatchedRecords;

    size_t numJoins = 0;
    size_t numStages;

    numJoins = joins->numJoins;
    numStages = numJoins + 1;


    #ifdef DO_SEARCH_TIMING
    int64_t joinTimestamps[8];
    #endif

    get_time_ms( joinTimestamps[0] );

    for ( size_t i=0; i < numJoins; i++ )
    {
        eagledb_filter_hash_and_populate_tablefield_map( filterFieldMap, & joins->joins[i].joinFilter );
    }
    size_t totalSelectComponents;

    totalSelectComponents = selectFieldMap->totalNumComponents;

    EagleDynamicBuffer *dynamicFilterBuffer;
    EagleTableFieldMap **filterTableFieldMapsWhere;
    EagleTableFieldMap **filterTableFieldMapsJoinOn;

    EagleFilter *allStageFilters[numStages];
//    memset(allStageFilters, 0x0, sizeof(EagleFilter*) * numTables );

    dynamicFilterBuffer = eagle_dynamic_buffer_create( 4096 );

    uint64_t_list allTableFastHashesList;
    uint64_t_list tableAliasFastHashesList;

    allTableFastHashesList = uint64_t_list_create( numStages, allTableFastHashes );
    tableAliasFastHashesList = uint64_t_list_create( numStages, tableAliasFastHashes );

    if ( filter )
    {
        bool splitFiltersSuccess;

        splitFiltersSuccess = _eagledb_filter_split_filter_for_joins( tableAliasFastHashesList, *filter, *joins, &filter, allStageFilters, dynamicFilterBuffer);

/*            if ( rearrangeSuccess )
        {
            pt_print_client_output(1, PT_STATSTR("Rearranged successfully\n"));
        }
        else
        {
            pt_print_client_output(1, PT_STATSTR("FAILED TO REARRANGE\n"));
        }
*/
    }
    else
    {
        memset(allStageFilters, 0x0, sizeof(EagleFilter*) * numStages );
    }

    EagleJoin *allJoins;

    allJoins = joins->joins;

    filterTableFieldMapsWhere = alloca( sizeof(EagleTableFieldMap *) * numStages );
    filterTableFieldMapsJoinOn = alloca( sizeof(EagleTableFieldMap *) * numStages );

    allStageFilters[0] = filter;

    uint32_t numWhereFilterFieldsByTable[numStages];

    memset(numWhereFilterFieldsByTable, 0x0, sizeof(uint32_t) * numStages );

    uint32_t *numJoinOnFilterFieldsByStage[numStages];

    for ( uint32_t i=0; i < numStages; i++ )
    {
        numJoinOnFilterFieldsByStage[i] = alloca( sizeof(uint32_t) * numStages );
        memset( numJoinOnFilterFieldsByStage[i], 0x0, sizeof(uint32_t) * numStages );
    }

    filterTableFieldMapsWhere[0] = eagle_tablefield_map_create( 1 );
    filterTableFieldMapsJoinOn[0] = eagle_tablefield_map_create( 1 );

    eagledb_filter_hash_and_populate_tablefield_map_get_fieldcount( filterTableFieldMapsWhere[0], filter, tableAliasFastHashesList, numWhereFilterFieldsByTable );

    for ( uint32_t i=1; i <= numJoins; i++ )
    {
        filterTableFieldMapsWhere[i] = eagle_tablefield_map_create( i + 1 );

        // Add in stage filters and the join filters
        eagledb_filter_hash_and_populate_tablefield_map_get_fieldcount( filterTableFieldMapsWhere[i], allStageFilters[i], tableAliasFastHashesList, numWhereFilterFieldsByTable );

        filterTableFieldMapsJoinOn[i] = eagle_tablefield_map_create( i + 1 );
        eagledb_filter_hash_and_populate_tablefield_map_get_fieldcount( filterTableFieldMapsJoinOn[i], & allJoins[i - 1].joinFilter, tableAliasFastHashesList, numJoinOnFilterFieldsByStage[i] );

    }

    // Collapse left joins with WHERE fields into inner joins.
    for ( uint32_t i=1; i <= numJoins; i++ )
    {
        if ( allJoins[i - 1].joinType != EAGLE_JOIN_TYPE_INNER && numWhereFilterFieldsByTable[i] > 0 )
        {
            allJoins[i - 1].joinType = EAGLE_JOIN_TYPE_INNER;
        }
    }

    get_time_ms( joinTimestamps[1] );

    // Joins != NULL
    bool joinSuccess;

    record_id_t_list *matchedRecordIdsPerTable = NULL;

    bool noResult = true;
    bool keepGoing = true;

    EagleFilterJoin_ProcessData joinProcessData;
    EagleFilterJoin_ProcessData_ExtraStack *joinProcessExtraStack;

    joinProcessExtraStack = eagle_filter_join_extrastack_alloc( numStages );
    eagle_filter_join_extrastack_zero(joinProcessExtraStack, numStages );

    joinProcessData = eagle_filter_join_process_data_create( eagleDB, allTables, allTableFastHashes, tableAliasFastHashes, allStageFilters, *joins, filterTableFieldMapsWhere, filterTableFieldMapsJoinOn,
            numWhereFilterFieldsByTable, numJoinOnFilterFieldsByStage, numStages, joinProcessExtraStack );

    record_id_t **recordIdsPerRow = NULL;

    for ( uint32_t stageNum=0; stageNum < numStages; stageNum++)
    {
        keepGoing = eagle_filter_join_process_stage_get_ids( &joinProcessData, stageNum );

        noResult = ! keepGoing;

        if ( unlikely(noResult) )
        {
            break;
        }

    }

    if ( unlikely(noResult ) )
    {
        fprintf(stderr, "NO RESULT\n");
        *outNumRecords = 0;
        numMatchedRecords = 0;
        searchResult = NULL;

        *outMatchedRecordIds = RECORD_ID_LIST_NULL;

        goto __cleanup_and_return;
    }
    get_time_ms( joinTimestamps[2] );

    matchedRecordIdsPerTable = joinProcessData.prevRecordIdsByTable;


    recordIdsPerRow = eagle_filter_join_process_stage_build_id_association_trees( & joinProcessData, &matchedRecordIds );

    if ( unlikely(RECORD_ID_LIST_SIZE(matchedRecordIds) == 0 ) )
    {
        *outNumRecords = 0;
        *outMatchedRecordIds = RECORD_ID_LIST_NULL;
        numMatchedRecords = 0;
        searchResult = NULL;

        goto __cleanup_and_return; // TODO: MAke sure this is safe
//        return NULL;
    }
    get_time_ms( joinTimestamps[3] );

//        matchedRecordIds = matchedRecordIdsPerTable[0];

    searchResult = eagle_search_result_alloc( RECORD_ID_LIST_SIZE(matchedRecordIds), totalSelectComponents );

    EagleTableFieldMap_Item mainTableMapItem;


    mainTableMapItem = eagle_tablefield_map_get_all_for_table( selectFieldMap, tableAliasFastHashes[0] );

    /* Don't use strip nulls here. If any records went missing, we need to just NULL them and keep our 1:1 rowNum -> ids association.
        Backfill will handle not trying to write to a null row, and we will discard null rows during final output.
    */
    searchResult = eagletable_load_fielddata_by_record_ids(allTables[0], matchedRecordIds, uint64_t_list_create(mainTableMapItem.numFields, mainTableMapItem.fieldNameFastHashes), mainTableMapItem.fillTheseFieldIdxs, searchResult, &numMatchedRecords);

/*    *outNumRecords = numMatchedRecords;
    searchResult->numRows = numMatchedRecords;
    return searchResult;
*/

    if ( unlikely(numMatchedRecords) == 0 )
    {
        *outNumRecords = 0;
        *outMatchedRecordIds = RECORD_ID_LIST_NULL;

        goto __cleanup_and_return;
    }

    get_time_ms( joinTimestamps[4] );

    searchResult->numRows = numMatchedRecords;


    for ( size_t stageNum=1; stageNum < numStages; stageNum++ )
    {
        EagleTable *joinTable;
        uint64_t_list  fieldNameFastHashesList;
        EagleTableFieldMap_Item thisTableMapItem;

        joinTable = allTables [ stageNum ];

        thisTableMapItem = eagle_tablefield_map_get_all_for_table( selectFieldMap, tableAliasFastHashes[stageNum] ); // TODO: Limit tableFieldMap or create new for only ORDER/SORT/SELECT fields, we have already done WHERE.

        if ( thisTableMapItem.numFields == 0 )
            continue;

        fieldNameFastHashesList = uint64_t_list_create(thisTableMapItem.numFields, thisTableMapItem.fieldNameFastHashes);


        for ( size_t rowNum = 0; rowNum < numMatchedRecords; rowNum++ )
        {
            record_id_t *recordIdsForThisRow;
            record_id_t myRecordId;

            recordIdsForThisRow = recordIdsPerRow[ rowNum ];

            myRecordId = recordIdsForThisRow[ stageNum ];

            if ( unlikely(myRecordId == 0 ) )
                continue;

            eagletable_backfill_fielddata_by_record_id( joinTable, myRecordId,
                & rowNum, // fillTheseResultRows
                1, // numRowsToFill
                fieldNameFastHashesList,
                thisTableMapItem.fillTheseFieldIdxs,
                searchResult
            );
        }
    }


__cleanup_and_return:

    for ( size_t rowNum = 0; rowNum < numMatchedRecords; rowNum++ )
    {
        je_free( recordIdsPerRow[rowNum] );
    }
    je_free(recordIdsPerRow);

    get_time_ms( joinTimestamps[5] );

    // TODO: Do this in a delayed free so we don't wait for the destroy. Other destroy places as well
    eagle_filter_join_process_data_destroy ( & joinProcessData );

    for ( size_t i=0; i < numStages; i++ )
    {
        eagle_tablefield_map_destroy( filterTableFieldMapsWhere[i] );
        eagle_tablefield_map_destroy( filterTableFieldMapsJoinOn[i] );
    }


    eagle_dynamic_buffer_destroy ( dynamicFilterBuffer );

    *outNumRecords = numMatchedRecords;

    *outMatchedRecordIds = matchedRecordIds;

    get_time_ms( joinTimestamps[6] );

    #ifdef DO_SEARCH_TIMING
    pt_print_client_errorln(PT_STATSTR("Join times are: "),
            PT_STATSTR("\n\t0: "), PT_UINT64( joinTimestamps[0]), PT_STATSTR("  (start of join)"),
            PT_STATSTR("\n\t1: "), PT_UINT64( joinTimestamps[1]), PT_STATSTR("  (sorted filters, pre-data)"),
            PT_STATSTR("\n\t2: "), PT_UINT64( joinTimestamps[2]), PT_STATSTR("  (processed primary queries)"),
            PT_STATSTR("\n\t3: "), PT_UINT64( joinTimestamps[3]), PT_STATSTR("  (built association row maps)"),
            PT_STATSTR("\n\t4: "), PT_UINT64( joinTimestamps[4]), PT_STATSTR("  (loaded primary result data)"),
            PT_STATSTR("\n\t5: "), PT_UINT64( joinTimestamps[5]), PT_STATSTR("  (backfilled results w/ join tables)"),
            PT_STATSTR("\n\t6: "), PT_UINT64( joinTimestamps[6]), PT_STATSTR("  (cleaned up, returning results)"),
            PT_STATSTR("\n\nTotal Join time: "), PT_UINT64( joinTimestamps[6] - joinTimestamps[0] ), PT_STATSTR("ms\n")
    );
    #endif

    return searchResult;

}

// TODO: These should be pointers maybe? Evaluate and get back to me. Stop talking to yourself. No, you first.
typedef struct
{
    EagleQueryComponent_Constant *constant;
    uint32_t fieldIdx;

} _ConstantToFieldIdx;

typedef struct
{
    EagleQueryComponent_Calculation *calculation;
    uint32_t fieldIdx;

} _CalculationToFieldIdx;


void  _handle_constant_fills( EagleSearchResult *searchResult, uint32_t numConstantFields, _ConstantToFieldIdx *constantFieldsToIdx)
{
    if ( numConstantFields == 0 )
        return;

    EagleTableRecord_Field **matchedRecords;
    size_t numMatchedRecords;

    matchedRecords = searchResult->rows;
    numMatchedRecords = searchResult->numRows;

    for ( size_t rowNum=0; rowNum < numMatchedRecords; rowNum++ )
    {
        for ( uint32_t constantFieldNum=0; constantFieldNum < numConstantFields; constantFieldNum++ )
        {
            _ConstantToFieldIdx thisConstantInfo;

            thisConstantInfo = constantFieldsToIdx[ constantFieldNum ];

            // Do we need the hash? Just copy the data for now.
            memcpy( & matchedRecords[rowNum][thisConstantInfo.fieldIdx], & thisConstantInfo.constant->data, sizeof(sized_ptr_t));
        }
    }

}

void   _handle_calculation_fills( EagleSearchResult *searchResult, EagleTableFieldMap *selectFieldMap, uint32_t numCalculationFields, _CalculationToFieldIdx *calculationFieldsToIdx, EagleSchema_Field_Type *selectComponentFieldTypes )
{
    if ( numCalculationFields == 0 )
        return;

    EagleTableRecord_Field **matchedRecords;
    size_t numMatchedRecords;

    matchedRecords = searchResult->rows;
    numMatchedRecords = searchResult->numRows;

    PRNCompiledExpression *compiledExpressions[ numCalculationFields ];

    size_t extraSpaceNeeded;

    extraSpaceNeeded = (numCalculationFields * numMatchedRecords) * sizeof(uint64_t);

    char *additionalDataBlock;

    additionalDataBlock = eagle_search_result_alloc_datablock( searchResult, extraSpaceNeeded );

    for ( uint32_t calculationFieldNum=0; calculationFieldNum < numCalculationFields; calculationFieldNum++ )
    {
        _CalculationToFieldIdx thisCalculationInfo;
        EagleQueryComponent_Calculation calcComponent;

        thisCalculationInfo = calculationFieldsToIdx[ calculationFieldNum ];

        calcComponent = *( thisCalculationInfo.calculation );

        PRNCompiledExpression *thisCompiledExpression;

        EagleSchema_Field_Type minimumCompiledType;

        // Default to signed
        minimumCompiledType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;

        // Promote if any referenced field is a double
        for ( uint32_t i=0; i < calcComponent.numReferencedFields; i++ )
        {
            if ( calcComponent.referencedFieldTypes[i] == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
            {
                minimumCompiledType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
                break;
            }
        }


        thisCompiledExpression = prn_compile_expression( calcComponent.calcStr, calcComponent.referencedFieldSpans, calcComponent.numReferencedFields, minimumCompiledType );

        // Export our calculated output type back to the field positions

        selectComponentFieldTypes[ thisCalculationInfo.fieldIdx ] = thisCompiledExpression->compiledAsType;

        compiledExpressions[ calculationFieldNum ] = thisCompiledExpression;
    }


    void **allFieldValues[ numCalculationFields ];

    for ( size_t i=0; i < numCalculationFields; i++ )
    {
        allFieldValues[i] = (void**) alloca( sizeof(void* ) * (calculationFieldsToIdx[ i ].calculation->numReferencedFields + 1 ));
    }

    // CALCULATIONS LIST FILL
    for ( size_t rowNum=0; rowNum < numMatchedRecords; rowNum++ )
    {
        EagleTableRecord_Field *thisRow;

        thisRow = matchedRecords[ rowNum ];

        for ( uint32_t calculationFieldNum=0; calculationFieldNum < numCalculationFields; calculationFieldNum++ )
        {
            _CalculationToFieldIdx thisCalculationInfo;
            EagleQueryComponent_Calculation calcComponent;

            thisCalculationInfo = calculationFieldsToIdx[ calculationFieldNum ];

            calcComponent = *( thisCalculationInfo.calculation );

            PRNCompiledExpression *thisCompiledExpression;

            thisCompiledExpression = compiledExpressions[ calculationFieldNum ];

            EagleSchema_Field_Type compiledExpressionFieldType;

            // TODO: We need to get this type back to the client
            compiledExpressionFieldType = thisCompiledExpression->compiledAsType;

            void **fieldValues;
            fieldValues = allFieldValues[ calculationFieldNum ];

            uint64_t *fieldValuesAsUint = (uint64_t*)fieldValues;
            int64_t  *fieldValuesAsInt = (int64_t *)fieldValues;
            double   *fieldValuesAsDouble = (double *)fieldValues;


            for ( size_t refFieldIdx = 0; refFieldIdx < calcComponent.numReferencedFields; refFieldIdx++ )
            {
                EagleQueryComponent_Field_Hashed hashedField;

                hashedField = calcComponent.referencedFields[ refFieldIdx ];

                uint64_t matchedTableNameFastHash;
                uint64_t matchedFieldNameFastHash;

                matchedTableNameFastHash = hashedField.tableNameFastHash;
                matchedFieldNameFastHash = hashedField.fieldNameFastHash;

                bool foundField;
                size_t fieldIdx;

                fieldIdx = eagle_tablefield_map_find_field_fill_idx( selectFieldMap, matchedTableNameFastHash, matchedFieldNameFastHash, &foundField );

                if ( unlikely( ! foundField ) )
                {
                    pt_print_client_error(PT_STATSTR("Cannot calculate field! Unknown field name reference \""),
                        PT_SIZED_PTR(HASHED_SIZED_PTR_AS_SIZED_PTR(hashedField.tableName)),
                        PT_STATSTR("."),
                        PT_SIZED_PTR(HASHED_SIZED_PTR_AS_SIZED_PTR(hashedField.fieldName)),
                        PT_STATSTR(" . Skipping.\n"));

                        // This should be an error TODO
                    continue;
                }

                sized_ptr_t rowVal;
                memcpy( & rowVal, & thisRow[fieldIdx], sizeof(sized_ptr_t) );

                if ( unlikely(SIZED_PTR_SIZE(rowVal) == 0 ) )
                {
                    pt_print_stderrln(PT_STATSTR("NULL VALUE DETECTED IN ROW DATA DURING CALCULATION, NULLING RESULTING COLUMN"));

                    memset( & matchedRecords[rowNum][thisCalculationInfo.fieldIdx], 0x0, sizeof(hashed_sized_ptr_t) );
                    continue;

                    // Don't try to run on a null field.
                    //          Replace it with 0 for now. Does this break anything? TODO

                    //static int64_t _NULL_INT = 0;

                    //rowVal = (sized_ptr_t) { .ptr = & _NULL_INT, .ptrSize = sizeof(uint64_t) };

                }
                else if ( unlikely(SIZED_PTR_SIZE(rowVal) != sizeof(uint64_t) ) )
                {
                    pt_print_stderrln(PT_STATSTR("NON-NUMERIC VALUE DETECTED IN ROW DATA DURING CALCULATION! NULLING RESULTING COLUMN"));
                    memset( & matchedRecords[rowNum][thisCalculationInfo.fieldIdx], 0x0, sizeof(hashed_sized_ptr_t) );
                    continue;
                }

                // Now, convert the row value from its stored type to the expected type
                switch( calcComponent.referencedFieldTypes[ refFieldIdx ] )
                {
                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
                    {
                        uint64_t uval = *(SIZED_PTR_AS(rowVal, uint64_t *));

                        if ( compiledExpressionFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                        {
                            fieldValuesAsDouble[ refFieldIdx ] = (double)uval;
                        }
                        else
                        {
                            fieldValuesAsUint[ refFieldIdx ] = uval;
                        }

                        break;
                    }

                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
                    {
                        int64_t sval = *(SIZED_PTR_AS(rowVal, int64_t *));

                        if ( compiledExpressionFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                        {
                            fieldValuesAsDouble[ refFieldIdx ] = (double)sval;
                        }
                        else
                        {
                            fieldValuesAsInt[ refFieldIdx ] = sval;
                        }

                        break;
                    }

                    case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                    {
                        double dval = *(SIZED_PTR_AS(rowVal, double *));

                        if ( compiledExpressionFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                        {
                            fieldValuesAsDouble[ refFieldIdx ] = dval;
                        }
                        else
                        {
                            fieldValuesAsInt[ refFieldIdx ] = (int64_t)dval;
                        }
/*                        else if ( compiledExpressionFieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED  )
                        {
                            fieldValuesAsInt[ refFieldIdx ] = (int64_t)dval;
                        }
                        else
                        {
                            // We are in unsigned... but if this double is signed, we need to promote to a signed result
                            if ( unlikely( dval < 0 ) )
                            {
                                compiledExpressionFieldType = thisCompiledExpression->compiledAsType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
                                fieldValuesAsInt[ refFieldIdx ] = (int64_t)dval;
                            }
                            else
                            {
                                fieldValuesAsUint[ refFieldIdx ] = (uint64_t)dval;
                            }
                        }
*/

                        break;
                    }
                    default:
                        break;
                }

            }

            char *rawDataPtr;

            rawDataPtr = additionalDataBlock;
            additionalDataBlock += sizeof(uint64_t);

            switch ( compiledExpressionFieldType )
            {
/*                case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
                {

                    uint64_t *dataPtr;
                    dataPtr = (uint64_t *) rawDataPtr;

                    *dataPtr = prn_evaluate_expression_as_uint( thisCompiledExpression, fieldValuesAsUint );
                    break;
                }
*/
                case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
                {

                    int64_t *dataPtr;
                    dataPtr = (int64_t *) rawDataPtr;

                    *dataPtr = prn_evaluate_expression_as_int( thisCompiledExpression, fieldValuesAsInt );
                    break;
                }
                case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                {

                    double *dataPtr;
                    dataPtr = (double *) rawDataPtr;

                    *dataPtr = prn_evaluate_expression_as_double( thisCompiledExpression, fieldValuesAsDouble );
                    break;
                }
                default:
                    break;
            }

            // Do we need the hash? Just copy the data for now. When we do aliases, we will need the hashes as well. TODO
            sized_ptr_t dataSptr = sized_ptr_t_create( rawDataPtr , sizeof(uint64_t));
            memcpy( & matchedRecords[rowNum][thisCalculationInfo.fieldIdx], & dataSptr, sizeof(sized_ptr_t));
        }

    }

}

EagleSearchResult *eagledb_search_with_filters(EagleDB *eagleDB, sized_ptr_t tableName, EagleQueryComponent_List selectComponents, uint64_t *componentAliases, uint64_t *tableAliasFastHashes,
        EagleFilter *filter, EagleJoin_List *joins, EagleSortBy_Field_List *sortByFieldsList, EagleQueryComponent_List *groupByComponents, size_t limitNumRecords, EagleSchema_Field_Type *outFieldTypes)
{

    EagleTableRecord_Field **matchedRecords;
    size_t numMatchedRecords;

    record_id_t_list matchedRecordIds;

    EagleTable *table;

    uint64_t tableNameFastHash = FAST_HASH_FUNC_SPTR(tableName);

    table = eagledb_get_table_by_fasthash(eagleDB, tableNameFastHash);

    if ( unlikely( ! table ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Cannot query. Unknown table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR("!\n")
        );
        return NULL;
    }

    #ifdef DO_SEARCH_TIMING
      int64_t mainTimestamps[10];
      memzero64(mainTimestamps, sizeof(int64_t) * 10 );
    #endif


    get_time_ms( mainTimestamps[0] );

    // TODO: split by table

    size_t numSelectComponents;
    size_t totalSelectComponents;

    numSelectComponents = EAGLE_QUERY_COMPONENT_LIST_SIZE(selectComponents);


    size_t numTables;

    numTables = 1;
    if ( joins )
        numTables += joins->numJoins;


    EagleTableFieldMap *filterFieldMap;
    EagleTableFieldMap *selectFieldMap;

    filterFieldMap = eagle_tablefield_map_create(numTables);
    selectFieldMap = eagle_tablefield_map_create(numTables);

    totalSelectComponents = numSelectComponents;


    // TODO: Need to loop over all the joins, sorts, groupbys, and gather all the fields used.
    //   Return as map or other grouping for tableName -> fieldName

    // selectComponents needs to become or be derived from this mapping, so it is split by table


    uint64_t     allTableFastHashes[numTables];
    EagleTable * allTables[numTables];


    allTableFastHashes[0] = tableNameFastHash;
    allTables[0] = table;


    for ( size_t i=1; i < numTables; i++ )
    {
        uint64_t thisJoinUseTableFastHash;

        thisJoinUseTableFastHash =  joins->joins[i - 1].useTableFastHash;

        allTableFastHashes[i] = thisJoinUseTableFastHash;

        EagleTable *thisJoinTable;

/*
        if ( tableNameAliasesList )
        {
            uint64_t aliasedToTableFastHash;

            aliasedToTableFastHash = indexed_fast_hash_list_find_idx( tableNameAliasesList, thisJoinUseTableFastHash );

            if ( likely(aliasedToTableFastHash != INDEXED_FAST_HASH_LIST_NO_RESULT_SENTINAL ))
                thisJoinUseTableFastHash =  aliasedToTableFastHash;

        }
*/

        thisJoinTable = eagledb_get_table_by_fasthash( eagleDB, thisJoinUseTableFastHash );
        if ( unlikely( thisJoinTable == NULL ) )
        {
            pt_print_client_errorln(PT_STATSTR("ERROR: Unknown table in SELECT: "), PT_SIZED_PTR( joins->joins[i - 1].joinTableName ) );
            return NULL;
        }

        allTables[i] = thisJoinTable;

    }


    uint64_t_list fetchFieldNameFastHashes;

    size_t numSelectAggregates = 0;

    bool resultsAreAggregate = false;


    bool hasCountStar = false;

    _ConstantToFieldIdx constantFieldsToIdx[numSelectComponents];
    _CalculationToFieldIdx calculationFieldsToIdx[numSelectComponents];
    uint32_t              numConstantFields = 0;
    uint32_t              numCalculationFields   = 0;

    // Extract schema types of all our select components. Sort fields will be handled later.

    EagleSchema_Field_Type selectComponentFieldTypes[numSelectComponents];
    EagleSchema_Field_Type storedFieldTypes[numSelectComponents];

    memset(storedFieldTypes, 0x0, sizeof(EagleSchema_Field_Type) * numSelectComponents );

    // TODO: Extract aggregate types in this loop as well? Can we save scanning the record on the switches and just go direct by linear list?



    ////////////////////////////////////////////////////
    ///////  PROCESS REQUESTED OUTPUT COMPONENTS ///////
    ////////////////////////////////////////////////////
    for ( size_t i=0; i < numSelectComponents; i++ )
    {
        EagleQueryComponent *thisComponent = & EAGLE_QUERY_COMPONENT_LIST_ITEM( selectComponents, i);


        switch ( thisComponent->componentType )
        {
            case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:
                break; // Includes FIELD and FIELD_HASHED

            case EAGLE_QUERY_COMPONENT_TYPE_CONSTANT:

                selectFieldMap->totalNumComponents += 1; // Increment total num components to reserve our field index
                constantFieldsToIdx[ numConstantFields++ ] = (_ConstantToFieldIdx) { .constant = & thisComponent->asConstant, .fieldIdx = i };

                // Inerhit the data type for this constant
                selectComponentFieldTypes[ i ] = thisComponent->asConstant.dataType;

                continue;
                break;

            case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:

                selectFieldMap->totalNumComponents += 1; // Reserve the slot for the calculation results
                calculationFieldsToIdx[ numCalculationFields++ ] = (_CalculationToFieldIdx) { .calculation = & thisComponent->asCalculation, .fieldIdx = i };

                EagleQueryComponent_Field_AggregateType aggregateType;

                aggregateType = thisComponent->asCalculation.aggregateType;

                if ( aggregateType > EAGLE_QUERY_COMPONENT_FIELD_NORMAL )
                {

                    numSelectAggregates += 1;

                }
                // We don't know the type yet for calculation, so inherit default of BYTES for now. PRN will figure it out later.
                selectComponentFieldTypes[i] = EAGLE_SCHEMA_FIELD_TYPE_BYTES;

                continue;
                break;

            default:
                pt_print_stderr( PT_STATSTR( "UNHANDLED SELECT COMPONENT TYPE "), PT_UINT64( (uint64_t) thisComponent->componentType ), PT_STATSTR(" ! RUDELY ABORTING...\n"));
                return NULL;
                break;
        }

        // Process as a field
        if ( thisComponent->asFieldHashed.aggregateType > EAGLE_QUERY_COMPONENT_FIELD_NORMAL )
            numSelectAggregates += 1;

        EagleQueryComponent_Field_Hashed hashedField;

        hashedField = thisComponent->asFieldHashed;

        uint64_t thisTableNameHash;
        thisTableNameHash = hashedField.tableNameFastHash;


        if ( unlikely(hashedField.fieldNameFastHash == PRECALC_FAST_HASH_STAR && hashedField.aggregateType == EAGLE_QUERY_COMPONENT_FIELD_COUNT ) )
        {
            hasCountStar = true; // Can we do this better?
            selectComponentFieldTypes[ i ] = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED;
        }
        else
        {
            EagleSchema_Field_Type storedFieldType;
            EagleSchema_Field_Type outputFieldType;

            // Get the schema field type for this field
            if ( numTables == 1 )
            {
                storedFieldType = eagletable_schema_get_field_type(table, hashedField.fieldNameFastHash );
            }
            else
            {
                uint64_t useTableFastHash;
                useTableFastHash = hashedField.useTableFastHash;

                bool foundIt;
                size_t tableIdx;

                tableIdx = find_uint64_in_list( useTableFastHash, allTableFastHashes, numTables, &foundIt );

                if ( unlikely( !foundIt ) )
                {
                    pt_print_client_error( PT_STATSTR("Error: Unknown table name in select component: \""), PT_SIZED_PTR( hashedField.tableName ), PT_STATSTR("\" !\n") );
                    goto _handle_component_error;
                }

                storedFieldType = eagletable_schema_get_field_type( allTables[ tableIdx ], hashedField.fieldNameFastHash );
            }

            if ( unlikely( storedFieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES && hashedField.aggregateType > EAGLE_QUERY_COMPONENT_FIELD_NORMAL ) )
            {
                // If aggregate on a non-typed field, we assume float for avg otherwise signed int for all other aggregates
                outputFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
            }
            else
                outputFieldType = storedFieldType;

            if ( hashedField.aggregateType == EAGLE_QUERY_COMPONENT_FIELD_COUNT )
                outputFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED;
            else if ( hashedField.aggregateType == EAGLE_QUERY_COMPONENT_FIELD_AVG )
                outputFieldType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;

            selectComponentFieldTypes[ i ] = outputFieldType;
            storedFieldTypes[ i ] = storedFieldType;

        }

        eagle_tablefield_map_insert( selectFieldMap, thisTableNameHash, hashedField.fieldNameFastHash );

    }

    while ( 0 )
    {
        _handle_component_error:
        eagle_tablefield_map_destroy( selectFieldMap );
        eagle_tablefield_map_destroy( filterFieldMap );
        return NULL;
    }


    // We have all the requested fields in order. Scan calculation and add any ghost fields we need to complete calculation to the select fields map
    for ( uint32_t calculationComponentIdx=0; calculationComponentIdx < numCalculationFields; calculationComponentIdx++ )
    {
        _CalculationToFieldIdx thisCalcFieldInfo;

        thisCalcFieldInfo = calculationFieldsToIdx[ calculationComponentIdx ];

        EagleQueryComponent_Field_Hashed *referencedFields;

        referencedFields = thisCalcFieldInfo.calculation->referencedFields;

        uint32_t numReferencedFields;

        numReferencedFields = thisCalcFieldInfo.calculation->numReferencedFields;

        for ( uint32_t i=0; i < numReferencedFields; i++ )
        {
            EagleQueryComponent_Field_Hashed *referencedField;

            referencedField = & referencedFields[i];

            eagle_tablefield_map_insert_unique( selectFieldMap, referencedField->tableNameFastHash, referencedField->fieldNameFastHash );
        }

    }


    // Process WHERE and JOINS to extract any "ghost fields" we might need.
    if ( filter )
        eagledb_filter_hash_and_populate_tablefield_map( filterFieldMap, filter);



    // Since you can sort by leaf fields, there's really no validation here.. but pull out any aliases so they don't end up in the tablefieldmap
    if ( sortByFieldsList )
    {
        size_t numSortFields = sortByFieldsList->numFields;

        for ( size_t i=0; i < numSortFields; i++ )
        {
            EagleSortBy_Field *thisSortFieldPtr;

            thisSortFieldPtr = & sortByFieldsList->fields[i];


            if ( componentAliases && is_uint64_in_list1(thisSortFieldPtr->fieldComponentHashed.fieldNameFastHash, componentAliases, numSelectComponents) )
                continue; // don't add an alias as a ghost field

/*            else if ( thisSortFieldPtr->fieldComponentHashed.tableNameFastHash == 0 )
            {
                printf("Here.\n");
                continue;
            }
*/

            eagle_tablefield_map_insert_unique( selectFieldMap, thisSortFieldPtr->fieldComponentHashed.tableNameFastHash, thisSortFieldPtr->fieldComponentHashed.fieldNameFastHash);
        }
    }

    // Validate. TODO: This is duplicated work, but needs to be here to validate before we start hitting the database
    if ( groupByComponents != NULL )
    {
        size_t numGroupByComponents;

        numGroupByComponents = groupByComponents->numComponents;

        for ( size_t i=0; i < numGroupByComponents; i++ )
        {
            EagleQueryComponent *thisGroupByComponent;

            thisGroupByComponent = & groupByComponents->components[i];

//            eagle_query_component_field_convert_to_hashed( thisGroupByComponent ); // TODO: I think this is always hashed, now. Check

            uint64_t thisGroupByComponentFieldNameFastHash = thisGroupByComponent->asFieldHashed.fieldNameFastHash;

            bool didFind = false;
            size_t matchIdx;

            if ( componentAliases )
            {
                matchIdx = find_uint64_in_list( thisGroupByComponentFieldNameFastHash, componentAliases, numSelectComponents, &didFind);
                didFind = !!(matchIdx != EAGLESET_NO_RESULT_SENTINAL );
            }

            if ( likely( ! didFind ) )
            {
                matchIdx = eagle_tablefield_map_find_field_fill_idx( selectFieldMap, thisGroupByComponent->asFieldHashed.tableNameFastHash, thisGroupByComponentFieldNameFastHash, &didFind );

                if ( unlikely( ! didFind ) )
                {
                    pt_print_client_error( PT_STATSTR("Cannot run query: GROUP BY member \""), PT_SIZED_PTR(thisGroupByComponent->asFieldHashed.tableName), PT_STATSTR("."), PT_SIZED_PTR(thisGroupByComponent->asFieldHashed.fieldName),
                                            PT_STATSTR("\" not found in SELECT list.\n")
                    );
                    goto _handle_component_error;
                }
            }

            EagleQueryComponent *matchedSelectComponentPtr;

            matchedSelectComponentPtr = & EAGLE_QUERY_COMPONENT_LIST_ITEM(selectComponents,  matchIdx );

            if ( unlikely(matchedSelectComponentPtr->componentType == EAGLE_QUERY_COMPONENT_TYPE_CALCULATION ) )
            {
                pt_print_client_error( PT_STATSTR("Cannot run query: GROUP BY member \""), PT_SIZED_PTR(thisGroupByComponent->asFieldHashed.tableName), PT_STATSTR("."), PT_SIZED_PTR(thisGroupByComponent->asFieldHashed.fieldName),
                                        PT_STATSTR( "\" references a calculation.") );
                goto _handle_component_error;
            }
            if ( unlikely( matchedSelectComponentPtr->componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED && matchedSelectComponentPtr->asFieldHashed.aggregateType > EAGLE_QUERY_COMPONENT_FIELD_NORMAL ) )
            {
                pt_print_client_error( PT_STATSTR("Cannot run query: GROUP BY member \""), PT_SIZED_PTR(thisGroupByComponent->asFieldHashed.tableName), PT_STATSTR("."), PT_SIZED_PTR(thisGroupByComponent->asFieldHashed.fieldName),
                                        PT_STATSTR("\" references an aggregate.") );
                goto _handle_component_error;
            }


        }


    }


    totalSelectComponents = selectFieldMap->totalNumComponents;


    get_time_ms( mainTimestamps[1] );

    bool isAggregateOrGroup = numSelectAggregates | (uint64_t)groupByComponents;

    EagleSearchResult *searchResult;

    if ( joins != NULL )
    {
        ////////////////////////////////////////////////
        ////////////  SPLIT TO JOINS FUNC  /////////////
        ////////////////////////////////////////////////
        searchResult = eagledb_join_with_filters( eagleDB, tableName, filter, joins, sortByFieldsList, limitNumRecords,
                        selectFieldMap, filterFieldMap, allTableFastHashes, tableAliasFastHashes, allTables, &numMatchedRecords, &matchedRecordIds);

        get_time_ms( mainTimestamps[2] );
        if ( searchResult )
        {
            matchedRecords = searchResult->rows;

            _handle_constant_fills( searchResult, numConstantFields, constantFieldsToIdx );
            _handle_calculation_fills( searchResult, selectFieldMap, numCalculationFields, calculationFieldsToIdx, selectComponentFieldTypes );

        }

        else
            matchedRecords = NULL;

/*
        if ( numMatchedRecords == 0 )
        {
            // TODO: This if is repeated below.
            *outNumRecords = 0;
            eagle_tablefield_map_destroy( tableFieldMap );

            return NULL;
        }
*/

    }

    else
    {
        ////////////////////////////////////////////////
        /////////////////  ONE TABLE  //////////////////
        ////////////////////////////////////////////////

        // TODO: For single table, the client needs to forcibly collapse all tableName's to be the same, since we are more lax on the qualification rules, there.
        EagleTableFieldMap_Item firstTableMapItem;

        firstTableMapItem = eagle_tablefield_map_get_all_for_table( selectFieldMap, tableAliasFastHashes[0] );

        // Allocate to the max number of select components, and we will overwrite for each query
        uint64_t *fetchFieldNameFastHashesData = firstTableMapItem.fieldNameFastHashes;
        size_t   *fillTheseFieldIdxs = firstTableMapItem.fillTheseFieldIdxs;
        fetchFieldNameFastHashes = uint64_t_list_create( firstTableMapItem.numFields, fetchFieldNameFastHashesData);


        // Perform the filter
        RECORD_ID_LIST_ALL(matchedRecordIds) = eagledb_search_table_with_filters_get_ids(eagleDB, table, filter, &numMatchedRecords);
        RECORD_ID_LIST_SIZE(matchedRecordIds) = numMatchedRecords;


        // Optimize select count(*) to return as soon as filters
        if ( unlikely( hasCountStar ) )
        {
            if ( unlikely(numMatchedRecords == 0 ))
            {
                // Fill in a zero manually
                searchResult = eagle_search_result_alloc( 1, totalSelectComponents);

                EagleTableRecord_Field **newRows;

                newRows = searchResult->rows;

                EagleTableRecord_Field *firstRow;

                firstRow = newRows[0];

                char *searchResultBlock;
                uint64_t *countPtr;

                searchResultBlock = eagle_search_result_alloc_datablock( searchResult, sizeof(uint64_t) * totalSelectComponents );

                for ( size_t selectComponentIdx = 0; selectComponentIdx < totalSelectComponents; selectComponentIdx++ )
                {
                    EagleQueryComponent thisSelectComponent;

                    thisSelectComponent = EAGLE_QUERY_COMPONENT_LIST_ITEM( selectComponents, selectComponentIdx);

                    if ( thisSelectComponent.componentType != EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
                        continue;

                    EagleQueryComponent_Field_Hashed thisFieldHashed;

                    thisFieldHashed = thisSelectComponent.asFieldHashed;

                    if ( thisFieldHashed.aggregateType == EAGLE_QUERY_COMPONENT_FIELD_COUNT ||
                            thisFieldHashed.aggregateType == EAGLE_QUERY_COMPONENT_FIELD_SUM ||
                            thisFieldHashed.aggregateType == EAGLE_QUERY_COMPONENT_FIELD_AVG )
                    {
                        countPtr = & ((uint64_t*) searchResultBlock)[ selectComponentIdx];
                        *countPtr = 0;
                        firstRow[ selectComponentIdx ].ptr = countPtr;
                        firstRow[ selectComponentIdx ].ptrSize = sizeof(uint64_t);
                    }
                }

                searchResult->numRows = 1;

                eagle_tablefield_map_destroy( selectFieldMap );
                eagle_tablefield_map_destroy( filterFieldMap );

                memcpy( outFieldTypes, selectComponentFieldTypes, numSelectComponents * sizeof( EagleSchema_Field_Type) );

                return searchResult;
            }

            else if ( unlikely(numSelectComponents == 1 && groupByComponents == NULL ) )
            {
                // If we have results and only COUNT(*) is present, don't bother calling any aggregation function or anything, just throw the count in directly
                searchResult = eagle_search_result_alloc( 1, 1);

                char *searchResultBlock;
                uint64_t *countPtr;

                searchResultBlock = eagle_search_result_alloc_datablock( searchResult, sizeof(uint64_t) );

                countPtr = (uint64_t*)searchResultBlock;

                *countPtr = numMatchedRecords;

                EagleTableRecord_Field *slot = & searchResult->rows[0][0];

                slot->ptr = countPtr;
                slot->ptrSize = sizeof(uint64_t);

                record_id_t_list_free(matchedRecordIds);

                searchResult->numRows = 1;

                eagle_tablefield_map_destroy( selectFieldMap );
                eagle_tablefield_map_destroy( filterFieldMap );

                memcpy( outFieldTypes, selectComponentFieldTypes, numSelectComponents * sizeof( EagleSchema_Field_Type) );
                return searchResult;
            }

        }


        if ( unlikely(numMatchedRecords == 0 ) )
        {
            // If we have no results from id filter, drop out now.
            eagle_tablefield_map_destroy( selectFieldMap );
            eagle_tablefield_map_destroy( filterFieldMap );

            return NULL;
        }

// TODO: Old optimized single-table LIMIT form. Do we need to ressurect this? Can it be deleted?
#if 0
        if ( 0 &&  limitNumRecords > 0 && numSelectAggregates == 0 && ((uint64_t)sortByFieldsList | (uint64_t)joins | (uint64_t)groupByComponents) != 0 )
        {

            size_t numSortByFields = sortByFieldsList->numFields;
            EagleSortBy_Field *sortByFieldsData = sortByFieldsList->fields;

            size_t presortFillTheseFieldIdxs[ totalSelectComponents ];
            uint64_t presortFieldNameFastHashesData[ totalSelectComponents ];


            size_t   numPresortFieldNameFastHashes = 0;
            size_t numFetchFields = U64_LIST_SIZE(fetchFieldNameFastHashes);

            searchResult = eagle_search_result_alloc( RECORD_ID_LIST_SIZE(matchedRecordIds), totalSelectComponents + 1 );
    #if 0
            {
                uint64_t thisFastHash;

                thisFastHash = FAST_HASH_FUNC_SPTR( sortBy->sortByField.fieldName );

                bool didMatch;
                size_t matchIdx;

                matchIdx = find_uint64_in_list( thisFastHash, U64_LIST_ALL(fetchFieldNameFastHashes), numFetchFields, &didMatch);

                if ( unlikely ( ! didMatch ) )
                {
                    pt_print_stderr(3,
                        PT_STATSTR("ERROR: Sort on a field not present in SELECT is NOT SUPPORTED. Failed on: "),
                        PT_SIZED_PTR( sortByFieldsData[0].fieldName ),
                        PT_STATSTR("\n")
                    );

                    *outNumRecords = 0;
                    return NULL;

                }

                presortFieldNameFastHashesData[ numPresortFieldNameFastHashes ] = thisFastHash;
                presortFillTheseFieldIdxs[ numPresortFieldNameFastHashes ] = matchIdx;

                numPresortFieldNameFastHashes++;


            }
    #endif
            for ( int i=0; i < numSortByFields; i++ )
            {
                uint64_t thisTableNameFastHash;
                uint64_t thisFieldNameFastHash;

                thisTableNameFastHash = sortByFieldsData[i].fieldComponentHashed.tableNameFastHash;
                thisFieldNameFastHash = sortByFieldsData[i].fieldComponentHashed.fieldNameFastHash;

                bool didMatch;
                size_t matchIdx;

                matchIdx = eagle_tablefield_map_find_field_fill_idx( tableFieldMap, thisTableNameFastHash, thisFieldNameFastHash, &didMatch );

                if ( unlikely ( ! didMatch ) )
                {
                    pt_print_client_error(3,
                        PT_STATSTR("ERROR: Sort on failed to find a field. Should not happen. Occured on field: "),
                        PT_SIZED_PTR( sortByFieldsData[i].fieldComponent.fieldName ),
                        PT_STATSTR("\n")
                    );

                    *outNumRecords = 0;
                    eagle_tablefield_map_destroy( tableFieldMap );
                    return NULL;

                }

                presortFieldNameFastHashesData[ numPresortFieldNameFastHashes ] = thisFieldNameFastHash;
                presortFillTheseFieldIdxs[ numPresortFieldNameFastHashes ] = matchIdx;

                numPresortFieldNameFastHashes++;


            }

            uint64_t_list presortFieldNameFastHashes;

            presortFieldNameFastHashes = uint64_t_list_create( numPresortFieldNameFastHashes, presortFieldNameFastHashesData );

            #define SORT_ROW_RECORD_ID(_row)   ( (_row)[  totalSelectComponents ].ptrSize )

            searchResult = eagletable_load_fielddata_by_record_ids( table, matchedRecordIds, presortFieldNameFastHashes, presortFillTheseFieldIdxs, searchResult, &numMatchedRecords);

            matchedRecords = searchResult->rows;


            for ( size_t i=0; i < numMatchedRecords; i++ )
            {
                SORT_ROW_RECORD_ID(matchedRecords[i]) = RECORD_ID_LIST_ITEM( matchedRecordIds, i );
            }

            bool sortSuccess;

            sortSuccess = _eagledb_sort_rows( allTables, allTableFastHashesList, searchResult->rows, numMatchedRecords, limitNumRecords, selectComponentFieldTypes, numSelectComponents, tableFieldMap, componentAliases, sortByFieldsList, &numMatchedRecords );

            if ( sortSuccess == false )
            {
                eagle_search_result_free( searchResult );
                *outNumRecords = 0;
                eagle_tablefield_map_destroy( tableFieldMap );
                return NULL;
            }

            matchedRecords = searchResult->rows;

            //eagle_sort_table_record_fields( sortRows, numMatchedRecord, sortByIdx, *sortBy );

            RECORD_ID_LIST_SIZE( matchedRecordIds ) = numMatchedRecords;
            for ( size_t i=0; i < numMatchedRecords; i++ )
            {
                RECORD_ID_LIST_ITEM( matchedRecordIds, i ) = SORT_ROW_RECORD_ID( matchedRecords[i] );
            }

            #undef SORT_ROW_RECORD_ID

            uint64_t presortRemainingFieldNameFastHashes[ numFetchFields ];

            size_t numPresortRemainingFieldNameFastHashes = 0;

            for ( size_t i=0; i < numFetchFields; i++ )
            {
                bool foundIt;

                uint64_t thisFastHash = fetchFieldNameFastHashesData[i];

                find_uint64_in_list( thisFastHash, presortFieldNameFastHashesData, numPresortFieldNameFastHashes, &foundIt );

                if ( foundIt == true )
                {
                    continue;
                }

                presortRemainingFieldNameFastHashes[ numPresortRemainingFieldNameFastHashes ] = thisFastHash;

                fillTheseFieldIdxs[ numPresortRemainingFieldNameFastHashes ] = i;

                numPresortRemainingFieldNameFastHashes++;
            }


            if ( numPresortRemainingFieldNameFastHashes > 0 )
                searchResult = eagletable_load_fielddata_by_record_ids(table, matchedRecordIds, uint64_t_list_create(numPresortRemainingFieldNameFastHashes, presortRemainingFieldNameFastHashes),
                                     fillTheseFieldIdxs, searchResult, &numMatchedRecords
                );

            //je_free( matchedRecords );

            sortByFieldsList = NULL;
            limitNumRecords = 0;


        }
        else
#endif
        {

            //if ( numSelectAggregates > 0 && joins == NULL)

// TODO: Fix this, it's old but optimized. All aggregates should call dedicated functions rather than the fallback after-fetch method
            #if 0
            if ( 0 && isAggregateOrGroup && !joins ) // TODO: Fix this, it's so old... pre TableFieldMap, even. I tried to modernize it, and it completes now, but results are invalid
            {
                EagleQueryComponent_Field_AggregateType aggregateTypes[totalSelectComponents];
                get_time_ms( mainTimestamps[3] );

                for ( size_t i=0; i < numSelectComponents; i++ )
                {
                    EagleQueryComponent thisComponent;

                    thisComponent = EAGLE_QUERY_COMPONENT_LIST_ITEM( selectComponents, i );

                    switch(thisComponent.componentType )
                    {
                        case EAGLE_QUERY_COMPONENT_TYPE_FIELD:
                        case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:
                            aggregateTypes[i] = thisComponent.asField.aggregateType;
                            break;

                        case EAGLE_QUERY_COMPONENT_TYPE_CONSTANT:
                            aggregateTypes[i] = EAGLE_QUERY_COMPONENT_FIELD_NORMAL;
                            break;

                        case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:
                            aggregateTypes[i] = thisComponent.asCalculation.aggregateType;
                            break;
                        default:
                            pt_print_stderrln( PT_STATSTR("Unknown/unhandled componentType in single table grouping + aggregates! "), PT_UINT64( (uint64_t) thisComponent.componentType ) );
                            return NULL;
                    }

                }

                for ( size_t i = numSelectComponents; i < totalSelectComponents; i++ )
                {
                    aggregateTypes[i] = EAGLE_QUERY_COMPONENT_FIELD_NORMAL;
                }

                if ( groupByComponents == NULL )
                {

                    searchResult = eagle_search_result_alloc( 1, totalSelectComponents );

                    EagleTableFieldMap_Item mainTableMapItem;

                    mainTableMapItem = eagle_tablefield_map_get_all_for_table( selectFieldMap, allTableFastHashes[0] );

                    // TODO: this function is broken
                    searchResult = eagletable_load_aggregates_by_record_ids(table, matchedRecordIds, uint64_t_list_create(mainTableMapItem.numFields, mainTableMapItem.fieldNameFastHashes), aggregateTypes, totalSelectComponents, mainTableMapItem.fillTheseFieldIdxs, searchResult, &numMatchedRecords);

                    resultsAreAggregate = true;
                    if ( likely(numMatchedRecords > 0 ) )
                    {
                        _handle_constant_fills( searchResult, numConstantFields, constantFieldsToIdx );
                        _handle_calculation_fills( searchResult, selectFieldMap, numCalculationFields, calculationFieldsToIdx, selectComponentFieldTypes );
                    } // If num results > 0

                }
                else
                {


                    searchResult = eagle_search_result_alloc( RECORD_ID_LIST_SIZE(matchedRecordIds), totalSelectComponents);

                    EagleTableFieldMap_Item mainTableMapItem;

                    mainTableMapItem = eagle_tablefield_map_get_all_for_table( selectFieldMap, allTableFastHashes[0] );


                    searchResult = eagletable_load_aggregates_and_groups_by_record_ids( table, matchedRecordIds, uint64_t_list_create(mainTableMapItem.numFields, mainTableMapItem.fieldNameFastHashes), aggregateTypes, mainTableMapItem.fillTheseFieldIdxs, *groupByComponents, componentAliasToIdxMap, searchResult, &numMatchedRecords);
                    resultsAreAggregate = true;

                    if ( likely(numMatchedRecords > 0 ) )
                    {
                        _handle_constant_fills( searchResult, numConstantFields, constantFieldsToIdx );
                        _handle_calculation_fills( searchResult, selectFieldMap, numCalculationFields, calculationFieldsToIdx, selectComponentFieldTypes );
                    } // If num results > 0

                }

            }
            else
            {
            #endif
                searchResult = eagle_search_result_alloc( RECORD_ID_LIST_SIZE(matchedRecordIds), totalSelectComponents );
                if ( likely(numConstantFields != numSelectComponents ) )
                    searchResult = eagletable_load_fielddata_by_record_ids_strip_nulls(table, & matchedRecordIds, fetchFieldNameFastHashes, fillTheseFieldIdxs, searchResult, &numMatchedRecords);
                else
                    numMatchedRecords = RECORD_ID_LIST_SIZE(matchedRecordIds);

                if ( likely(numMatchedRecords > 0 ) )
                {
                    _handle_constant_fills( searchResult, numConstantFields, constantFieldsToIdx );
                    _handle_calculation_fills( searchResult, selectFieldMap, numCalculationFields, calculationFieldsToIdx, selectComponentFieldTypes );
                } // If num results > 0


            }
            // If we only care about a certain number of records, no sort by, just only fetch what we need
            if ( unlikely(limitNumRecords != 0 && sortByFieldsList == NULL && joins == NULL && groupByComponents == NULL && limitNumRecords < numMatchedRecords) )
            {
                RECORD_ID_LIST_SIZE(matchedRecordIds) = numMatchedRecords = limitNumRecords;
            }

            if ( numSelectAggregates == 0 && numMatchedRecords != RECORD_ID_LIST_SIZE(matchedRecordIds) )
            {
                fprintf(stderr, "WARNING! Some data went missing between search and fetch/copy! Expected %lu records but got %lu records.\n", RECORD_ID_LIST_SIZE(matchedRecordIds), numMatchedRecords);
            }
            matchedRecords = searchResult->rows;

       // } // old block from commented code

    } // end single table fetch

    get_time_ms( mainTimestamps[4] );


    ////////////////// BACK TO ALL TYPES, CHECK IF ANY STATES ARE UNRESOLVED BY OPTIMIZED FORMS ABOVE, AND APPLY THEM /////////////////////


    // Last call! Did we perform an optimized grouping or aggregation? If not, do it using the completed search result.
    if ( isAggregateOrGroup && !resultsAreAggregate )
    {

        if ( groupByComponents == NULL )
        {

            EagleSearchResult *aggregateResult;

            aggregateResult = _eagledb_calculate_multi_aggregate_results(selectComponents, storedFieldTypes, numSelectAggregates, searchResult->rows, numMatchedRecords, NULL, 0);

            if ( unlikely( ! aggregateResult ) )
            {
                goto _out_err_after_result;
            }

            numMatchedRecords = 1;

            eagle_search_result_free(searchResult);

            searchResult = aggregateResult;

        }
        else
        {
            EagleTableRecord_Field *** distinctRows;

            size_t                     numDistinct;
            size_t                    *distinctGroupSizes;

            size_t numGroupByComponents;

            uint64_t groupByFieldNameFastHash;

            EagleQueryComponent_List groupByComponentsList;

            groupByComponentsList = *groupByComponents;


            numGroupByComponents = EAGLE_QUERY_COMPONENT_LIST_SIZE( groupByComponentsList );

            uint64_t *groupByIdxsData = alloca ( sizeof(uint64_t) * numGroupByComponents );
            uint64_t_list groupByIdxs = uint64_t_list_create( numGroupByComponents, groupByIdxsData ); // todo: put this on stack
            size_t curIdxGroupByIdxs = 0;

            for( size_t groupByIdx = 0; groupByIdx < numGroupByComponents; groupByIdx++ )
            {

                EagleQueryComponent *thisComponentPtr;

                thisComponentPtr = & EAGLE_QUERY_COMPONENT_LIST_ITEM( groupByComponentsList, groupByIdx );

                uint64_t thisFieldNameFastHash;

                thisFieldNameFastHash = thisComponentPtr->asFieldHashed.fieldNameFastHash;

                size_t thisGroupByIdx;

                if ( componentAliases )

                {
                    bool foundAlias;

                    thisGroupByIdx = find_uint64_in_list( thisFieldNameFastHash, componentAliases, numSelectComponents, &foundAlias );

                    if ( foundAlias )
                    {
                        U64_LIST_ITEM( groupByIdxs, curIdxGroupByIdxs ) = thisGroupByIdx ;
                        curIdxGroupByIdxs++;
                        continue;
                    }
                }


                bool foundGroupByMatch;

                thisGroupByIdx = eagle_tablefield_map_find_field_fill_idx(
                                    selectFieldMap, thisComponentPtr->asFieldHashed.tableNameFastHash, thisFieldNameFastHash, &foundGroupByMatch );

                if ( ! foundGroupByMatch )
                {
                    pt_print_client_error("BAD: Failed to find group by item in select fields.\n");
                    goto _out_err_after_result;
                }

                U64_LIST_ITEM( groupByIdxs, curIdxGroupByIdxs ) = thisGroupByIdx;
                curIdxGroupByIdxs++;


            }

            U64_LIST_SIZE( groupByIdxs ) = curIdxGroupByIdxs;


        get_time_ms( mainTimestamps[5] );
            distinctRows = _eagledb_rows_split_into_distinct_multi( searchResult->rows, numMatchedRecords,
                                groupByIdxs,
                                &distinctGroupSizes, &numDistinct
            );
        get_time_ms( mainTimestamps[6] );

            EagleSearchResult *aggregateResult;

            aggregateResult = eagle_search_result_alloc( numDistinct, totalSelectComponents );

            for ( size_t aggregateRowIdx=0; aggregateRowIdx < numDistinct; aggregateRowIdx++ )
            {
                _eagledb_calculate_multi_aggregate_results(selectComponents, storedFieldTypes, numSelectAggregates, distinctRows[ aggregateRowIdx ], distinctGroupSizes[aggregateRowIdx], aggregateResult, aggregateRowIdx);
                je_free( distinctRows[ aggregateRowIdx ] );
            }

            numMatchedRecords = numDistinct;

            eagle_search_result_free(searchResult);

            searchResult = aggregateResult;
            matchedRecords = searchResult->rows;

            je_free( distinctRows );

        }
    }
    get_time_ms( mainTimestamps[7] );

    if ( sortByFieldsList != NULL && numMatchedRecords > 0 )
    {

        bool sortSuccess;

        sortSuccess = _eagledb_sort_rows( allTables, uint64_t_list_create(numTables, allTableFastHashes), searchResult->rows, numMatchedRecords, limitNumRecords, selectComponentFieldTypes, numSelectComponents, selectFieldMap, componentAliases, sortByFieldsList, &numMatchedRecords);

        if ( sortSuccess == false )
        {
            eagle_search_result_free( searchResult );
            eagle_tablefield_map_destroy( selectFieldMap );
            eagle_tablefield_map_destroy( filterFieldMap );
            return NULL;
        }

    }
    else if ( limitNumRecords != 0 )
    {
        // No sort, so just report the limit as the total
        numMatchedRecords = limitNumRecords < numMatchedRecords ? limitNumRecords : numMatchedRecords;
    }


    /* Test that no records changed mid-flight, and remove them from the set if we need to. */
    // TODO: Solve this, not this way. This way is too slow.
    //
    //
    // TODO: Add last_modified timestamp to records. Update will set this on all records. End of select will discard all records modified after select start time.

    record_id_t_list_free(matchedRecordIds);

    eagle_tablefield_map_destroy( selectFieldMap );
    eagle_tablefield_map_destroy( filterFieldMap );

//    *outNumRecords = numMatchedRecords;

    // re-align the numRows and numCols attributes so they can be used truthfully, no matter what black magic we did above.
    if ( searchResult )
    {
        searchResult->numRows = numMatchedRecords;
        searchResult->numCols = numSelectComponents;
    }
    get_time_ms( mainTimestamps[8] );

    #ifdef DO_SEARCH_TIMING
    pt_print_client_errorln(PT_STATSTR("Main times are: "),
            PT_STATSTR("\n\t0: "), PT_UINT64( mainTimestamps[0]), PT_STATSTR("  (start of query)"),
            PT_STATSTR("\n\t1: "), PT_UINT64( mainTimestamps[1]), PT_STATSTR("  (analyzing filters/params)"),
            PT_STATSTR("\n\t2: "), PT_UINT64( mainTimestamps[2]), PT_STATSTR("  (After join is completed)"),
            PT_STATSTR("\n\t3: "), PT_UINT64( mainTimestamps[3]), PT_STATSTR("  (single table pre-aggregate)"),
            PT_STATSTR("\n\t4: "), PT_UINT64( mainTimestamps[4]), PT_STATSTR("  (pre-aggregate)"),
            PT_STATSTR("\n\t5: "), PT_UINT64( mainTimestamps[5]), PT_STATSTR("  (before fallback grouping)"),
            PT_STATSTR("\n\t6: "), PT_UINT64( mainTimestamps[6]), PT_STATSTR("  (after fallback grouping)"),
            PT_STATSTR("\n\t7: "), PT_UINT64( mainTimestamps[7]), PT_STATSTR("  (after aggregates)"),
            PT_STATSTR("\n\t8: "), PT_UINT64( mainTimestamps[8]), PT_STATSTR("  (return to client)"),
            PT_STATSTR("\n\nTotal query time: "), PT_UINT64( mainTimestamps[8] - mainTimestamps[0] ), PT_STATSTR("ms\n")
    );
    #endif

    memcpy( outFieldTypes, selectComponentFieldTypes, numSelectComponents * sizeof( EagleSchema_Field_Type) );
    return searchResult;

_out_err_after_result:

    eagle_search_result_free(searchResult);
    eagle_tablefield_map_destroy( selectFieldMap );
    eagle_tablefield_map_destroy( filterFieldMap );
    return NULL;

}


size_t eagledb_update_table_with_filters(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list updateFieldNameFastHashes, EagleQueryComponent_List updateFieldValueComponents, EagleFilter *filter)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);

    if ( unlikely( ! table ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Cannot update. Unknown table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR("!\n")
        );
        return 0;
    }

    uint64_t thisTableNameFastHash;

    thisTableNameFastHash = HASHED_SIZED_PTR_HASH_KEY( table->tableName );


    uint32_t maxFields;

    maxFields = U64_LIST_SIZE( updateFieldNameFastHashes );

    if ( unlikely(maxFields == 0 ) )
    {
        return 0;
    }

    uint32_t numConstantFields = 0;
    uint32_t numCalculationFields = 0;
    uint32_t numFieldCopyFields = 0;

    for ( size_t i=0 ; i < EAGLE_QUERY_COMPONENT_LIST_SIZE( updateFieldValueComponents ); i++ )
    {
        EagleQueryComponent *queryComponentPtr;

        queryComponentPtr = & EAGLE_QUERY_COMPONENT_LIST_ITEM( updateFieldValueComponents, i );

        switch ( queryComponentPtr->componentType )
        {
            case EAGLE_QUERY_COMPONENT_TYPE_CONSTANT:
            case EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_HASHED: // We are the ones hashing it, so this is just for warning sake

                numConstantFields++;
                break;

            case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:

                numCalculationFields++;
                break;

            case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:

                numFieldCopyFields++;
                break;

            default:
        }
    }

    // Carve out all of our split data, so we can remove all these conditionals from the hot path in the update loop
    uint64_t constantFieldNameFastHashes[numConstantFields + 1];
    uint32_t numConstantFieldNameFastHashes = 0;

    EagleQueryComponent_Constant_Hashed constantFieldValueComponents[numConstantFields + 1];

    EagleQueryComponent_Calculation calculationFieldValueComponents[numCalculationFields + 1];

    uint64_t calculationFieldNameFastHashes[numCalculationFields + 1];
    uint32_t   numCalculationFieldNameFastHashes = 0;
    EagleSchema_Field_Type calculationLeftFieldTypes[ numCalculationFields + 1 ];

    PRNCompiledExpression *compiledCalculations[numCalculationFields + 1];

    uint64_t fieldCopyFieldNameFastHashes[numFieldCopyFields + 1];
    uint32_t   numFieldCopyFieldNameFastHashes = 0;

    uint64_t copySourceFieldNameFastHashes[numFieldCopyFields + 1];

    bool failed = false;

    size_t numRecordsUpdated;

    numRecordsUpdated = 0; // Set it here so the error path can just jump to the end

    for ( uint32_t componentNum=0; componentNum < maxFields; componentNum++ )
    {
        uint64_t thisComponentFieldNameFastHash;
        EagleQueryComponent *componentPtr;

        thisComponentFieldNameFastHash = U64_LIST_ITEM(updateFieldNameFastHashes, componentNum );

        componentPtr = & EAGLE_QUERY_COMPONENT_LIST_ITEM( updateFieldValueComponents, componentNum );

        switch ( componentPtr->componentType )
        {
            case EAGLE_QUERY_COMPONENT_TYPE_CONSTANT:

                constantFieldNameFastHashes[ numConstantFieldNameFastHashes ] = thisComponentFieldNameFastHash;

                constantFieldValueComponents[ numConstantFieldNameFastHashes ] = eagle_query_component_constant_hashed_create_and_hash(componentPtr->asConstant.data).asConstantHashed;

                numConstantFieldNameFastHashes++;

                break;

            case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:

                EagleQueryComponent_Calculation calcComponent;

                calcComponent = componentPtr->asCalculation;

                PRNCompiledExpression *compiledExpression;

                // TODO: The UPDATE path needs to be updated to handle multiple types, and then cast the returned value to the field type of that field, unless bytes then just do whatever, be a cool guy.
                EagleSchema_Field_Type minimumCompiledType;

                // Default to signed
                minimumCompiledType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;

                // Promote if any referenced field is a double
                for ( uint32_t i=0; i < calcComponent.numReferencedFields; i++ )
                {
                    if ( calcComponent.referencedFieldTypes[i] == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                    {
                        minimumCompiledType = EAGLE_SCHEMA_FIELD_TYPE_FLOAT;
                        break;
                    }
                }

                compiledExpression = prn_compile_expression( calcComponent.calcStr, calcComponent.referencedFieldSpans, calcComponent.numReferencedFields, minimumCompiledType );

                if ( unlikely( ! compiledExpression ) )
                {
                    pt_print_client_error( PT_STATSTR("Failed to compiled calculation expression: \""), PT_SIZED_PTR( calcComponent.calcStr ), PT_STATSTR("\"\n"));
                    goto __cleanup_and_return;
                }

                EagleSchema_Field_Type leftFieldType;

                leftFieldType = eagletable_schema_get_field_type( table, thisComponentFieldNameFastHash );

                calculationFieldNameFastHashes[ numCalculationFieldNameFastHashes] = thisComponentFieldNameFastHash;
                calculationFieldValueComponents[ numCalculationFieldNameFastHashes ] = calcComponent;
                calculationLeftFieldTypes [ numCalculationFieldNameFastHashes ] = leftFieldType;

                compiledCalculations[ numCalculationFieldNameFastHashes ] = compiledExpression;

                numCalculationFieldNameFastHashes++;

                break;

            case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:

                EagleQueryComponent_Field_Hashed *hashedFieldPtr;

                hashedFieldPtr = & componentPtr->asFieldHashed;

                if ( unlikely( hashedFieldPtr->useTableFastHash != thisTableNameFastHash ) )
                {
                    pt_print_client_error( PT_STATSTR("Tried to update a field on table \""), PT_SIZED_PTR( hashedFieldPtr->tableName ),
                                            PT_STATSTR("\" which is different than the UPDATE table, named: \""),
                                            PT_SIZED_PTR ( HASHED_SIZED_PTR_AS_SIZED_PTR( table->tableName) ),
                                            PT_STATSTR("\".\n")
                    );
                    goto __cleanup_and_return;
                }

                fieldCopyFieldNameFastHashes[ numFieldCopyFieldNameFastHashes ] = thisComponentFieldNameFastHash;
                copySourceFieldNameFastHashes[ numFieldCopyFieldNameFastHashes ] = hashedFieldPtr->fieldNameFastHash;

                numFieldCopyFieldNameFastHashes++;

                break;

            default:

                pt_print_client_error( PT_STATSTR("Unsupported query component type during UPDATE: "), PT_UINT64( (uint64_t)componentPtr->componentType ) );
                goto __cleanup_and_return;
                break;

        } // end switch

    } // end loop overy query params


    record_id_t_list matchedRecordIds;
    size_t numMatchedRecordIds;

    RECORD_ID_LIST_ALL(matchedRecordIds) = eagledb_search_table_with_filters_get_ids(eagleDB, table, filter, &numMatchedRecordIds);

    if ( unlikely(numMatchedRecordIds == 0 ) )
    {
        goto __cleanup_and_return;
//        return 0;
    }

    RECORD_ID_LIST_SIZE(matchedRecordIds) = numMatchedRecordIds;

    // TODO: Call the new update function.

    EagleTable_UpdateInfo updateInfo = {
            .allLeftFieldNameFastHashes        = updateFieldNameFastHashes,

            .constantFieldNameFastHashes       = constantFieldNameFastHashes,
            .numConstantFieldNameFastHashes    = numConstantFieldNameFastHashes,
            .constantFieldValueComponents               = constantFieldValueComponents,

            .calculationFieldNameFastHashes    = calculationFieldNameFastHashes,
            .numCalculationFieldNameFastHashes = numCalculationFieldNameFastHashes,
            .calculationFieldValueComponents   = calculationFieldValueComponents,
            .calculationLeftFieldTypes         = calculationLeftFieldTypes,
            .compiledCalculations              = compiledCalculations,

            .fieldCopyFieldNameFastHashes      = fieldCopyFieldNameFastHashes,
            .numFieldCopyFieldNameFastHashes   = numFieldCopyFieldNameFastHashes,
            .copySourceFieldNameFastHashes     = copySourceFieldNameFastHashes
    };


    numRecordsUpdated = eagletable_update_records_by_ids(table, matchedRecordIds, & updateInfo);

    record_id_t_list_free(matchedRecordIds);

__cleanup_and_return:

    // Cleanup anything we allocated. No need for the ids, no path where they are allocated and we have to jump to fail
    for ( size_t oldCompiledExpressionIdx=0; oldCompiledExpressionIdx < numCalculationFieldNameFastHashes; oldCompiledExpressionIdx++ )
    {
        je_free( compiledCalculations[ oldCompiledExpressionIdx ] );
    }

    return numRecordsUpdated;

}

#if 0
size_t eagledb_update_table_with_filters__old_batched(EagleDB *eagleDB, sized_ptr_t tableName, uint64_t_list updateFieldNameFastHashes, sized_ptr_t_list updateFieldValues, EagleFilter *filter)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);

    if ( unlikely( ! table ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Cannot update. Unknown table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR("!\n")
        );
        return 0;
    }

    record_id_t_list matchedRecordIds;
    size_t numMatchedRecordIds;

    RECORD_ID_LIST_ALL(matchedRecordIds) = eagledb_search_table_with_filters_get_ids(eagleDB, table, filter, &numMatchedRecordIds);

    if ( unlikely(numMatchedRecordIds == 0 ) )
    {
        return 0;
    }

    RECORD_ID_LIST_SIZE(matchedRecordIds) = numMatchedRecordIds;

    size_t numRecordsUpdated;

    numRecordsUpdated = eagletable_update_records_by_ids(table, matchedRecordIds, updateFieldNameFastHashes, updateFieldValues);

    record_id_t_list_free(matchedRecordIds);


    return numRecordsUpdated;
}
#endif

size_t eagledb_delete_from_table_with_filters(EagleDB *eagleDB, sized_ptr_t tableName, EagleFilter *filter)
{
    EagleTable *table;

    table = eagledb_get_table_by_name(eagleDB, tableName);

    if ( unlikely( ! table ) )
    {
        pt_print_client_error(
            PT_STATSTR("FATAL: Cannot delete. Unknown table: "),
            PT_SIZED_PTR(tableName),
            PT_STATSTR("!\n")
        );
        return 0;
    }

    record_id_t_list matchedRecordIds;
    size_t numMatchedRecordIds;

    RECORD_ID_LIST_ALL(matchedRecordIds) = eagledb_search_table_with_filters_get_ids(eagleDB, table, filter, &numMatchedRecordIds);

    if ( unlikely(numMatchedRecordIds == 0 ) )
    {
        return 0;
    }

    RECORD_ID_LIST_SIZE(matchedRecordIds) = numMatchedRecordIds;

    size_t numRecordsDeleted;

    numRecordsDeleted = eagletable_delete_records_by_ids(table, matchedRecordIds);

    record_id_t_list_free(matchedRecordIds);

    if ( numRecordsDeleted != numMatchedRecordIds )
    {
        fprintf(stderr, "WARNING: Requested delete of %lu records, but deleted %lu instead!\n", numMatchedRecordIds, numRecordsDeleted);
    }

    return numRecordsDeleted;
}


EagleSchema_Field_Type eagledb_schema_get_field_type(EagleDB *eagleDB, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, bool *outFoundTable)
{
    EagleSchema_Field_Type fieldType = EAGLE_SCHEMA_FIELD_TYPE_BYTES;

    EagleTable *table;

    table = eagledb_get_table_by_fasthash( eagleDB, tableNameFastHash );

    if ( unlikely(!table) )
    {
        *outFoundTable = false;
        return EAGLE_SCHEMA_FIELD_TYPE_BYTES;
    }

    *outFoundTable = true;

    return eagletable_schema_get_field_type( table, fieldNameFastHash );

}

bool eagledb_schema_get_field_types(EagleDB *eagleDB, EagleQueryComponent_List queryComponents, EagleSchema_Field_Type *outFieldTypes)
{
    size_t numComponents;

    numComponents = EAGLE_QUERY_COMPONENT_LIST_SIZE(queryComponents);

    EagleSchema_Field_Map *schemaFieldMaps[numComponents];
    size_t numTables = 0;

    uint64_t allTableHashes[numComponents];

    for ( size_t i=0; i < numComponents; i++ )
    {
        EagleQueryComponent thisComponent;

        thisComponent = EAGLE_QUERY_COMPONENT_LIST_ITEM( queryComponents, i );

        uint64_t thisTableNameHash;
        uint64_t thisFieldNameHash;
        uint64_t useTableFastHash;

        switch( thisComponent.componentType )
        {
            case EAGLE_QUERY_COMPONENT_TYPE_FIELD:
                thisTableNameHash = FAST_HASH_FUNC_SPTR( thisComponent.asField.tableName );
                thisFieldNameHash = FAST_HASH_FUNC_SPTR( thisComponent.asField.fieldName );
                useTableFastHash = thisTableNameHash;
                break;

            case EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED:
                thisTableNameHash = thisComponent.asFieldHashed.tableNameFastHash;
                thisFieldNameHash = thisComponent.asFieldHashed.fieldNameFastHash;
                useTableFastHash      = thisComponent.asFieldHashed.useTableFastHash;
                break;

            case EAGLE_QUERY_COMPONENT_TYPE_CONSTANT:
                outFieldTypes[i] = thisComponent.asConstant.dataType;
                continue;
                break;

            case EAGLE_QUERY_COMPONENT_TYPE_CALCULATION:
                // TODO: Calculations could have different types. For now, just assume all is signed int. Address when we add FLOAT
                outFieldTypes[i] = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED;
                continue;
                break;

            default:
                pt_print_client_error(PT_STATSTR("Query ERROR: Unknown component type passed to get_field_types, must be either FIELD or FIELD_HASHED!\n"));
                return false;
        }


        size_t existingTableNameHashIdx;
        bool   didFindExistingTable = false;

        existingTableNameHashIdx = find_uint64_in_list( useTableFastHash, allTableHashes, numTables, &didFindExistingTable );

        if ( ! didFindExistingTable )
        {
            EagleTable *table;

            table = eagledb_get_table_by_fasthash( eagleDB, useTableFastHash );

            if ( unlikely( ! table ) )
            {
                pt_print_client_errorln(PT_STATSTR("Did not match table on " ), PT_UINT64(useTableFastHash) );
                return false;
            }

            existingTableNameHashIdx = numTables;

            allTableHashes[numTables] = useTableFastHash;
            schemaFieldMaps[numTables++] = table->schemaFieldMap;
        }

        bool didFindMatch;
        EagleSchema_Field_Type matchedFieldType;

        matchedFieldType = eagleschema_fieldmap_determine_type( schemaFieldMaps[ existingTableNameHashIdx ], thisFieldNameHash, &didFindMatch );

        if ( didFindMatch )
            outFieldTypes[i] = matchedFieldType;

    }

    return true;
}

bool eagledb_schema_add_field_type_on_table(EagleDB *eagleDB, EagleQueryComponent fieldComponent, EagleSchema_Field_Type fieldType )
{
    EagleTable *table = NULL;

    uint64_t tableNameFastHash;
    uint64_t fieldNameFastHash;


    if ( likely(fieldComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD ) )
    {
        tableNameFastHash = FAST_HASH_FUNC_SPTR( fieldComponent.asField.tableName );
        fieldNameFastHash = FAST_HASH_FUNC_SPTR( fieldComponent.asField.fieldName );
    }
    else if ( fieldComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        tableNameFastHash = fieldComponent.asFieldHashed.tableNameFastHash;
        fieldNameFastHash = fieldComponent.asFieldHashed.fieldNameFastHash;
    }
    else
    {
        // server-side
        pt_print_stderr(
            PT_STATSTR("Error: Unsupported component type in add_field_type_on_table: "),
            PT_UINT64( fieldComponent.componentType ),
            PT_STATSTR(" ! Must be FIELD or FIELD_HASHED\n")
        );

        return false;
    }

    table = eagledb_get_table_by_fasthash ( eagleDB, tableNameFastHash );

    if ( unlikely( !table ) )
    {
        pt_print_client_error(PT_STATSTR("Error: Tried to add a FIELD TYPE to a table that does not exist! Use CREATE TABLE!\n"));
        return false;
    }

    return eagletable_schema_add_field_type( table, fieldNameFastHash, fieldType );

}

bool eagledb_schema_set_field_type_on_table(EagleDB *eagleDB, EagleQueryComponent fieldComponent, EagleSchema_Field_Type fieldType )
{
    EagleTable *table = NULL;

    uint64_t tableNameFastHash;
    uint64_t fieldNameFastHash;


    if ( likely(fieldComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD ) )
    {
        tableNameFastHash = FAST_HASH_FUNC_SPTR( fieldComponent.asField.tableName );
        fieldNameFastHash = FAST_HASH_FUNC_SPTR( fieldComponent.asField.fieldName );
    }
    else if ( fieldComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        tableNameFastHash = fieldComponent.asFieldHashed.tableNameFastHash;
        fieldNameFastHash = fieldComponent.asFieldHashed.fieldNameFastHash;
    }
    else
    {
        pt_print_stderr(
            PT_STATSTR("Error: Unsupported component type in set_field_type_on_table: "),
            PT_UINT64( fieldComponent.componentType ),
            PT_STATSTR(" ! Must be FIELD or FIELD_HASHED\n")
        );

        return false;
    }

    table = eagledb_get_table_by_fasthash ( eagleDB, tableNameFastHash );

    if ( unlikely( !table ) )
    {
        pt_print_client_error(PT_STATSTR("Error: Tried to set a FIELD TYPE on a table that does not exist! Use CREATE TABLE!\n"));
        return false;
    }

    return eagletable_schema_set_field_type( table, fieldNameFastHash, fieldType );

}

bool eagledb_schema_remove_field_type_on_table(EagleDB *eagleDB, EagleQueryComponent fieldComponent )
{
    EagleTable *table = NULL;

    uint64_t tableNameFastHash;
    uint64_t fieldNameFastHash;


    if ( likely(fieldComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD ) )
    {
        tableNameFastHash = FAST_HASH_FUNC_SPTR( fieldComponent.asField.tableName );
        fieldNameFastHash = FAST_HASH_FUNC_SPTR( fieldComponent.asField.fieldName );
    }
    else if ( fieldComponent.componentType == EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED )
    {
        tableNameFastHash = fieldComponent.asFieldHashed.tableNameFastHash;
        fieldNameFastHash = fieldComponent.asFieldHashed.fieldNameFastHash;
    }
    else
    {
        pt_print_stderr(
            PT_STATSTR("Error: Unsupported component type in remove_field_type_on_table: "),
            PT_UINT64( fieldComponent.componentType ),
            PT_STATSTR(" ! Must be FIELD or FIELD_HASHED\n")
        );

        return false;
    }

    table = eagledb_get_table_by_fasthash ( eagleDB, tableNameFastHash );

    if ( unlikely( !table ) )
    {
        pt_print_client_error(PT_STATSTR("Error: Tried to remove a FIELD TYPE on a table that does not exist! Use CREATE TABLE!\n"));
        return false;
    }

    return eagletable_schema_remove_field_type( table, fieldNameFastHash );

}

// vim: set ts=4 sw=4 st=4 expandtab :
