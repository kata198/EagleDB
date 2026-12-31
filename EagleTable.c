/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleTable.c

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

    EagleTable - The "middle layer" in the records -> table -> db -> client set of layers.

        Handles all tasks relating to a table, including indexes, and operations against a single table.

        Called by EagleDB and EagleFilterJoin extensively, and others.

    Everything here is very optimized, but some parts are old. How indexes are stored may need refactor, it's still one of the original implementations.

    EagleTable's support concurrent access, deletes, and updates of all records. It will resolve the issues to the best of its ability, and provide truth according to time of query.

        There are no row-locks or dependency conflicts or cycles like in other databases.
        If you try to perform several concurrent updates on the same object at the exact same time, they will merge their differences and every active select will see an atomic state of the record fields.

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "jemalloc_or_slow.h"

#include "eagle_opt.h"

#include "eagle_hash.h"
#include "EagleDump.h"

#include "EagleSet.h"
#include "EagleRBTree.h"

#include "HashMap.h"
#include "ChainMap.h"

#include "EagleTable.h"
#include "EagleSearchResult.h"
#include "EagleGenerator.h"

#include "EagleGlobal.h"

#include "EagleSchema.h"

#include "EagleQueryComponent.h"

#include "EaglePrint.h"

#include "MultiHashMap.h"

#define EAGLETABLE_RECORDS_MAP_TO_NUM_RECORDS_RATIO 1.25

// forward declarations
EagleDumpItem   *eagletable_generators_dump( EagleTable_Generators generators );
EagleTable_Generators    eagletable_generators_load( EagleDumpItem *generatorsDump );
void eagletable_record_destroy_itemsonly(EagleTableRecord *record);
size_t find_uint64_in_list2(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind);


uint32_t find_uint64_in_smallist2(uint64_t needle, uint64_t *haystack, uint32_t numItems, bool *outDidFind);


static EagleTable_Locks eagletable_locks_create(void)
{
    EagleTable_Locks locks;

    pthread_mutex_init( & locks.idMutex, NULL);

    return locks;
}

static void eagletable_locks_destroy(EagleTable_Locks *locks)
{
    pthread_mutex_destroy(& locks->idMutex);
}


EagleTable *eagletable_create(sized_ptr_t tableName, sized_ptr_t_list indexedFields, EagleTableIndex_Type *indexTypes, EagleSchema_Field_Collection *schemaFieldCollection)
{
    EagleTable *ret;


    // We could allocate this all in the same block, but I don't think it needs to be optimized, we don't reference table much
    ret = je_malloc(sizeof(EagleTable));


    ret->locks = eagletable_locks_create();
    ret->delayedFreeQueue = NULL;

    ret->nextInternalId = 1; // Default 1

    size_t tableNameSize = SIZED_PTR_SIZE(tableName);

    SIZED_PTR_SIZE(ret->tableName) = tableNameSize;
    SIZED_PTR(ret->tableName) = je_malloc( tableNameSize );

    //ret->tableName = tableName;
    memcpy(SIZED_PTR_AS(ret->tableName, char*), SIZED_PTR_AS(tableName, char*), tableNameSize);

    HASHED_SIZED_PTR_HASH_KEY(ret->tableName) = FAST_HASH_FUNC_SPTR( tableName );


    ret->indexes = NULL;

    size_t numIndexedFields;

    numIndexedFields = SIZED_PTR_LIST_SIZE(indexedFields);

    if ( numIndexedFields == 0 )
    {
        ret->indexes = NULL;
    }
    else
    {
        EagleTableIndex *prevIndex = NULL;


        for(int i=0; i < numIndexedFields; i++)
        {
            EagleTableIndex *fieldIndex = eagletable_index_create_by_name(indexTypes[i], SIZED_PTR_LIST_ITEM(indexedFields, i));
            if ( i > 0 )
            {
                prevIndex->next = fieldIndex;
            }
            else
            {
                ret->indexes = fieldIndex;
            }
            prevIndex = fieldIndex;

        }
    }


    ret->records = hashmap_create(RECORDS_MAP_SIZE);

    ret->recordsInfo = eagletable_recordsinfo_create(RECORDS_MAP_SIZE);

    ret->numIndexes = numIndexedFields;

    ret->generators.seqGenerator = NULL;
    ret->generators.uuidGenerator = NULL;


    EagleSchema_Field_Map *schemaFieldMap;

    schemaFieldMap = ret->schemaFieldMap = eagleschema_fieldmap_create();

    // Set initial schema, if provided
    if ( schemaFieldCollection != NULL )
    {
        size_t numSchemaFields;

        numSchemaFields = schemaFieldCollection->numItems;


        for ( size_t i=0; i < numSchemaFields; i++ )
        {
            EagleSchema_Field_Collection_Item thisItem;

            uint64_t thisItemFieldNameFastHash;

            thisItem = schemaFieldCollection->items[i];

            thisItemFieldNameFastHash = FAST_HASH_FUNC_SPTR( thisItem.fieldName );


            eagleschema_fieldmap_set( schemaFieldMap, thisItemFieldNameFastHash, thisItem.fieldType );
        }
    }


    return ret;
}

void eagletable_destroy(EagleTable *table)
{
    if ( table->indexes != NULL )
    {
        EagleTableIndex *curIndex = NULL;
        EagleTableIndex *nextIndex = table->indexes;

        do
        {
            curIndex = nextIndex;
            nextIndex = curIndex->next;

            eagletable_index_destroy(curIndex);
        } while ( nextIndex != NULL );

    }

    je_free( HASHED_SIZED_PTR(table->tableName) );

    eagletable_locks_destroy( & table->locks );

    HashItem **allRecordItems;
    size_t numRecordItems;


    // Free all records
    allRecordItems = hashmap_get_all_items(table->records, &numRecordItems);

    for ( size_t i=0; i < numRecordItems; i++ )
    {
        EagleTableRecord *recordPtr = (EagleTableRecord*)allRecordItems[i]->data;

        eagletable_record_destroy_itemsonly( recordPtr );

//        hashed_sized_ptr_t_list_free_and_data(recordPtr->fields);
    }


    je_free(allRecordItems);

    hashmap_destroy(table->records);

    eagletable_recordsinfo_destroy(table->recordsInfo);

    if ( table->generators.seqGenerator )
        je_free ( table->generators.seqGenerator );

    if ( table->generators.uuidGenerator )
        je_free ( table->generators.uuidGenerator );

    eagleschema_fieldmap_destroy(table->schemaFieldMap );

    je_free(table);
}

void eagletable_destroy_from_dfq(void *tablePtr)
{
    eagletable_destroy( (EagleTable*)tablePtr );
}

EagleDumpItem *eagletable_dump(EagleTable *eagleTable)
{
    size_t tableNameSize = HASHED_SIZED_PTR_SIZE(eagleTable->tableName);
    size_t tableNameSizeAligned = align_size64(tableNameSize);

    size_t numIndexes = 0;
    size_t totalIndexDumpSize = 0;
    size_t *indexDumpSizes = NULL;

    EagleDumpItem **indexDumps = NULL;

    EagleDumpItem *generatorDump;
    size_t         generatorDumpSize;


    EagleDumpItem *schemaDump;
    size_t         schemaDumpSize;


    EagleTableIndex *curIndex = eagleTable->indexes;

    if ( likely(curIndex != NULL ) )
    {
        numIndexes = 1;
        while ( (curIndex = curIndex->next) != NULL )
            numIndexes += 1;

        indexDumps = je_malloc( sizeof(EagleDumpItem *) * numIndexes);

        indexDumpSizes = je_malloc( sizeof(size_t) * numIndexes);

        curIndex = eagleTable->indexes;

        for(size_t i=0; i < numIndexes; i++)
        {
            indexDumps[i] = eagletable_index_dump(curIndex);
            indexDumpSizes[i] = indexDumps[i]->numBytes;
            totalIndexDumpSize += EAGLEDUMP_OFFSET_BYTES + indexDumps[i]->numBytes;

            curIndex = curIndex->next;
        }
    }

    HashItem **recordItems;
    size_t numRecords;
    EagleDumpItem **recordDumps = NULL;

    // TODO: Need to refactor some stuff to make this key and value hash extraction cleaner
    //  NOTE: For now, maybe these should be on heap, maybe on stack? On heap to save memory for now, maybe more performant on stack
    Multi64Hashes **recordKeyHashes = NULL;
    Multi64Hashes **recordDataHashes = NULL;
    size_t allRecordDumpSize = 0;

    recordItems = hashmap_get_all_items( eagleTable->records, &numRecords );

    if ( likely(numRecords > 0 ) )
    {
        recordDumps = je_malloc( sizeof(EagleDumpItem *) * numRecords );
        recordKeyHashes = je_malloc( sizeof(Multi64Hashes *) * numRecords);

        for ( size_t i=0; i < numRecords; i++ )
        {
            HashItem *thisRecordItem = recordItems[i];
            recordKeyHashes[i] = &thisRecordItem->keyHashes;

            recordDumps[i] = eagletable_record_dump( (EagleTableRecord*)thisRecordItem->data );
            allRecordDumpSize += recordDumps[i]->numBytes;
        }
    }

    generatorDump = eagletable_generators_dump( eagleTable->generators );
    generatorDumpSize = EAGLEDUMP_OFFSET_BYTES + generatorDump->numBytes;

    schemaDump = eagleschema_fieldmap_dump ( eagleTable->schemaFieldMap );
    schemaDumpSize = EAGLEDUMP_OFFSET_BYTES + schemaDump->numBytes;


    size_t dumpSize = sizeof(uint64_t) + // internal id
        sizeof(size_t) + // tableNameSize
        tableNameSizeAligned + // tableName char*
        schemaDumpSize    + // schema dump
        generatorDumpSize + // generator dump
        sizeof(size_t) + // numIndexes
        totalIndexDumpSize + // indexes
        sizeof(size_t) + // numRecords
        sizeof(Multi64Hashes) * numRecords + // key hashes
        sizeof(size_t) * numRecords + // record dump sizes
        allRecordDumpSize // records
    ;

    EagleDumpItem *eagleTableDump;

    eagleTableDump = je_malloc(dumpSize + EAGLEDUMP_OFFSET_BYTES);

    // Copy internal nextInternalId and tableNameSize
    char *eagleTableDumpBytesPtr = eagleTableDump->bytes;

    // nextInternalId
    memcpy(eagleTableDumpBytesPtr, &eagleTable->nextInternalId, sizeof(uint64_t));
    eagleTableDumpBytesPtr += sizeof(uint64_t);

    // tableNameSize
    memcpy(eagleTableDumpBytesPtr, &HASHED_SIZED_PTR_SIZE(eagleTable->tableName), sizeof(size_t));
    eagleTableDumpBytesPtr += sizeof(size_t);

    // table name
    memcpy(eagleTableDumpBytesPtr, HASHED_SIZED_PTR_AS(eagleTable->tableName, char*), tableNameSize);
    eagleTableDumpBytesPtr += tableNameSize;

    align_pad_data64_with_alignment( &eagleTableDumpBytesPtr, tableNameSize, tableNameSizeAligned );

    // schema dump
    memcpy(eagleTableDumpBytesPtr, schemaDump, schemaDumpSize );
    eagleTableDumpBytesPtr += schemaDumpSize;

    je_free(schemaDump);

//#if 0
    // generator dump
    memcpy(eagleTableDumpBytesPtr, generatorDump, generatorDumpSize);
    eagleTableDumpBytesPtr += generatorDumpSize;

    je_free(generatorDump);
    // num indexes
    memcpy(eagleTableDumpBytesPtr, &numIndexes, sizeof(size_t));
    eagleTableDumpBytesPtr += sizeof(size_t);

    // If we have indexes, write them
    if ( likely( numIndexes > 0 ) )
    {
        for ( size_t indexNum=0; indexNum < numIndexes; indexNum++)
        {
            EagleDumpItem *thisIndexDump = indexDumps[indexNum];
            size_t thisIndexDumpSize = indexDumpSizes[indexNum];

            // Index dump size
            memcpy(eagleTableDumpBytesPtr, &thisIndexDumpSize, sizeof(size_t));
            eagleTableDumpBytesPtr += sizeof(size_t);

            // index dump bytes
            memcpy(eagleTableDumpBytesPtr, thisIndexDump->bytes, thisIndexDumpSize);
            eagleTableDumpBytesPtr += thisIndexDumpSize;

            je_free(thisIndexDump);
        }

        je_free(indexDumps);
    }

    // num records
    memcpy(eagleTableDumpBytesPtr, &numRecords, sizeof(size_t));
    eagleTableDumpBytesPtr += sizeof(size_t);

    // If we have records, dump them.
    if ( likely( numRecords > 0 ) )
    {
        for ( size_t recordNum=0; recordNum < numRecords; recordNum++ )
        {
            EagleDumpItem *thisRecordDump = recordDumps[recordNum];
            size_t thisRecordDumpSize = thisRecordDump->numBytes;

            // record key hashes
            memcpy(eagleTableDumpBytesPtr, recordKeyHashes[recordNum], sizeof(Multi64Hashes));
            eagleTableDumpBytesPtr += sizeof(Multi64Hashes);

            // record dump size
            memcpy(eagleTableDumpBytesPtr, &thisRecordDumpSize, sizeof(size_t));
            eagleTableDumpBytesPtr += sizeof(size_t);

            // record dump bytes
            memcpy(eagleTableDumpBytesPtr, thisRecordDump->bytes, thisRecordDumpSize);
            eagleTableDumpBytesPtr += thisRecordDumpSize;

            je_free(thisRecordDump);
        }

        je_free(recordDumps);
        je_free(recordKeyHashes);
        je_free(recordDataHashes);
    }

    je_free(recordItems);

    if ( indexDumpSizes )
        je_free(indexDumpSizes);

    size_t diffBytes;

    diffBytes = eagleTableDumpBytesPtr - eagleTableDump->bytes;
    if ( diffBytes != dumpSize )
    {
        pt_print_stderr(PT_STATSTR("Size mismatch in EagleTable dump! Expected "),
            PT_UINT64( dumpSize ),
            PT_STATSTR(" bytes, but got "),
            PT_UINT64( diffBytes ),
            PT_STATSTR( " bytes!\n")
        );
    }
//#endif

    eagleTableDump->numBytes =  eagleTableDumpBytesPtr - eagleTableDump->bytes;

    return eagleTableDump;
}


EagleTable *eagletable_load(EagleDumpItem *eagleTableDump)
{
    //size_t eagleTableDumpSize = eagleTableDump->numBytes;
    char *eagleTableDumpBytesPtr = eagleTableDump->bytes;

    EagleTable *eagleTable = je_malloc(sizeof(EagleTable));

    eagleTable->indexes = NULL;
    eagleTable->records = NULL;

    eagleTable->delayedFreeQueue = NULL;

    eagleTable->locks = eagletable_locks_create();

    size_t tableNameSize;

    // nextInternalId
    memcpy(&eagleTable->nextInternalId, eagleTableDumpBytesPtr, sizeof(uint64_t));
    eagleTableDumpBytesPtr += sizeof(uint64_t);

    // tableNameSize
    memcpy( & HASHED_SIZED_PTR_SIZE(eagleTable->tableName), eagleTableDumpBytesPtr, sizeof(size_t) );
    eagleTableDumpBytesPtr += sizeof(size_t);

    tableNameSize = HASHED_SIZED_PTR_SIZE(eagleTable->tableName);

    // tableName
    HASHED_SIZED_PTR(eagleTable->tableName) = je_malloc( tableNameSize );
    memcpy(HASHED_SIZED_PTR(eagleTable->tableName), eagleTableDumpBytesPtr, tableNameSize);
    eagleTableDumpBytesPtr += align_size64(tableNameSize);

    HASHED_SIZED_PTR_HASH_KEY(eagleTable->tableName) = FAST_HASH_FUNC( HASHED_SIZED_PTR(eagleTable->tableName), tableNameSize );

    // schema dump
    EagleDumpItem *schemaDump;

    schemaDump = (EagleDumpItem *) eagleTableDumpBytesPtr;
    eagleTableDumpBytesPtr += EAGLEDUMP_OFFSET_BYTES + schemaDump->numBytes;

    eagleTable->schemaFieldMap = eagleschema_fieldmap_load( schemaDump );

    // Generator dump
    EagleDumpItem *generatorDump;

    generatorDump = (EagleDumpItem *) eagleTableDumpBytesPtr;

    eagleTable->generators = eagletable_generators_load( generatorDump );

    eagleTableDumpBytesPtr += EAGLEDUMP_OFFSET_BYTES + generatorDump->numBytes;


    // num indexes
    size_t numIndexes;
    memcpy(&numIndexes, eagleTableDumpBytesPtr, sizeof(size_t));
    eagleTableDumpBytesPtr += sizeof(size_t);

    eagleTable->numIndexes = numIndexes;

    EagleTableIndex *tailIndex = NULL;

    if ( likely(numIndexes > 0 ) )
    {
        for ( size_t indexNum=0; indexNum < numIndexes; indexNum++)
        {
            EagleTableIndex *thisIndex;
            EagleDumpItem *thisIndexDump;

            thisIndexDump = (EagleDumpItem*)eagleTableDumpBytesPtr;

            eagleTableDumpBytesPtr += EAGLEDUMP_OFFSET_BYTES + thisIndexDump->numBytes;

            thisIndex = eagletable_index_load(thisIndexDump);
            thisIndex->next = NULL;

            if ( tailIndex == NULL )
            {
                eagleTable->indexes = thisIndex;
            }
            else
            {
                tailIndex->next = thisIndex;
            }
            tailIndex = thisIndex;

        }

    }

    size_t numRecords;

    // num records
    memcpy(&numRecords, eagleTableDumpBytesPtr, sizeof(size_t));
    eagleTableDumpBytesPtr += sizeof(size_t);

    // TODO: Expand the records map size depending on number of records


    size_t calculatedRecordMapSize = 0;
    size_t calculatedRecordIdsSize;

    if ( numRecords > 0 )
    {
        size_t pow2NumRecords = 1;
        while ( pow2NumRecords < numRecords)
            pow2NumRecords <<= 1;

        calculatedRecordMapSize = pow2NumRecords;
        calculatedRecordIdsSize = pow2NumRecords * 1.2; // Give a 20% initial growth buffer, TODO: Make this tunable
    }
    else
    {
        // TODO: Sharing a default here, should be its own thing
        calculatedRecordIdsSize = RECORDS_MAP_SIZE;
    }

    eagleTable->records = hashmap_create(calculatedRecordMapSize > RECORDS_MAP_SIZE ? calculatedRecordMapSize : RECORDS_MAP_SIZE);

    record_id_t *recordIds;

//    printf("Calculated record ids size is: %lu\n", calculatedRecordIdsSize);
//    fflush(stdout);
    if ( calculatedRecordIdsSize < RECORDS_MAP_SIZE )
        calculatedRecordIdsSize = RECORDS_MAP_SIZE;
    eagleTable->recordsInfo = eagletable_recordsinfo_create(calculatedRecordIdsSize);

    recordIds = eagleTable->recordsInfo->recordIds;


    size_t recordNum = 0;

    // TODO: Need to tune this. Right now, this will use a lot of memory, but be really fast on inserts and searches
    for ( recordNum=0; recordNum < numRecords; recordNum++ )
    {
        EagleTableRecord thisRecord;
        EagleDumpItem *thisRecordDump;

        uint64_t thisRecordId;

        Multi64Hashes thisRecordKeyHashes;

        // record key hashes
        memcpy(&thisRecordKeyHashes, eagleTableDumpBytesPtr, sizeof(Multi64Hashes));
        eagleTableDumpBytesPtr += sizeof(Multi64Hashes);

        // record dump size and bytes
        thisRecordDump = (EagleDumpItem *)eagleTableDumpBytesPtr;
        eagleTableDumpBytesPtr += EAGLEDUMP_OFFSET_BYTES + thisRecordDump->numBytes;

        thisRecord = eagletable_record_load(thisRecordDump);
        thisRecordId = thisRecord._id;

        HashItem *thisHashItem = hashitem_create_with_hashes( sized_ptr_t_create(&thisRecord, sizeof(EagleTableRecord)), thisRecordKeyHashes);

        hashmap_insert_item_nolock(eagleTable->records, thisHashItem);

        // Load this record id into the recordIds table
        recordIds[recordNum] = thisRecordId;

    }

    eagleTable->recordsInfo->recordIdsNextFree = &recordIds[recordNum];

    return eagleTable;
}

EagleTable *eagletable_reload(EagleTable *table)
{
    EagleDumpItem *tableDump;

    tableDump = eagletable_dump(table);

    EagleTable *ret;

    ret = eagletable_load(tableDump);

    je_free(tableDump);

    ret->delayedFreeQueue = table->delayedFreeQueue;

    return ret;

}

void eagletable_set_delayedfree_queue( EagleTable *table, Eagle_DelayedFree_Queue *delayedFreeQueue)
{
    table->delayedFreeQueue = delayedFreeQueue;

    size_t numIndexes = table->numIndexes;

    // TODO: Set on hash map?

    // Set delayedFreeQueue on all applicable indexes
    if ( numIndexes == 0 )
        return;

    EagleTableIndex *curIndex = table->indexes;

    do
    {
        switch( curIndex->indexType )
        {
            case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
            {

                EagleRBTree_signed *tree;

                tree = AS_EAGLETABLE_INDEX_NUMERIC64(curIndex)->tree.valueToIdsTreeSigned;

                tree->delayedFreeQueue = delayedFreeQueue;
            }
                break;

            case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
            {
                EagleRBTree_unsigned *tree;

                tree = AS_EAGLETABLE_INDEX_NUMERIC64(curIndex)->tree.valueToIdsTreeUnsigned;

                tree->delayedFreeQueue = delayedFreeQueue;
            }
                break;

            case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
            {
                EagleRBTree_float *tree;

                tree = AS_EAGLETABLE_INDEX_NUMERIC64(curIndex)->tree.valueToIdsTreeFloat;

                tree->delayedFreeQueue = delayedFreeQueue;
            }
                break;
        }


    } while ( (curIndex = curIndex->next) != NULL );


}

EagleTable_RecordsInfo *eagletable_recordsinfo_create(size_t recordIdsSize)
{
    EagleTable_RecordsInfo *recordsInfo;

    recordsInfo = je_malloc( sizeof(EagleTable_RecordsInfo));

    recordsInfo->recordIdsSize = recordIdsSize;
    recordsInfo->recordIds = je_calloc(recordIdsSize, sizeof(record_id_t));
    recordsInfo->recordIdsNextFree = &recordsInfo->recordIds[0];

    return recordsInfo;
}

EagleTable_RecordsInfo *eagletable_recordsinfo_create_container(record_id_t *recordIds, record_id_t *recordIdsNextFree, size_t recordIdsSize)
{
    EagleTable_RecordsInfo *recordsInfo;

    recordsInfo = je_malloc( sizeof(EagleTable_RecordsInfo) );

    *recordsInfo = ( EagleTable_RecordsInfo ) { .recordIds=recordIds, .recordIdsSize=recordIdsSize, .recordIdsNextFree=recordIdsNextFree };

    return recordsInfo;
}


void eagletable_recordsinfo_destroy(EagleTable_RecordsInfo *recordsInfo)
{
    je_free(recordsInfo->recordIds);
    je_free(recordsInfo);
}


void eagletable_recordsinfo_destroy_container_from_ptr(void *recordsInfoPtr)
{
    // Don't free the members. used in swap
    je_free(recordsInfoPtr);
}


static void eagletable_recordsinfo_grow_if_needed(EagleTable *table)
{

    EagleTable_RecordsInfo *recordsInfo;

    recordsInfo = table->recordsInfo;

    // This is locked under the table idMutex lock, by parent function
    size_t slotsRan = recordsInfo->recordIdsNextFree - recordsInfo->recordIds;
    size_t oldRecordIdsSize = recordsInfo->recordIdsSize;

    if ( likely(slotsRan < oldRecordIdsSize * .90 )) // 3% left space, min size is 4096 for now
        return;

    size_t newRecordIdsSize = oldRecordIdsSize << 1; // Double from previous size

    // Rewrite without deletes
    uint64_t *newRecordIds;
    uint64_t *newRecordIdsNextFree;
    uint64_t *oldRecordIds;

    newRecordIds = je_calloc(newRecordIdsSize, sizeof(uint64_t));

    newRecordIdsNextFree = &newRecordIds[0];

    oldRecordIds = recordsInfo->recordIds;

    for ( size_t i=0; i < slotsRan; i++)
    {
        uint64_t thisRecordId = oldRecordIds[i];
        if ( likely(thisRecordId != 0) )
        {
            *newRecordIdsNextFree = thisRecordId;
            newRecordIdsNextFree += 1;
        }
    }



    eagle_delayedfree( table->delayedFreeQueue, oldRecordIds, je_free, 15);

    EagleTable_RecordsInfo *newRecordsInfo;

    newRecordsInfo = eagletable_recordsinfo_create_container( newRecordIds, newRecordIdsNextFree, newRecordIdsSize );

    table->recordsInfo = newRecordsInfo;

    eagle_delayedfree( table->delayedFreeQueue, recordsInfo, eagletable_recordsinfo_destroy_container_from_ptr, 15 );

}

void eagletable_records_map_expand_if_needed(EagleTable *table, size_t expectedAdditionalNumItems)
{
    EagleTable_RecordsInfo *recordsInfo;

    // This is fine to access, if it changes, whatever. We are only using it for a size estimate
    recordsInfo = table->recordsInfo;

    // TODO: Do a better sizing, maybe HashMap can store its actual size
    size_t slotsRan;
    size_t desiredSize;

    size_t resizeIfLessThan;

    slotsRan = recordsInfo->recordIdsNextFree - recordsInfo->recordIds;

    size_t pow2Size;

    desiredSize = (slotsRan + expectedAdditionalNumItems) * EAGLETABLE_RECORDS_MAP_TO_NUM_RECORDS_RATIO;


    pow2Size = RECORDS_MAP_SIZE;

    while ( pow2Size < desiredSize )
        pow2Size <<= 1;

    desiredSize = pow2Size;

    resizeIfLessThan = desiredSize * .5; // Resize automatically if we are missing our desired size by 50%

    if ( unlikely(table->records->numBuckets <  resizeIfLessThan ) )
    {
        // DO NOT OBTAIN ANY OTHER LOCKS, we will drain all writers at the end of the current statement and spin them on the next write statement.
        // WE NEED ALL LOCKS CLEAR TO PREVENT A DEADLOCK CONDITION DURING DRAIN
        //pthread_mutex_lock( table->records->mutex );

        // Grab this lock and then check again, incase two folks tried to expand. We get a double drain, but what can we do? Add a third lock? ;)
        eagledb_global_set_global_readonly();

        if ( likely(table->records->numBuckets < resizeIfLessThan ) ) // Check again
        {

            sized_ptr_t thisTableName;

            memcpy( & thisTableName, & table->tableName, sizeof(sized_ptr_t) );

            pt_print_stderr( PT_STATSTR("Noticed that table "), PT_SIZED_PTR(thisTableName), PT_STATSTR(" has exceeded optimal storage ratio by more than 50%. Spinning writes and resizing inline, reads are uninterrupted.\n") );


            HashMap *oldRecordMap;

            oldRecordMap = table->records;

            if ( table->records->numBuckets < desiredSize )
            {
                table->records = hashmap_copy_and_expand_buckets( oldRecordMap, desiredSize ); // swap the pointer

                eagle_delayedfree( table->delayedFreeQueue, oldRecordMap, je_free, 25 ); // Leave the old one active for a bit for current readers
            }

            pt_print_stderrln( PT_STATSTR("\tCompleted expansion of table: "), PT_SIZED_PTR(thisTableName));

        }

        eagledb_global_set_global_rw();

    }



}


EagleTableIndex *eagletable_index_create_by_name(EagleTableIndex_Type indexType, sized_ptr_t fieldName)
{
    uint64_t fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);

    return eagletable_index_create(indexType, fieldNameFastHash);

}


EagleTableIndex *eagletable_index_create(EagleTableIndex_Type indexType, uint64_t fieldNameFastHash)
{
    EagleTableIndex *newIndex;


    switch( indexType )
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:

            // Do these have to be calloc?
            newIndex = je_calloc(1, sizeof(EagleTableIndex_Bytes));
            break;


        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
            newIndex = je_calloc(1, sizeof(EagleTableIndex_Numeric64));
            break;

        default:
            fprintf(stderr, "Unknown index type: %d\n", indexType);
            return NULL;
    }

    newIndex->indexType = indexType;

    newIndex->fieldNameFastHash = fieldNameFastHash;


    switch ( indexType )
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:

            AS_EAGLETABLE_INDEX_BYTES(newIndex)->valueToIdsMap = chainmap_create(INDEXES_VALUE_MAP_SIZE);
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:

            AS_EAGLETABLE_INDEX_NUMERIC64(newIndex)->tree.valueToIdsTreeSigned = eagle_rbtree_create_signed();

            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:

            AS_EAGLETABLE_INDEX_NUMERIC64(newIndex)->tree.valueToIdsTreeUnsigned = eagle_rbtree_create_unsigned();

            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

            AS_EAGLETABLE_INDEX_NUMERIC64(newIndex)->tree.valueToIdsTreeFloat = eagle_rbtree_create_float();

            break;

    }

    newIndex->next = NULL;

    return newIndex;
}


void eagletable_index_destroy(EagleTableIndex *index)
{
    switch ( index->indexType )
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:

            chainmap_destroy( AS_EAGLETABLE_INDEX_BYTES(index)->valueToIdsMap );
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:

            eagle_rbtree_destroy_signed( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeSigned );
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:

            eagle_rbtree_destroy_unsigned( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeUnsigned );
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

            eagle_rbtree_destroy_float( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeFloat );
            break;

    }

    je_free(index);
}

EagleDumpItem *eagletable_index_dump(EagleTableIndex *index)
{
    EagleDumpItem *indexDump;

    // dataForSpecificIndexType - Different types will have different sizes, we may need to calculate
    //    complex objects to get that size before allocation. So use this variable to carry forward
    //    those objects independent of index type
    void *dataForSpecificIndexType;

    size_t dumpSize = sizeof(uint64_t) + // indexType as uint64_t for alignment
                      sizeof(uint64_t) // fieldNameFastHash
    ;

    EagleTableIndex_Type indexType;

    indexType = index->indexType;

    // Depending on index type, calculate what we need and increase dumpSize per our format
    switch(indexType)
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:
            EagleDumpItem *valueToIdsMapDump;

            valueToIdsMapDump = chainmap_dump(AS_EAGLETABLE_INDEX_BYTES(index)->valueToIdsMap);

            dataForSpecificIndexType = valueToIdsMapDump;

            dumpSize +=  sizeof(size_t) + // valueToIdsMapDump size
                         valueToIdsMapDump->numBytes // EagleDumpItem bytes for valueToIdsMap
            ;

            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

            EagleDumpItem *rbTreeDump = NULL; // to silence warning

            EagleTableIndex_Numeric64 *numericIndex;

            numericIndex = AS_EAGLETABLE_INDEX_NUMERIC64(index);

            if ( indexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED )
                rbTreeDump = eagle_rbtree_dump_signed( numericIndex->tree.valueToIdsTreeSigned );
            else if (indexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED )
                rbTreeDump = eagle_rbtree_dump_unsigned( numericIndex->tree.valueToIdsTreeUnsigned );
            else if (indexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT )
                rbTreeDump = eagle_rbtree_dump_float( numericIndex->tree.valueToIdsTreeFloat );

            dataForSpecificIndexType = rbTreeDump;

            dumpSize += sizeof(uint64_t) + // indexType - duplicated, but we need the size for alignment to previous dump version TODO: regenerate test data
                        sizeof(size_t) + // tree dump size
                        rbTreeDump->numBytes // total number of dump bytes
            ;

            break;

        default:
            pt_print_stderr("DUMP ERROR: Unknown index type %d on index! Skipping that index\n", index->indexType );
            return NULL;

    }


    indexDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + dumpSize);

    char *indexDumpBytesPtr = indexDump->bytes;

    // index type, copy to a uint64_t
    uint64_t indexType64 = (uint64_t) index->indexType;
    memcpy(indexDumpBytesPtr, &indexType64, sizeof(uint64_t));
    indexDumpBytesPtr += sizeof(uint64_t);

    // field name fast hash
    memcpy(indexDumpBytesPtr, &index->fieldNameFastHash, sizeof(uint64_t));
    indexDumpBytesPtr += sizeof(size_t);

    // Format differs henceforth depending on indexType
    switch(indexType)
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:
            EagleDumpItem *valueToIdsMapDump;

            // Access our pre-calculated dump from earlier
            valueToIdsMapDump = (EagleDumpItem *) dataForSpecificIndexType;

            size_t valueToIdsMapDumpSize = valueToIdsMapDump->numBytes;

            // values to id map dump size
            memcpy(indexDumpBytesPtr, &valueToIdsMapDumpSize, sizeof(size_t));
            indexDumpBytesPtr += sizeof(size_t);

            // values to id map bytes
            memcpy(indexDumpBytesPtr, valueToIdsMapDump->bytes, valueToIdsMapDumpSize);
            indexDumpBytesPtr += valueToIdsMapDump->numBytes;

            je_free(valueToIdsMapDump);

            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

            EagleDumpItem *rbTreeDump;

            // Access our pre-calculated dump from earlier :P
            // I'm repeating myself.

            rbTreeDump = ( EagleDumpItem *) dataForSpecificIndexType;

            size_t rbTreeDumpSize = rbTreeDump->numBytes;

            uint64_t indexTypeDummy = 0;

            memcpy(indexDumpBytesPtr, &indexTypeDummy, sizeof(uint64_t));
            indexDumpBytesPtr += sizeof(uint64_t);

            // index dump size
            memcpy(indexDumpBytesPtr, &rbTreeDumpSize, sizeof(size_t));
            indexDumpBytesPtr += sizeof(size_t);

            // index dump
            memcpy(indexDumpBytesPtr, rbTreeDump->bytes, rbTreeDumpSize);
            indexDumpBytesPtr += rbTreeDumpSize;

            je_free(rbTreeDump);

    }

    indexDump->numBytes = dumpSize;

    return indexDump;
}

EagleTableIndex *eagletable_index_load(EagleDumpItem *indexDump)
{

    EagleTableIndex *loadedIndex;

    //size_t dumpSize;
    char *dumpBytesPtr;

    //dumpSize = indexDump->numBytes;
    dumpBytesPtr = indexDump->bytes;

    // index type
    uint64_t indexType;
    memcpy(&indexType, dumpBytesPtr, sizeof(uint64_t));
    dumpBytesPtr += sizeof(uint64_t);

    switch ( indexType )
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:

            loadedIndex = je_malloc( sizeof(EagleTableIndex_Bytes) );

            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

            loadedIndex = je_malloc( sizeof(EagleTableIndex_Numeric64) );

            break;

        default:
            fprintf(stderr, "Panic: Tried to load an index of unknown type %u\n", indexType);
            // TODO: This will probably crash the app. Handle this case?
            return NULL;
    }

    loadedIndex->next = NULL;

    // load index type
    loadedIndex->indexType = indexType;


    // load field name fast hash
    uint64_t fieldNameFastHash;
    memcpy(&fieldNameFastHash, dumpBytesPtr, sizeof(uint64_t));
    loadedIndex->fieldNameFastHash = fieldNameFastHash;
    dumpBytesPtr += sizeof(uint64_t);

    // index type specific loading below
    switch ( indexType )
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:

            EagleDumpItem *valueToIdsMapDump;

            // valueToIdsMap dump size
            size_t valueToIdsMapDumpSize;
            memcpy(&valueToIdsMapDumpSize, dumpBytesPtr, sizeof(size_t));
            dumpBytesPtr += sizeof(size_t);

            // valueToIdsMap dump data
            valueToIdsMapDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + valueToIdsMapDumpSize);
            valueToIdsMapDump->numBytes = valueToIdsMapDumpSize;
            memcpy(valueToIdsMapDump->bytes, dumpBytesPtr, valueToIdsMapDumpSize);

            AS_EAGLETABLE_INDEX_BYTES(loadedIndex)->valueToIdsMap = chainmap_load(valueToIdsMapDump, INDEXES_VALUE_MAP_SIZE);

            je_free(valueToIdsMapDump);

            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

            EagleDumpItem *rbTreeDump;

            uint64_t indexTypeDup;

            // is signed TODO: Not used anymore
            memcpy(&indexTypeDup, dumpBytesPtr, sizeof(uint64_t));
            dumpBytesPtr += sizeof(uint64_t);

            // rbtree dump size
            size_t rbTreeDumpSize;
            memcpy(&rbTreeDumpSize, dumpBytesPtr, sizeof(size_t));
            dumpBytesPtr += sizeof(size_t);

            // rbtree dump data
            rbTreeDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + rbTreeDumpSize);
            rbTreeDump->numBytes = rbTreeDumpSize;
            memcpy(rbTreeDump->bytes, dumpBytesPtr, rbTreeDumpSize);

            EagleTableIndex_Numeric64 *numericLoadedIndex = AS_EAGLETABLE_INDEX_NUMERIC64(loadedIndex);

            if ( indexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT )
                numericLoadedIndex->tree.valueToIdsTreeFloat = eagle_rbtree_load_float(rbTreeDump);
            else if ( indexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED )
                numericLoadedIndex->tree.valueToIdsTreeUnsigned = eagle_rbtree_load_unsigned(rbTreeDump);
            else
                numericLoadedIndex->tree.valueToIdsTreeSigned = eagle_rbtree_load_signed(rbTreeDump);


            je_free(rbTreeDump);

            break;

    }


    return loadedIndex;
}

record_id_t_list eagletable_get_all_record_ids(EagleTable *table)
{
    record_id_t_list ret;

    uint64_t *srcPtr;
    size_t srcMaxNumRecordIds;

    // TODO: Make an actual numRecordIds ? We currently estimate, which includes all recently deleted. Maybe this is a better number anyway, as it covers expected churn.
    EagleTable_RecordsInfo recordsInfoLcl;

    // Copy from current instance
    recordsInfoLcl = * (table->recordsInfo);

    srcMaxNumRecordIds = recordsInfoLcl.recordIdsNextFree - recordsInfoLcl.recordIds;
    srcPtr = recordsInfoLcl.recordIds;

    if ( unlikely( srcMaxNumRecordIds == 0 ) )
    {
        return RECORD_ID_LIST_NULL;
    }

    ret = record_id_t_list_alloc( srcMaxNumRecordIds );

    uint64_t *destPtr = ret.recordIds;

    size_t numValidIds = 0;

    // Copy, excluding 0s (deleted records)
    for( size_t i=0; i < srcMaxNumRecordIds; i++ )
    {
        if ( likely(*srcPtr != 0 ) )
        {
            *destPtr = *srcPtr;

            destPtr++;
            numValidIds++;
        }
        srcPtr++;
    }

    if ( numValidIds != srcMaxNumRecordIds )
    {
        if ( numValidIds == 0 )
        {
            je_free(ret.recordIds);
        }

        else
        {
            // Realloc to correct size
            ret.recordIds = je_realloc(ret.recordIds, sizeof(uint64_t) * numValidIds );
        }
    }

    RECORD_ID_LIST_SIZE(ret) = numValidIds;

    return ret;

}

static void eagletable_index_bytes_insert(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{

    Multi64Hashes newValueHashes;

    calculate_multi_hashes( valueData, &newValueHashes);


    HashItem *newValueToRecordIdItem;

    // key on index is the value, value is the record id
    newValueToRecordIdItem = hashitem_create_with_hashes( sized_ptr_t_create(&recordId, sizeof(record_id_t)), newValueHashes);

    ChainMap *fieldIndexMap = AS_EAGLETABLE_INDEX_BYTES(index)->valueToIdsMap;

    chainmap_insert_item(fieldIndexMap, newValueToRecordIdItem);
}

static inline __attribute__((always_inline)) void _eagletable_index_numeric64_insert_unsigned(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    uint64_t value64;

    bool isValueNull;
    bool wasReadSuccess;

    value64 = sized_ptr_t_as_uint64( valueData, &isValueNull, &wasReadSuccess);

    if ( unlikely(isValueNull) )
        return;

    if ( unlikely( ! wasReadSuccess ) )
    {
        fprintf(stderr, "Panic! Field value size is bigger than 64-bit for Numeric64!\n");
        // Do something with this error?

        return;
    }

    eagle_rbtree_insert_unsigned( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeUnsigned, value64, recordId);
}

static inline __attribute__((always_inline)) void _eagletable_index_numeric64_insert_signed(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    int64_t value64;

    bool isValueNull;
    bool wasReadSuccess;

    value64 = sized_ptr_t_as_int64( valueData, &isValueNull, &wasReadSuccess);

    if ( unlikely(isValueNull) )
        return;

    if ( unlikely( ! wasReadSuccess ) )
    {
        fprintf(stderr, "Panic! Field value size is bigger than 64-bit for Numeric64!\n");
        // Do something with this error?

        return;
    }

    eagle_rbtree_insert_signed( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeSigned, value64, recordId);
}

static inline __attribute__((always_inline)) void _eagletable_index_numeric64_insert_float(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    double value64;

    bool isValueNull;
    bool wasReadSuccess;

    value64 = sized_ptr_t_as_double( valueData, &isValueNull, &wasReadSuccess);

    if ( unlikely(isValueNull) )
        return;

    if ( unlikely( ! wasReadSuccess ) )
    {
        fprintf(stderr, "Panic! Field value size is bigger than 64-bit for Numeric64!\n");
        // Do something with this error?

        return;
    }

    eagle_rbtree_insert_float( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeFloat, value64, recordId);
}

static void eagletable_index_numeric64_insert(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    EagleTableIndex_Numeric64 *numericIndex;

    numericIndex = AS_EAGLETABLE_INDEX_NUMERIC64(index);

    switch( numericIndex->indexType )
    {
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
            _eagletable_index_numeric64_insert_unsigned( index, valueData, recordId );
            break;
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
            _eagletable_index_numeric64_insert_signed( index, valueData, recordId);
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
            _eagletable_index_numeric64_insert_float( index, valueData, recordId );
            break;
    }

}

static inline __attribute__((always_inline)) bool _eagletable_index_numeric64_remove_unsigned(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    uint64_t value64;

    bool isValueNull;
    bool wasReadSuccess;

    value64 = sized_ptr_t_as_uint64( valueData, &isValueNull, &wasReadSuccess);

    if ( unlikely(isValueNull) )
        return false;

    if ( unlikely( ! wasReadSuccess ) )
    {
        fprintf(stderr, "Panic! Field value size is bigger than 64-bit for Numeric64!\n");

        return false;
    }

    return eagle_rbtree_remove_unsigned( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeUnsigned, value64, recordId);
}

static inline __attribute__((always_inline)) bool _eagletable_index_numeric64_remove_signed(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    int64_t value64;

    bool isValueNull;
    bool wasReadSuccess;

    value64 = sized_ptr_t_as_int64( valueData, &isValueNull, &wasReadSuccess);

    if ( unlikely(isValueNull) )
        return false;

    if ( unlikely( ! wasReadSuccess ) )
    {
        fprintf(stderr, "Panic! Field value size is bigger than 64-bit for Numeric64!\n");

        return false;
    }

    return eagle_rbtree_remove_signed( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeSigned, value64, recordId);
}

static inline __attribute__((always_inline)) bool _eagletable_index_numeric64_remove_float(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    double value64;

    bool isValueNull;
    bool wasReadSuccess;

    value64 = sized_ptr_t_as_double( valueData, &isValueNull, &wasReadSuccess);

    if ( unlikely(isValueNull) )
        return false;

    if ( unlikely( ! wasReadSuccess ) )
    {
        fprintf(stderr, "Panic! Field value size is bigger than 64-bit for Numeric64!\n");

        return false;
    }

    return eagle_rbtree_remove_float( AS_EAGLETABLE_INDEX_NUMERIC64(index)->tree.valueToIdsTreeFloat, value64, recordId);
}

static bool eagletable_index_numeric64_remove(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    EagleTableIndex_Numeric64 *numericIndex;

    numericIndex = AS_EAGLETABLE_INDEX_NUMERIC64(index);


    switch( numericIndex->indexType )
    {
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
            return _eagletable_index_numeric64_remove_signed(index, valueData, recordId);
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
            return _eagletable_index_numeric64_remove_unsigned(index, valueData, recordId);
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
            return _eagletable_index_numeric64_remove_float(index, valueData, recordId);
            break;
    }

    return false;
}


static void eagletable_index_insert(EagleTableIndex *index, sized_ptr_t valueData, record_id_t recordId)
{
    switch(index->indexType)
    {
        case EAGLETABLE_INDEX_TYPE_BYTES:
            return eagletable_index_bytes_insert(index, valueData, recordId);

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
            return eagletable_index_numeric64_insert(index, valueData, recordId);

    }

}

EagleTableIndex* eagletable_index_create_from_tablescan(EagleTable *table, EagleTableIndex_Type indexType, uint64_t fieldNameFastHash)
{
    EagleTableIndex *newIndex;

    newIndex = eagletable_index_create( indexType, fieldNameFastHash );

    record_id_t_list allRecordIds;
    size_t numAllRecordIds;

    allRecordIds = eagletable_get_all_record_ids(table);

    numAllRecordIds = RECORD_ID_LIST_SIZE(allRecordIds);

    for ( size_t recordIdx=0; recordIdx < numAllRecordIds; recordIdx++ )
    {
        EagleTableRecord *record;
        record_id_t recordId;

        recordId = RECORD_ID_LIST_ITEM(allRecordIds, recordIdx);

        record = eagletable_get_record_by_id(table, recordId);

        if ( unlikely( record == NULL ) )
            continue; // Skip this record

        hashed_sized_ptr_t_list recordFields = record->fields;

        hashed_sized_ptr_t *matchedFieldPtr = NULL;

        for ( size_t recordFieldIdx=0; recordFieldIdx < HASHED_SIZED_PTR_LIST_SIZE(recordFields); recordFieldIdx++ )
        {

            if ( HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY(recordFields, recordFieldIdx) == fieldNameFastHash )
            {
                matchedFieldPtr = & HASHED_SIZED_PTR_LIST_ITEM(recordFields, recordFieldIdx);
                break;
            }

        }

        // Skip missing or NULL
        if ( unlikely(matchedFieldPtr == NULL  || HASHED_SIZED_PTR_SIZE(*matchedFieldPtr) == 0 ) )
            continue;


        sized_ptr_t matchedField = *((sized_ptr_t*)matchedFieldPtr);

        eagletable_index_insert(newIndex, (sized_ptr_t)matchedField, recordId);

    }

    record_id_t_list_free(allRecordIds);

    return newIndex;

}


bool eagletable_add_index(EagleTable *table, EagleTableIndex_Type indexType, uint64_t fieldNameFastHash)
{
    // LOCK: Needs a lock

    EagleTableIndex *newIndex;

    EagleTableIndex *tailIndex = NULL;
    EagleTableIndex *curIndex;

    // First, scan the table for duplicate index so we don't do a lot of work
    for( curIndex = table->indexes ; curIndex != NULL; tailIndex=curIndex , curIndex = curIndex->next )
    {
        if ( curIndex->fieldNameFastHash == fieldNameFastHash )
                return false; // Tried to create a duplicate index
    }


    newIndex = eagletable_index_create_from_tablescan( table, indexType, fieldNameFastHash );

    // LOCK: Linked list may have changed since we started this function

    if ( tailIndex == NULL )
    {
        table->indexes = newIndex;
    }
    else
    {
        tailIndex->next = newIndex;
    }

    table->numIndexes++; // TODO: Make atomic

    switch( indexType )
    {
        case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
        {

            EagleRBTree_signed *tree;

            tree = AS_EAGLETABLE_INDEX_NUMERIC64(newIndex)->tree.valueToIdsTreeSigned;

            tree->delayedFreeQueue = table->delayedFreeQueue;
        }
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
        {
            EagleRBTree_unsigned *tree;

            tree = AS_EAGLETABLE_INDEX_NUMERIC64(newIndex)->tree.valueToIdsTreeUnsigned;

            tree->delayedFreeQueue = table->delayedFreeQueue;
        }
            break;

        case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
        {
            EagleRBTree_float *tree;

            tree = AS_EAGLETABLE_INDEX_NUMERIC64(newIndex)->tree.valueToIdsTreeFloat;

            tree->delayedFreeQueue = table->delayedFreeQueue;
        }
            break;

        default:
            break;
    }



    return true;

}


bool eagletable_add_index_by_name(EagleTable *table, EagleTableIndex_Type indexType, sized_ptr_t fieldName)
{
    uint64_t fieldNameFastHash;

    fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);

    return eagletable_add_index(table, indexType, fieldNameFastHash);
}

bool eagletable_remove_index(EagleTable *table, uint64_t fieldNameFastHash)
{
    // LOCK: Needs a lock

    EagleTableIndex *prevIndex = NULL;
    EagleTableIndex *curIndex;

    // First, scan the table for duplicate index so we don't do a lot of work
    for( curIndex = table->indexes ; curIndex != NULL; prevIndex=curIndex , curIndex = curIndex->next )
    {
        if ( curIndex->fieldNameFastHash == fieldNameFastHash )
            break; // Found our index
    }

    if ( curIndex == NULL )
        return false; // Did not find matching index


    // If we were the head, move forward the list, or NULL it by effect
    if ( curIndex == table->indexes )
        table->indexes = curIndex->next;
    else
        prevIndex->next = curIndex->next;

    eagletable_index_destroy(curIndex);

    table->numIndexes--;

    return true;

}

bool eagletable_remove_index_by_name(EagleTable *table, sized_ptr_t fieldName)
{
    uint64_t fieldNameFastHash;

    fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);

    return eagletable_remove_index(table, fieldNameFastHash);
}

// TODO
EagleTableIndex **eagletable_get_all_indexes_and_fasthashes(EagleTable *table, uint64_t *indexFastHashes)
{
    size_t numIndexes;

    EagleTableIndex **ret;

    numIndexes = table->numIndexes;

    EagleTableIndex *curIndex;

    curIndex = table->indexes;

    if ( unlikely(numIndexes == 0 || curIndex == NULL ) )
        return NULL;

    ret = je_malloc( sizeof(EagleTableIndex*) * numIndexes);

    ret[0] = curIndex;
    indexFastHashes[0] = curIndex->fieldNameFastHash;

    curIndex = curIndex->next;

    for( size_t i=1; curIndex != NULL; i++ , curIndex = curIndex->next )
    {
        ret[i] = curIndex;
        indexFastHashes[i] = curIndex->fieldNameFastHash;
    }

    return ret;
}

// We keep the 0th slot empty so no math dependency when indexing through a set
EagleTableIndex **eagletable_get_all_relevant_indexes_and_fasthashes_offset(EagleTable *table, EagleSet_PositiveUnique64Map *allRelevantFastHashesSet, uint64_t **outIndexFastHashes, size_t *outNumIndexesOffset)
{
    size_t numIndexes;

    EagleTableIndex **ret;

    numIndexes = table->numIndexes;

    size_t numIndexesOffset = 0;

    EagleTableIndex *curIndex;

    // Race condition, this could become detatched?
    curIndex = table->indexes;

    if ( unlikely(numIndexes == 0 || curIndex == NULL ) )
    {
        *outNumIndexesOffset = 0;
        return NULL;
    }

    size_t maxIndexes = numIndexes + 1;

    char *dataBlock;

    dataBlock = je_malloc( sizeof(EagleTableIndex*) * maxIndexes +
                            sizeof(uint64_t) * maxIndexes );

    ret = (EagleTableIndex **) dataBlock;

    dataBlock += sizeof(EagleTableIndex*) * maxIndexes;

    uint64_t *indexFastHashes;

    indexFastHashes = (uint64_t*) dataBlock;

    ret[0] = NULL;
    indexFastHashes[0] = 0;

    numIndexesOffset = 1;

    // NOTE: There is a race condition here where somebody could add an index during an update process,
    //          and it builds from the old data and is never updated. Need to lock writes during update work?
    for( size_t i=1; curIndex != NULL && numIndexesOffset < maxIndexes;  i++ , curIndex = curIndex->next )
    {
        uint64_t thisIndexOnFastHash;

        thisIndexOnFastHash = curIndex->fieldNameFastHash;

        if ( eagleset_positiveunique64_map_contains( allRelevantFastHashesSet, thisIndexOnFastHash ) )
        {
            ret[ numIndexesOffset ] = curIndex;
            indexFastHashes [ numIndexesOffset ] = thisIndexOnFastHash;

            numIndexesOffset++;
        }

    }

    *outNumIndexesOffset = numIndexesOffset;
    *outIndexFastHashes  = indexFastHashes;

    return ret;
}

// TODO: Refactor eagletable to have this be a field
uint64_t *eagletable_get_all_index_fieldhashes(EagleTable *table)
{
    size_t numIndexes;

    uint64_t *indexFieldHashes;

    numIndexes = table->numIndexes;

    EagleTableIndex *curIndex;

    curIndex = table->indexes;

    if ( unlikely(numIndexes == 0 || curIndex == NULL ) )
        return NULL;

    indexFieldHashes = je_malloc( sizeof(uint64_t*) * numIndexes);

    indexFieldHashes[0] = curIndex->fieldNameFastHash;

    curIndex = curIndex->next;

    for( size_t i=1; curIndex != NULL; i++ , curIndex = curIndex->next )
        indexFieldHashes[i] = curIndex->fieldNameFastHash;


    return indexFieldHashes;
}


ChainMap *eagletable_get_index_bytes_values_to_id_map_by_hash(EagleTable *table, uint64_t fieldNameFastHash)
{
    EagleTableIndex *curIndex;

    for(curIndex = table->indexes; curIndex != NULL; curIndex = curIndex->next)
    {
        if ( curIndex->fieldNameFastHash == fieldNameFastHash )
            return AS_EAGLETABLE_INDEX_BYTES(curIndex)->valueToIdsMap;
    }

    return NULL;
}

ChainMap *eagletable_get_index_bytes_values_to_id_map(EagleTable *table, sized_ptr_t fieldName)
{
    uint64_t fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);
    return eagletable_get_index_bytes_values_to_id_map_by_hash(table, fieldNameFastHash);

}

EagleTableIndex *eagletable_get_index_for_field_by_fasthash(EagleTable *table, uint64_t fieldNameFastHash)
{
    EagleTableIndex *curIndex;

    for(curIndex = table->indexes; curIndex != NULL; curIndex = curIndex->next)
    {
        if ( curIndex->fieldNameFastHash == fieldNameFastHash )
            return curIndex;
    }

    return NULL;
}

EagleTableIndex *eagletable_get_index_for_field(EagleTable *table, sized_ptr_t fieldName)
{
    EagleTableIndex *curIndex;

    uint64_t fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);

    for(curIndex = table->indexes; curIndex != NULL; curIndex = curIndex->next)
    {
        if ( curIndex->fieldNameFastHash == fieldNameFastHash )
            return curIndex;
    }

    return NULL;
}



EagleTableRecord *eagletable_record_create(void)
{
    EagleTableRecord *ret;

    ret = je_malloc( sizeof(EagleTableRecord));

    ret->fieldNameFastHashPositions = NULL;

    //ret->numFields = 0;

 //   ret->_id = 0;

    return ret;
}

void eagletable_record_destroy(EagleTableRecord *record)
{
    // This covers the entire datablock, @see eagletable_record_create_with_fasthashes_and_values

    if ( record->fields.numItems > 0 )
        hashed_sized_ptr_t_list_free_and_data(record->fields);

    if ( record->fieldNameFastHashPositions != NULL )
        je_free(record->fieldNameFastHashPositions);

    je_free(record);
}

void eagletable_record_destroy_itemsonly(EagleTableRecord *record)
{
    // This covers the entire datablock, @see eagletable_record_create_with_fasthashes_and_values

    if ( record->fields.numItems > 0 )
        hashed_sized_ptr_t_list_free_and_data(record->fields);

    if ( record->fieldNameFastHashPositions != NULL )
        je_free(record->fieldNameFastHashPositions);

}


EagleTableRecord eagletable_record_create_with_fieldhashes_and_values(uint64_t_list fieldNameFastHashes, sized_ptr_t_list fieldValues)
{
    hashed_sized_ptr_t_list hashedFieldValues;


    hashedFieldValues = hashed_sized_ptr_t_list_create_with_fasthashes( fieldNameFastHashes, fieldValues);

    EagleTableRecord ret = eagletable_record_create_with_hashed_field_data(hashedFieldValues);

    hashed_sized_ptr_t_list_free(hashedFieldValues);

    return ret;
}

// Hashes are of the key, data is the value. For data hashes, look at Multi64Hashes in the item
EagleTableRecord eagletable_record_create_with_hashed_field_data(hashed_sized_ptr_t_list hashedFieldData)
{
    EagleTableRecord ret;

    size_t numFields;

    numFields = SIZED_PTR_LIST_SIZE(hashedFieldData);

    if ( unlikely(numFields == 0 ) )
    {
        memzero64(&ret.fields, sizeof( hashed_sized_ptr_t_list) );
        return ret;
    }

    // copy all fields from source into new fields, 64-bit aligned on the data
    ret.fields = hashed_sized_ptr_t_list_copy_data(hashedFieldData);

    ret.fieldNameFastHashPositions = NULL; // This will be done by insert_record, but is that the right place?


    return ret;
}


// NOTE: Test-only function, used by test_eagletable
EagleTableRecord eagletable_record_create_with_field_names(sized_ptr_t_list fieldNames, sized_ptr_t_list fieldValues)
{
    size_t numFields = SIZED_PTR_LIST_SIZE(fieldNames);

    uint64_t_list fieldNameFastHashes;

    fieldNameFastHashes = uint64_t_list_alloc( numFields );

    for ( size_t i=0; i < numFields; i++ )
    {
        U64_LIST_ITEM(fieldNameFastHashes, i) = FAST_HASH_FUNC_SPTR( SIZED_PTR_LIST_ITEM(fieldNames, i) );
    }

    EagleTableRecord ret;

    ret = eagletable_record_create_with_fieldhashes_and_values(fieldNameFastHashes, fieldValues);

    uint64_t_list_free( fieldNameFastHashes );

    return ret;
}


EagleDumpItem *eagletable_record_dump(EagleTableRecord *record)
{
    hashed_sized_ptr_t_list recordFields = record->fields;

    size_t numFields = HASHED_SIZED_PTR_LIST_SIZE(recordFields);

    if ( numFields == 0 )
    {
        EagleDumpItem *recordForDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + 8);
        recordForDump->numBytes = 0;
        recordForDump->bytes[0] = '\0';

        return recordForDump;
    }

    size_t totalFieldValueSizes = 0;

    for ( size_t i=0; i < numFields; i++ )
    {
        totalFieldValueSizes += align_size64(HASHED_SIZED_PTR_LIST_ITEM_SIZE(recordFields, i));

    }


    size_t dumpSize = sizeof(uint64_t) + //_id
            sizeof(size_t) + // numFields
            (sizeof(uint64_t) * numFields) + // list of field name hashes
            (sizeof(Multi64Hashes) * numFields) + // list of Multi64Hashes
            (sizeof(size_t) * numFields) + // itemSize attributes of hashed_sized_ptr_t_list
            totalFieldValueSizes  // Space for all the field values
    ;

    EagleDumpItem *recordForDump = je_malloc(EAGLEDUMP_OFFSET_BYTES + dumpSize);

    char *recordDumpBytesPtr = recordForDump->bytes;

    // _id
    memcpy(recordDumpBytesPtr, &record->_id, sizeof(uint64_t));
    recordDumpBytesPtr += sizeof(uint64_t);

    // numFields
    memcpy(recordDumpBytesPtr, &numFields, sizeof(size_t));
    recordDumpBytesPtr += sizeof(size_t);


    //Alternate fieldNameFastHashes and values for speed sake
    for( size_t i=0; i < numFields; i++)
    {
        hashed_sized_ptr_t curField = HASHED_SIZED_PTR_LIST_ITEM(recordFields, i);


        uint64_t fieldNameFastHash = HASHED_SIZED_PTR_HASH_KEY(curField);
        Multi64Hashes dataMultiHashPtr = HASHED_SIZED_PTR_HASH_DATA(curField);
        size_t fieldValueSize = HASHED_SIZED_PTR_SIZE(curField);
        size_t fieldValueSizeAligned = align_size64(fieldValueSize);

        // Field name fast hash
        memcpy(recordDumpBytesPtr, &fieldNameFastHash, sizeof(uint64_t));
        recordDumpBytesPtr += sizeof(uint64_t);

        // Field value multi hash
        memcpy(recordDumpBytesPtr, &dataMultiHashPtr, sizeof(Multi64Hashes));
        recordDumpBytesPtr += sizeof(Multi64Hashes);

        // Size of value
        memcpy(recordDumpBytesPtr, &fieldValueSize, sizeof(size_t));
        recordDumpBytesPtr += sizeof(size_t);

        // Value bytes
        memcpy(recordDumpBytesPtr, HASHED_SIZED_PTR_LIST_ITEM_PTR(recordFields, i), fieldValueSizeAligned);
        recordDumpBytesPtr += fieldValueSizeAligned;
    }

    recordForDump->numBytes = dumpSize;

/*    if ( dumpSize != recordDumpBytesPtr - recordForDump->bytes )
    {
        printf("Corrupt record!\n");
        exit(0);
    }
*/

    return recordForDump;
}


EagleTableRecord eagletable_record_load(EagleDumpItem *dumpItem)
{
    EagleTableRecord record;

    size_t numFields;

    //size_t dumpSize = dumpItem->numBytes;
    char *dumpBytesPtr = dumpItem->bytes;

    // Read in the first few direct fields, _id and numFields

    memcpy(&record._id, dumpBytesPtr, sizeof(uint64_t));
    dumpBytesPtr += sizeof(uint64_t);


    memcpy(&numFields, dumpBytesPtr, sizeof(size_t));
    dumpBytesPtr += sizeof(size_t);

    hashed_sized_ptr_t_list loadedFields;

    record.fieldNameFastHashPositions = je_malloc( sizeof(uint64_t) * numFields);

    // TODO: Allocate memory as one block?
    loadedFields = hashed_sized_ptr_t_list_alloc(numFields);

    for ( size_t i=0; i < numFields; i++ )
    {
        size_t fieldValueSize;
        size_t fieldValueSizeAligned;
        uint64_t fieldNameFastHash;

        // Field name fast hash
        memcpy(&fieldNameFastHash, dumpBytesPtr, sizeof(uint64_t));
        dumpBytesPtr += sizeof(uint64_t);

        HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY(loadedFields, i) = fieldNameFastHash;
        record.fieldNameFastHashPositions[i] = fieldNameFastHash;

        // Field data multi hash
        memcpy( & HASHED_SIZED_PTR_LIST_ITEM_HASH_DATA(loadedFields, i ), dumpBytesPtr, sizeof(Multi64Hashes) );
        dumpBytesPtr += sizeof(Multi64Hashes);


        // Field value size
        memcpy(&fieldValueSize, dumpBytesPtr, sizeof(size_t));
        dumpBytesPtr += sizeof(size_t);

        fieldValueSizeAligned = align_size64(fieldValueSize);

        HASHED_SIZED_PTR_LIST_ITEM_SIZE(loadedFields, i) = fieldValueSize;

//        printf("\tloaded field naem size: %lu\n", fieldValueSize);

        HASHED_SIZED_PTR_LIST_ITEM_PTR(loadedFields, i) = je_malloc(fieldValueSizeAligned); // Allocate aligned size so we can always use aligned instructions or  AVX in comparisons

        memcpy(HASHED_SIZED_PTR_LIST_ITEM_PTR(loadedFields, i), dumpBytesPtr, fieldValueSizeAligned);
        dumpBytesPtr += fieldValueSizeAligned;

        memzero64( HASHED_SIZED_PTR_LIST_ITEM_AS(loadedFields, i, char*) + fieldValueSize, fieldValueSizeAligned - fieldValueSize);


    }

    record.fields = loadedFields;

    return record;
}



// insert_record will ALWAYS generate a new internal ID.
uint64_t eagletable_insert_record(EagleTable *table, EagleTableRecord *record)
{
    EagleTable_RecordsInfo *recordsInfo;

    pthread_mutex_lock( & table->locks.idMutex);

    recordsInfo = table->recordsInfo;

    // Assign next record id if none is set
    record->_id = recordsInfo->recordIdsNextFree[0] = atomic_fetch_add(&table->nextInternalId, 1);

    recordsInfo->recordIdsNextFree += 1;

    eagletable_recordsinfo_grow_if_needed(table);

    pthread_mutex_unlock( & table->locks.idMutex);

    // Add any generators or sequences before we insert and index

    eagletable_generators_add_generated_fields(table, & record->fields);

    hashed_sized_ptr_t_list fields;
    size_t numFields;

    fields = record->fields;

    numFields = HASHED_SIZED_PTR_LIST_SIZE(fields);

    record->fieldNameFastHashPositions = je_malloc( sizeof(uint64_t) * numFields );

    for ( size_t i=0; i < numFields; i++ )
        record->fieldNameFastHashPositions[i] = HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY( fields, i );


    // Force key to not be a real hash but just the unique id
    Multi64Hashes recordItemKeyHash = { .fastHash=record->_id, .xxHash={.low64=0,.high64=0} , .sourceSize=sizeof(record_id_t) };

    HashItem *tableRecordItem = hashitem_create_with_hashes( sized_ptr_t_create(record, sizeof(EagleTableRecord)), recordItemKeyHash);

    hashmap_insert_item(table->records, tableRecordItem);
    // Need to have the hashes of all the values for association to key
    // hashmap_insert(table->records, &record->_id, sizeof(uint64_t), record, sizeof(EagleTableRecord));


    // IMPORTANT: AT THIS POINT THE "RECORD" OBJECT IS NOT THE SAME AS THE IN-DATABASE COPY! #tableRecordItem->data holds the active copy!



//    if ( likely(table->indexes != NULL ))
//    {
        /* Add our indexes as well */

        EagleTableIndex *curIndex = NULL;

        for(curIndex = table->indexes; curIndex != NULL; curIndex = curIndex->next)
        {
            for ( size_t recordFieldIdx = 0; recordFieldIdx < numFields; recordFieldIdx ++ )
            {
                if ( HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY( fields, recordFieldIdx ) == curIndex->fieldNameFastHash )
                {
                    // Insert into our index based on specific type
                    eagletable_index_insert(curIndex, *( (sized_ptr_t*)& HASHED_SIZED_PTR_LIST_ITEM(fields, recordFieldIdx) ) , record->_id);
                    break;
                }
            }

        }
//    }


    return record->_id;
}


EagleTableRecord *eagletable_get_record_by_id(EagleTable *table, record_id_t id)
{
    EagleTableRecord *record = hashmap_find_value_by_fast_hash(table->records, id);

    return record;
}

HashItem  * eagletable_get_record_item_by_id( EagleTable *table, record_id_t id)
{
    HashItem *item = hashmap_find_item_by_fast_hash(table->records, id);

    return item;
}

EagleTableRecord_Field *eagletable_load_one_field_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t fastHashFieldName, size_t *outNumRecordsFetched)
{

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely(numRecordIds == 0 ) )
    {
        *outNumRecordsFetched = 0;
        return NULL;
    }

    size_t totalSize;
    totalSize = (numRecordIds * sizeof(EagleTableRecord_Field));


    EagleTableRecord_Field *ret;

    ret = je_malloc( totalSize );

//    size_t lastMatchedFieldIndex = 0;


    // Gather all the Fields objects for the greatest liklihood (with late free) that we will lose a record during the select process
    //    in a multi-process minimal/no lock setup
    EagleTableRecord_Fields **allRecordFields;
    allRecordFields = je_malloc( sizeof(EagleTableRecord_Fields *) * numRecordIds + sizeof(uint64_t *) * numRecordIds );

    uint64_t **allRecordFieldNameFastHashPositions;

    allRecordFieldNameFastHashPositions = (uint64_t **) ( ((char*) allRecordFields) + sizeof(EagleTableRecord_Fields *) * numRecordIds );

    for( size_t thisIdIdx=0; thisIdIdx < numRecordIds; thisIdIdx++)
    {
        record_id_t thisId = RECORD_ID_LIST_ITEM(recordIds, thisIdIdx);

        if ( unlikely(thisId == 0 ) )
        {
//            fprintf(stderr, "Blank id!\n");
            allRecordFields[thisIdIdx] = NULL;
            continue; // Blank id
        }

        EagleTableRecord *record;

        record = eagletable_get_record_by_id(table, thisId);

        if ( unlikely(record == NULL ) )
        {
            // Failed to find record, so just skip it
//            fprintf(stderr, "1Failed to get record by id %lu!\n", thisId);
            allRecordFields[thisIdIdx] = NULL;
            continue;
        }

        allRecordFields[thisIdIdx] = & record->fields;
        allRecordFieldNameFastHashPositions[ thisIdIdx ] = record->fieldNameFastHashPositions;

    }

    for( size_t thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++)
    {
        hashed_sized_ptr_t_list *fieldsPtr;
        hashed_sized_ptr_t_list fields;

        uint64_t *fieldNameFastHashPositions;

        uint32_t matchedIdx;


        fieldsPtr = allRecordFields[thisRecordIdx];
        if ( unlikely(fieldsPtr == NULL ) )
        {
            // No record, so throw a NULL in this index
            ret[thisRecordIdx] = HASHED_SIZED_PTR_NULL;
            continue;
        }

        fieldNameFastHashPositions = allRecordFieldNameFastHashPositions[ thisRecordIdx ];

        fields = *fieldsPtr;

        // Match requested fields to record fields
        bool foundIt;

        matchedIdx = find_uint64_in_smallist2( fastHashFieldName, fieldNameFastHashPositions, fields.numItems, &foundIt );

        EagleTableRecord_Field *matchedFieldPtr;

        matchedFieldPtr = (EagleTableRecord_Field *) ( ( !(foundIt) * (uint64_t) ( & TABLE_RECORD_FIELD_NULL ) ) + ( foundIt * ( (uint64_t) ( & fields.items[matchedIdx] ) ) ) );

        ret[thisRecordIdx] = *matchedFieldPtr;

    }

    je_free(allRecordFields);
    *outNumRecordsFetched = numRecordIds;

    return ret;

}

NumericValue64 *eagletable_load_and_convert_one_field_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t fastHashFieldName, EagleSchema_Field_Type convertToType, bool *outIsValid)
{

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely(numRecordIds == 0 ) )
    {
        return NULL;
    }

    size_t totalSize;
    totalSize = (numRecordIds * sizeof(NumericValue64));

    NumericValue64 *ret;

    ret = je_malloc( totalSize );

    EagleSchema_Field_Type storedFieldType;

    storedFieldType = eagletable_schema_get_field_type( table, fastHashFieldName );

    if ( unlikely(storedFieldType == EAGLE_SCHEMA_FIELD_TYPE_BYTES ) )
        storedFieldType = EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED; // If no type set, assume it is signed integer

//    size_t lastMatchedFieldIndex = 0;


    // Gather all the Fields objects for the greatest liklihood (with late free) that we will lose a record during the select process
    //    in a multi-process minimal/no lock setup
    EagleTableRecord_Field **matchedRecordFields;
    matchedRecordFields = je_malloc( sizeof(EagleTableRecord_Field *) * numRecordIds );

    for( size_t thisIdIdx=0; thisIdIdx < numRecordIds; thisIdIdx++)
    {
        record_id_t thisId = RECORD_ID_LIST_ITEM(recordIds, thisIdIdx);

        if ( unlikely(thisId == 0 ) )
        {
//            fprintf(stderr, "Blank id!\n");
            matchedRecordFields[thisIdIdx] = NULL;
            continue; // Blank id
        }

        EagleTableRecord *record;

        record = eagletable_get_record_by_id(table, thisId);

        if ( unlikely(record == NULL ) )
        {
            // Failed to find record, so just skip it
//            fprintf(stderr, "1Failed to get record by id %lu!\n", thisId);
            matchedRecordFields[thisIdIdx] = NULL;
            continue;
        }

        bool foundIt;

        uint32_t matchedIdx;

        matchedIdx = find_uint64_in_smallist2( fastHashFieldName, record->fieldNameFastHashPositions, HASHED_SIZED_PTR_LIST_SIZE(record->fields), &foundIt );

        if ( unlikely( ! foundIt ) )
        {
            matchedRecordFields[thisIdIdx] = NULL;
        }
        else
        {
            matchedRecordFields[thisIdIdx] = & record->fields.items[matchedIdx];
        }


    }

    for( size_t thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++)
    {
        EagleTableRecord_Field *matchedFieldPtr;

        matchedFieldPtr = matchedRecordFields[thisRecordIdx];

        if ( unlikely(matchedFieldPtr == NULL ) )
        {
            // No record, so throw a NULL in this index
            ret[thisRecordIdx].asInt = 0;
            outIsValid[thisRecordIdx] = false;
            continue;
        }

        NumericValue64 numberVal;

        bool valueIsNull;
        bool successfullyConverted;


        switch ( storedFieldType )
        {
            case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
            {

                numberVal.asUint = sized_ptr_t_as_uint64( *((sized_ptr_t *) matchedFieldPtr), &valueIsNull, &successfullyConverted );

                if ( unlikely( valueIsNull || ! successfullyConverted ) )
                {
                    outIsValid[thisRecordIdx] = false;
                    continue;
                }

                if ( convertToType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                    numberVal.asDouble = (double) numberVal.asUint;

                ret[thisRecordIdx] = numberVal;
                outIsValid[thisRecordIdx] = true;
                break;

            }
            case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
            {

                numberVal.asDouble = sized_ptr_t_as_double( *((sized_ptr_t *) matchedFieldPtr ), &valueIsNull, &successfullyConverted );

                if ( unlikely( valueIsNull || ! successfullyConverted ) )
                {
                    outIsValid[thisRecordIdx] = false;
                    continue;
                }

                if ( convertToType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
                    numberVal.asUint = (uint64_t) numberVal.asDouble;
                else if ( convertToType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
                    numberVal.asInt  = (int64_t) numberVal.asDouble;

                ret[thisRecordIdx] = numberVal;
                outIsValid[thisRecordIdx] = true;
                break;
            }

            case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
            default:
             {

                numberVal.asInt = sized_ptr_t_as_int64( *((sized_ptr_t *) matchedFieldPtr ), &valueIsNull, &successfullyConverted );

                if ( unlikely( valueIsNull || ! successfullyConverted ) )
                {
                    outIsValid[thisRecordIdx] = false;
                    continue;
                }

                if ( convertToType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                    numberVal.asDouble = (double) numberVal.asInt;

                ret[thisRecordIdx] = numberVal;
                outIsValid[thisRecordIdx] = true;
                break;
            }
        }

    }

    je_free(matchedRecordFields);

    return ret;

}


#if 0
size_t find_uint64_in_list2(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind)
{
    uint8_t didFind = 0;

    size_t retIdx = 0;

    size_t itemResult;

    for ( size_t idx=0 ; idx < numItems; idx++ )
    {
        itemResult = ! (haystack[idx] ^ needle );
        didFind += itemResult;
        retIdx  += itemResult * idx;

        numItems *= ! didFind;
    }

    *outDidFind = didFind;

    return retIdx;
}
#else
size_t find_uint64_in_list2(uint64_t needle, uint64_t *haystack, size_t numItems, bool *outDidFind)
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

uint32_t find_uint64_in_smallist2(uint64_t needle, uint64_t *haystack, uint32_t numItems, bool *outDidFind)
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
#endif

EagleSearchResult *eagletable_load_fielddata_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t_list fastHashFieldNames, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult, size_t *outNumRecordsFetched)
{

#if 0
    static unsigned int numCalled = 0;

    numCalled += 1;

    pt_print_stderrln(PT_STATSTR("YYY: called eagletable_load_fielddata_by_record_ids "),
            PT_UINT64( (uint64_t)numCalled),
            PT_STATSTR(" times. Table is: "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR( table->tableName) )
    );
#endif

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely(numRecordIds == 0 ) )
    {
        *outNumRecordsFetched = 0;
        return NULL;
    }

    size_t numFetchFields;

    numFetchFields = U64_LIST_SIZE(fastHashFieldNames);

    if ( unlikely(numFetchFields == 0 ) )
    {
        fprintf(stderr, "numFetchFields is 0 in load_fielddata_by_record_ids\n");
        *outNumRecordsFetched = 0;
        return searchResult;
    }


    // Datablock contains a pointer per record requested, (EagleTableRecord_Field**)
    //   followed by the data itself.
    //   Pointer magic makes this work, and since this is an extremely hot path, let's do it

/*
    size_t totalSize;
    totalSize = (numRecordIds * sizeof(EagleTableRecord_Field*)) + ( numFetchFields * numRecordIds * sizeof(EagleTableRecord_Field));
*/

    EagleTableRecord_Field **liveRet = searchResult->rows;

    EagleTableRecord_Field *theseFieldDatas;

    size_t numCols;

    numCols = searchResult->numCols;


    uint32_t lastMatchedFieldIndexes[numFetchFields];

    memset(lastMatchedFieldIndexes, 0x0, sizeof(uint32_t) * numFetchFields);


    //size_t totalSize = 0;


    // Gather all the Fields objects for the greatest liklihood (with late free) that we will lose a record during the select process
    //    in a multi-process minimal/no lock setup
    EagleTableRecord_Fields **allRecordFields;

    allRecordFields = je_malloc( sizeof(EagleTableRecord_Fields *) * numRecordIds + sizeof(uint64_t *) * numRecordIds );

    uint64_t **allRecordFieldNameFastHashPositions;

    allRecordFieldNameFastHashPositions = (uint64_t **) ( ((char*) allRecordFields) + sizeof(EagleTableRecord_Fields *) * numRecordIds );

    record_id_t prevRecordId = 0;
    size_t      prevRecordIdx = 0;

    for( size_t thisIdIdx=0; thisIdIdx < numRecordIds; thisIdIdx++)
    {
        record_id_t thisId = RECORD_ID_LIST_ITEM(recordIds, thisIdIdx);

        if ( unlikely(thisId == 0 ) )
        {
//            fprintf(stderr, "Blank id!\n");
            allRecordFields[thisIdIdx] = NULL;
            continue; // Blank id
        }

        if ( thisId == prevRecordId )
        {
            continue;
        }
        else
        {

            EagleTableRecord *record;

            record = eagletable_get_record_by_id(table, thisId);

            if ( unlikely(record == NULL ) )
            {
                // Failed to find record, so just skip it
//                fprintf(stderr, "2Failed to get record by id %lu!\n", thisId);
                allRecordFields[thisIdIdx] = NULL;
                continue;
            }

            allRecordFields[thisIdIdx] = & record->fields;

            allRecordFieldNameFastHashPositions[ thisIdIdx ] = record->fieldNameFastHashPositions;

            //__builtin_prefetch( allRecordFields[thisIdIdx] , 0, 2);
            //__builtin_prefetch( allRecordFieldNameFastHashPositions[thisIdIdx] , 0, 2);

        }

        prevRecordIdx = thisIdIdx;
        prevRecordId = thisId;

    }

    for( size_t thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++)
    {
        hashed_sized_ptr_t_list *fieldsPtr;
        hashed_sized_ptr_t_list fields;

        record_id_t thisRecordId;

        thisRecordId = RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx);

        fieldsPtr = allRecordFields[thisRecordIdx];
        if ( thisRecordId == 0 || unlikely(fieldsPtr == NULL ) )
        {
            // No record, so throw a NULL in this index
            liveRet[thisRecordIdx] = NULL;
            continue;
        }

        fields = *fieldsPtr;

        //hashed_sized_ptr_t *fetchPositionToRecordField[ numFetchFields ];

//        size_t rowSize = 0;

        theseFieldDatas = liveRet[thisRecordIdx];

#if 0
        size_t maxPrefetchIdx;
        maxPrefetchIdx = thisRecordIdx + 3;

        if ( maxPrefetchIdx < numRecordIds )
        {
            __builtin_prefetch(allRecordFields[ thisRecordIdx + 1], 0, 2);
            __builtin_prefetch(allRecordFields[ thisRecordIdx + 2], 0, 2);
            __builtin_prefetch(allRecordFields[ thisRecordIdx + 3], 0, 2);
            __builtin_prefetch(allRecordFieldNameFastHashPositions[ thisRecordIdx + 1], 0, 2);
            __builtin_prefetch(allRecordFieldNameFastHashPositions[ thisRecordIdx + 2], 0, 2);
            __builtin_prefetch(allRecordFieldNameFastHashPositions[ thisRecordIdx + 3], 0, 2);
        }
#endif

        uint64_t *fieldNameFastHashPositions = allRecordFieldNameFastHashPositions[ thisRecordIdx ];

        // Match requested fields to record fields
        for ( uint32_t fetchFieldIdx = 0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
        {
            bool foundIt;

            uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

            uint32_t matchedIdx;

            uint64_t thisFetchFieldFastHash;

            thisFetchFieldFastHash = U64_LIST_ITEM(fastHashFieldNames, fetchFieldIdx);

            matchedIdx = lastMatchedFieldIndexes[ fetchFieldIdx ];

            if ( likely(matchedIdx < HASHED_SIZED_PTR_LIST_SIZE( fields ) && fieldNameFastHashPositions[matchedIdx] == thisFetchFieldFastHash ) )
            {
                foundIt = true;
            }
            else
            {
                matchedIdx = find_uint64_in_smallist2( thisFetchFieldFastHash, fieldNameFastHashPositions, fields.numItems, &foundIt );
                lastMatchedFieldIndexes[ fetchFieldIdx ] = matchedIdx;
            }

            EagleTableRecord_Field *matchedFieldPtr;

            if ( likely(foundIt ) )
                matchedFieldPtr = & fields.items[matchedIdx];
            else
                matchedFieldPtr = & TABLE_RECORD_FIELD_NULL;

//            matchedFieldPtr = (EagleTableRecord_Field *) ( ( !(foundIt) * (uint64_t) ( & TABLE_RECORD_FIELD_NULL ) ) + ( foundIt * ( (uint64_t) ( & fields.items[matchedIdx] ) ) ) );

            theseFieldDatas[fieldFillIdx] = *matchedFieldPtr;

        }


//        totalSize += rowSize;


        // In a join, we will have multiple duplicate ids in a row. Go ahead and copy them instead of fetch
        EagleTableRecord_Field *origRow;

        origRow = liveRet[thisRecordIdx];

        while ( thisRecordIdx + 1 < numRecordIds && RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx + 1) == thisRecordId  )
        {
            thisRecordIdx++;
            memcpy(liveRet[ thisRecordIdx ], origRow, sizeof( hashed_sized_ptr_t ) * numCols );
        }

    }

    je_free(allRecordFields);
    *outNumRecordsFetched = numRecordIds;

    return searchResult;

#if 0

    EagleTableRecord_Field ** resultRows = searchResult->rows;

    // Load our current data block pointer
    char *curResultBlockPtr = eagle_search_result_alloc_datablock( searchResult, totalSize );


    for ( size_t curRecordIdx = 0; curRecordIdx < numRecordIds; curRecordIdx++ )
    {

        size_t fillThisRowIdx;

        fillThisRowIdx = curRecordIdx;

//        fillThisRowIdx = fillTheseResultRows[ curRecordIdx ];

        EagleTableRecord_Field *thisRowLiveData;

        thisRowLiveData = liveRet[ curRecordIdx ];

        EagleTableRecord_Field *thisRowResultData;

        thisRowResultData = resultRows[ fillThisRowIdx ];

        if ( unlikely( thisRowLiveData == NULL ) )
        {
            for ( size_t whichFillIdx=0; whichFillIdx < numFetchFields; whichFillIdx++ )
            {
                size_t fieldFillIdx = fillTheseFieldIdxs[ whichFillIdx ];

                thisRowResultData[ fieldFillIdx ] = TABLE_RECORD_FIELD_NULL;
            }

            // No record found, so just null our fields
            //  TODO: is this right? seems ok.
            continue;
        }


        for ( size_t fetchIdx=0; fetchIdx < numFetchFields; fetchIdx++ )
        {
            size_t fieldFillIdx = fillTheseFieldIdxs[ fetchIdx ];

            // Copy the whole field
            thisRowResultData[ fieldFillIdx ] = thisRowLiveData[ fetchIdx ];

//            SIZED_PTR_SIZE(thisRowResultData [ fieldFillIdx ] ) = SIZED_PTR_SIZE( thisRowLiveData [ fetchIdx ] );

            if ( likely( TABLE_RECORD_FIELD_VALUE_SIZE( thisRowLiveData [ fetchIdx ] ) > 0 ) )
            {
                // Load our new data pointer to our current block offset
                thisRowResultData[ fieldFillIdx ].ptr = curResultBlockPtr;

                memcpy(curResultBlockPtr, TABLE_RECORD_FIELD_VALUE(thisRowLiveData[fetchIdx]), TABLE_RECORD_FIELD_VALUE_SIZE(thisRowLiveData[fetchIdx]));
                curResultBlockPtr += (TABLE_RECORD_FIELD_VALUE_SIZE(thisRowLiveData[fetchIdx]) + sizeof(void*)) & ~(sizeof(void*)-1); // Ensure 64-bit alignment
            }
            else
            {
                thisRowResultData[ fieldFillIdx ].ptr = NULL;
            }

        }

    }

    je_free(liveDataBlock);


    *outNumRecordsFetched = numRecordIds;

    return searchResult;
#endif
}

EagleSearchResult *eagletable_load_fielddata_by_record_ids_strip_nulls(EagleTable *table, record_id_t_list *recordIdsPtr, uint64_t_list fastHashFieldNames, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult, size_t *outNumRecordsFetched)
{

    record_id_t_list recordIds;

    recordIds = *recordIdsPtr;

    record_id_t *recordIdsData;

    recordIdsData = RECORD_ID_LIST_ALL(recordIds);

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely(numRecordIds == 0 ) )
    {
        *outNumRecordsFetched = 0;
        return NULL;
    }

    size_t numFetchFields;

    numFetchFields = U64_LIST_SIZE(fastHashFieldNames);

    if ( unlikely(numFetchFields == 0 ) )
    {
        fprintf(stderr, "numFetchFields is 0 in load_fielddata_by_record_ids\n");
        *outNumRecordsFetched = 0;
        return searchResult;
    }


    // Datablock contains a pointer per record requested, (EagleTableRecord_Field**)
    //   followed by the data itself.
    //   Pointer magic makes this work, and since this is an extremely hot path, let's do it

/*
    size_t totalSize;
    totalSize = (numRecordIds * sizeof(EagleTableRecord_Field*)) + ( numFetchFields * numRecordIds * sizeof(EagleTableRecord_Field));
*/

    EagleTableRecord_Field **liveRet = searchResult->rows;

    EagleTableRecord_Field *theseFieldDatas;

    size_t numCols;

    numCols = searchResult->numCols;


    uint32_t lastMatchedFieldIndexes[numFetchFields];

    memset(lastMatchedFieldIndexes, 0x0, sizeof(uint32_t) * numFetchFields);


    //size_t totalSize = 0;


    // Gather all the Fields objects for the greatest liklihood (with late free) that we will lose a record during the select process
    //    in a multi-process minimal/no lock setup
    EagleTableRecord_Fields **allRecordFields;

    allRecordFields = je_malloc( sizeof(EagleTableRecord_Fields *) * numRecordIds + sizeof(uint64_t *) * numRecordIds );

    uint64_t **allRecordFieldNameFastHashPositions;

    allRecordFieldNameFastHashPositions = (uint64_t **) ( ((char*) allRecordFields) + sizeof(EagleTableRecord_Fields *) * numRecordIds );


    record_id_t prevRecordId = 0;
    size_t      prevRecordIdx = 0;

    for( size_t thisIdIdx=0; thisIdIdx < numRecordIds; thisIdIdx++)
    {
        record_id_t thisId = RECORD_ID_LIST_ITEM(recordIds, thisIdIdx);

        if ( unlikely(thisId == 0 ) )
        {
//            fprintf(stderr, "Blank id!\n");
//            allRecordFields[thisIdIdx] = NULL;
            continue; // Blank id
        }

        if ( thisId == prevRecordId )
        {
            continue;
        }
        else
        {

            EagleTableRecord *record;

            record = eagletable_get_record_by_id(table, thisId);

            if ( unlikely(record == NULL ) )
            {
                // Failed to find record, so just skip it
//                fprintf(stderr, "2Failed to get record by id %lu!\n", thisId);
//                allRecordFields[thisIdIdx] = NULL;
                recordIdsData[ thisIdIdx ] = 0; // Zero this id so we will remove it
                continue;
            }

            allRecordFields[thisIdIdx] = & record->fields;

            allRecordFieldNameFastHashPositions[ thisIdIdx ] = record->fieldNameFastHashPositions;


        }

        prevRecordIdx = thisIdIdx;
        prevRecordId = thisId;

    }

    size_t      outputIdx = 0;

    for( size_t thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++)
    {
        hashed_sized_ptr_t_list *fieldsPtr;
        hashed_sized_ptr_t_list fields;

        record_id_t thisRecordId;

        thisRecordId = RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx);

        if ( unlikely(thisRecordId == 0 ) )
        {
            continue; // This record has been disqualified
        }

        recordIdsData[ outputIdx ] = thisRecordId; // Move this ID into its new slot

        fieldsPtr = allRecordFields[thisRecordIdx];

        fields = *fieldsPtr;

        //hashed_sized_ptr_t *fetchPositionToRecordField[ numFetchFields ];

//        size_t rowSize = 0;

        theseFieldDatas = liveRet[ outputIdx ]; // Our slot in the results

        uint64_t *fieldNameFastHashPositions = allRecordFieldNameFastHashPositions[ thisRecordIdx ];

        // Match requested fields to record fields
        for ( uint32_t fetchFieldIdx = 0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
        {
            bool foundIt;

            uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

            uint32_t matchedIdx;

            uint64_t thisFetchFieldFastHash;

            thisFetchFieldFastHash = U64_LIST_ITEM(fastHashFieldNames, fetchFieldIdx);

            matchedIdx = lastMatchedFieldIndexes[ fetchFieldIdx ];

            if ( likely(matchedIdx < HASHED_SIZED_PTR_LIST_SIZE( fields ) && fieldNameFastHashPositions[matchedIdx] == thisFetchFieldFastHash ) )
            {
                foundIt = true;
            }
            else
            {
                matchedIdx = find_uint64_in_smallist2( thisFetchFieldFastHash, fieldNameFastHashPositions, fields.numItems, &foundIt );
                lastMatchedFieldIndexes[ fetchFieldIdx ] = matchedIdx;
            }

            if ( likely(foundIt) )
                theseFieldDatas[fieldFillIdx] = fields.items[matchedIdx];
            else
                theseFieldDatas[fieldFillIdx] = TABLE_RECORD_FIELD_NULL;

        }


//        totalSize += rowSize;


//        EagleTableRecord_Field *origRow;

//        origRow = liveRet[outputIdx];

        outputIdx++;

        // In a join, we will have multiple duplicate ids in a row. Go ahead and copy them instead of fetch
        while ( thisRecordIdx + 1 < numRecordIds && RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx + 1) == thisRecordId  )
        {
            thisRecordIdx++;
            memcpy(liveRet[ outputIdx++ ], theseFieldDatas, sizeof( hashed_sized_ptr_t *) * numCols );
        }

    }

    recordIdsPtr->numRecordIds = outputIdx;

    je_free(allRecordFields);
    *outNumRecordsFetched = outputIdx;

    return searchResult;

}

// TODO: unused optimized function to get aggregates directly instead of row data intermediary. fix function
EagleSearchResult *eagletable_load_aggregates_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t_list fastHashFieldNames, EagleQueryComponent_Field_AggregateType *aggregateTypes, size_t numRealSelectComponents, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult, size_t *outNumRecordsFetched)
{

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely(numRecordIds == 0 ) )
    {
        *outNumRecordsFetched = 0;
        return NULL;
    }

    size_t numFetchFields;

    numFetchFields = numRealSelectComponents; // TODO: We are passing too much into this function probably

    if ( unlikely(numFetchFields == 0 ) )
    {
        printf("NUM FETCH FIELDS IS 0 in load_aggregates\n");
        *outNumRecordsFetched = 0;
        return searchResult;
    }


    EagleTableRecord_Field **liveRet = searchResult->rows;

    EagleTableRecord_Field *theseFieldDatas;


    // Gather all the Fields objects for the greatest liklihood (with late free) that we will lose a record during the select process
    //    in a multi-process minimal/no lock setup
    EagleTableRecord_Fields **allRecordFields;

    allRecordFields = je_malloc( sizeof(EagleTableRecord_Fields *) * numRecordIds + sizeof(uint64_t *) * numRecordIds );

    uint64_t **allRecordFieldNameFastHashPositions;

    allRecordFieldNameFastHashPositions = (uint64_t **) ( ((char*) allRecordFields) + sizeof(EagleTableRecord_Fields *) * numRecordIds );


    // Allocate space to store the result data
    char *aggregateDataBlock;
    aggregateDataBlock = eagle_search_result_alloc_datablock( searchResult, sizeof(int64_t) * numFetchFields );


    EagleTableRecord_Field *aggregateRow;

    aggregateRow = liveRet[0];


    uint64_t totalSums [ numFetchFields ];

    double   *totalSumsAsDouble = (double*) totalSums;

    for ( size_t i=0; i < numFetchFields; i++ )
        totalSums[i] = 0;

    bool foundMin [ numFetchFields ];
    for ( size_t i=0; i < numFetchFields; i++ )
    {
        foundMin[i] = false;
    }

    bool foundMax [ numFetchFields ];
    for ( size_t i=0; i < numFetchFields; i++ )
    {
        foundMax[i] = false;
    }

    // Set defaults to 0
    for ( size_t fetchFieldIdx=0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
    {
        EagleQueryComponent_Field_AggregateType aggregateType;
        uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

//        aggregateType = aggregateTypes[ fetchFieldIdx ];

        int64_t *thisValue;
        thisValue = (int64_t*)aggregateDataBlock;
        aggregateDataBlock += sizeof(int64_t);

        *thisValue = 0;

        HASHED_SIZED_PTR( aggregateRow[ fieldFillIdx] ) = thisValue;
        HASHED_SIZED_PTR_SIZE( aggregateRow[ fieldFillIdx ] ) = sizeof(int64_t);


    }


    for( size_t thisIdIdx=0; thisIdIdx < numRecordIds; thisIdIdx++)
    {
        record_id_t thisId = RECORD_ID_LIST_ITEM(recordIds, thisIdIdx);

        if ( unlikely(thisId == 0 ) )
        {
//            fprintf(stderr, "Blank id!\n");
            allRecordFields[thisIdIdx] = NULL;
            continue; // Blank id
        }

        EagleTableRecord *record;

        record = eagletable_get_record_by_id(table, thisId);

        if ( unlikely(record == NULL ) )
        {
            // Failed to find record, so just skip it
//            fprintf(stderr, "3Failed to get record by id %lu!\n", thisId);
            allRecordFields[thisIdIdx] = NULL;
            continue;
        }

        allRecordFields[thisIdIdx] = & record->fields;

        allRecordFieldNameFastHashPositions[ thisIdIdx ] = record->fieldNameFastHashPositions;

    }

    for( size_t thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++)
    {
        hashed_sized_ptr_t_list *fieldsPtr;
        hashed_sized_ptr_t_list fields;

        fieldsPtr = allRecordFields[thisRecordIdx];
        if ( unlikely(fieldsPtr == NULL ) )
        {
            // No record, so throw a NULL in this index
            continue;
        }

        fields = *fieldsPtr;

        //hashed_sized_ptr_t *fetchPositionToRecordField[ numFetchFields ];

//        size_t rowSize = 0;

        uint64_t *fieldNameFastHashPositions = allRecordFieldNameFastHashPositions[ thisRecordIdx ];

        // Match requested fields to record fields
        for ( uint32_t fetchFieldIdx = 0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
        {
            bool foundIt;

            uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

            uint32_t matchedIdx;

            uint64_t thisFetchFieldFastHash = U64_LIST_ITEM(fastHashFieldNames, fetchFieldIdx);

            matchedIdx = find_uint64_in_smallist2( thisFetchFieldFastHash, fieldNameFastHashPositions, fields.numItems, &foundIt );

            EagleTableRecord_Field *matchedFieldPtr;

            if ( likely(foundIt) ) //|| matchedFieldPtr->ptrSize != 0 )
            {
                matchedFieldPtr = & fields.items[matchedIdx];

                EagleQueryComponent_Field_AggregateType thisAggregateType;

                thisAggregateType = aggregateTypes[ fetchFieldIdx ]; // TODO: Bug with select * here

                // TODO: Handle field types here, so we can work on the full range of uint64_t, and also MAX/MIN on floats
                int64_t *matchedValuePtr = (int64_t *) matchedFieldPtr->ptr;

                int64_t *aggregateResultPtr = (int64_t*) aggregateRow[ fieldFillIdx ].ptr;

                switch ( thisAggregateType )
                {
                    case EAGLE_QUERY_COMPONENT_FIELD_COUNT:
                    {
                        *aggregateResultPtr += 1;
                        break;
                    }

                    case EAGLE_QUERY_COMPONENT_FIELD_SUM:
                    {
                        totalSums [ fetchFieldIdx ] += *matchedValuePtr;
                        break;
                    }

                    // TODO: If we capture min or max, we should take any NORMAL fields and overwrite them with this value
                    //         for SELECT name, MAX(id) from table; to resolve "name" as the name on the record containing the maximum id
                    case EAGLE_QUERY_COMPONENT_FIELD_MIN:
                    {
                        if ( !foundMin[ fetchFieldIdx ] || *matchedValuePtr < *aggregateResultPtr )
                        {
                            *aggregateResultPtr = *matchedValuePtr;
                            foundMin[ fetchFieldIdx ] = true; // TODO: Just grab these off the first record, and remove foundMin/foundMax
                        }
                        break;
                    }
                    case EAGLE_QUERY_COMPONENT_FIELD_MAX:
                    {
                        if ( !foundMax[ fetchFieldIdx ] || *matchedValuePtr > *aggregateResultPtr )
                        {
                            *aggregateResultPtr = *matchedValuePtr;
                            foundMax[ fetchFieldIdx ] = true;
                        }
                        break;
                    }

                    case EAGLE_QUERY_COMPONENT_FIELD_AVG:
                    {
                       // printf("ON 2\n");

                        // TODO: We need to know the types
                        totalSumsAsDouble[ fetchFieldIdx ] += *matchedValuePtr;
                        break;
                    }



                } // end switch ( tyisType )


            } // end if ( foundIt ) [ field is not null ]

        }


//        totalSize += rowSize;

    }

    je_free(allRecordFields);

    for ( uint32_t fetchFieldIdx=0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
    {
        EagleQueryComponent_Field_AggregateType aggregateType;
        uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

        aggregateType = aggregateTypes[ fetchFieldIdx ];
        if ( aggregateType == EAGLE_QUERY_COMPONENT_FIELD_COUNT && U64_LIST_ITEM( fastHashFieldNames, fetchFieldIdx ) == PRECALC_FAST_HASH_STAR )
        {
            uint64_t *countStarPtr = (uint64_t *) aggregateRow[ fieldFillIdx ].ptr;

            *countStarPtr = numRecordIds;
        }
        else if ( aggregateType == EAGLE_QUERY_COMPONENT_FIELD_AVG )
        {
           // printf("ON 3\n");
            double *avgResultPtr = (double*) aggregateRow[ fieldFillIdx ].ptr;

            *avgResultPtr = totalSumsAsDouble[ fetchFieldIdx ] / numRecordIds;

        }
        else if ( aggregateType == EAGLE_QUERY_COMPONENT_FIELD_SUM )
        {
            int64_t *sumResultPtr = (int64_t*) aggregateRow[ fieldFillIdx ].ptr;

            *sumResultPtr = totalSums[ fetchFieldIdx ];
        }

    }

    // match that 1 row was actually returned
    if ( numRecordIds > 1 )
    {
        numRecordIds = 1;
    }

    *outNumRecordsFetched = numRecordIds;

    return searchResult;

}

typedef struct
{
    int64_t value;

    uint64_t hasValue;

} _GroupRowData_Value;

typedef struct
{
    size_t numRecordsInGroup;

    EagleTableRecord_Field *row;

    _GroupRowData_Value values[];

} _GroupRowData;


typedef struct
{
    MultiHashMap *groupRowMap;
    uint64_t_list fastHashFieldNames;
    EagleQueryComponent_Field_AggregateType *aggregateTypes;
    uint32_t *fillTheseFieldIdxs;
    EagleQueryComponent_List groupByComponents;
    uint64_t *componentAliases;
    EagleSearchResult *searchResult;
    size_t            totalGroupRows;

} UpdateOrCreateGroupRowData_Common;


static _GroupRowData * _eagletable_update_or_create_grouprowdata_by_fields( UpdateOrCreateGroupRowData_Common *commonArgs,
                                                                    hashed_sized_ptr_t_list fields, uint64_t *fieldNameFastHashPositions
)
{
    MultiHashMap *groupRowMap = commonArgs->groupRowMap;
    uint64_t_list fastHashFieldNames = commonArgs->fastHashFieldNames;
    EagleQueryComponent_Field_AggregateType *aggregateTypes = commonArgs->aggregateTypes;
    uint32_t *fillTheseFieldIdxs = commonArgs->fillTheseFieldIdxs;
    EagleQueryComponent_List groupByComponents = commonArgs->groupByComponents;
    uint64_t *componentAliases= commonArgs->componentAliases;
    EagleSearchResult *searchResult = commonArgs->searchResult;

    size_t numGroupByComponents;

    numGroupByComponents = EAGLE_QUERY_COMPONENT_LIST_SIZE( groupByComponents );

    size_t numFetchFields;

    numFetchFields = U64_LIST_SIZE(fastHashFieldNames);

    // Assemble a key of all the group by item hashes

    Multi64Hashes groupKeyParts[ numGroupByComponents ];

    EagleTableRecord_Field matchedField;

    bool foundIt;

    static const Multi64Hashes NULL_HASH = { .fastHash=0, .xxHash={.low64=0, .high64=0}, .sourceSize=0 };

    for ( uint32_t groupFieldIdx = 0; groupFieldIdx < numGroupByComponents; groupFieldIdx++ )
    {

        uint32_t matchedIdx;

        Multi64Hashes *thisKeyComponentHashPtr;

        EagleQueryComponent thisGroupComponent;
        uint64_t thisGroupFieldNameFastHash;

        thisGroupComponent = EAGLE_QUERY_COMPONENT_LIST_ITEM( groupByComponents, groupFieldIdx );

        thisGroupFieldNameFastHash = thisGroupComponent.asFieldHashed.fieldNameFastHash;


        if ( componentAliases)
        {
            bool foundAlias;

            matchedIdx = find_uint64_in_list2( thisGroupFieldNameFastHash, componentAliases, numFetchFields, &foundAlias ); // TODO: numFetchFields is wrong, need num select components, but this method is not currently used.

            if ( matchedIdx != EAGLESET_NO_RESULT_SENTINAL )
            {
                thisGroupFieldNameFastHash = U64_LIST_ITEM( fastHashFieldNames, matchedIdx );
//                groupKeyParts[ groupFieldIdx ] = fields.items[ matchedIdx ].ptrMultiHash;
//                continue;
            }
        }


        matchedIdx = find_uint64_in_smallist2( thisGroupFieldNameFastHash, fieldNameFastHashPositions, fields.numItems, &foundIt );


        if ( unlikely( ! foundIt ) )
            groupKeyParts[ groupFieldIdx ] = NULL_HASH;
        else
            groupKeyParts[ groupFieldIdx ] = fields.items[matchedIdx].ptrMultiHash;

    }

    // Check if we have an existing _GroupRowData with the same keys

    _GroupRowData *matchedGroupRowData;

    MultiHashItem *matchedGroupRowDataExistingItem;


    matchedGroupRowDataExistingItem = multihash_map_find_item_by_keyhashes( groupRowMap, groupKeyParts );

    if ( matchedGroupRowDataExistingItem == NULL )
    {
        // No match, we have to create one.

        char *newRowDataBlock;

        newRowDataBlock = eagle_search_result_alloc_datablock( searchResult, sizeof(_GroupRowData) +  sizeof(_GroupRowData_Value) * numFetchFields );

        matchedGroupRowData = (_GroupRowData *) newRowDataBlock;
//        newRowDataBlock += sizeof(_GroupRowData);

        matchedGroupRowData->numRecordsInGroup = 1;

        EagleTableRecord_Field *newRow;

        // Grab the next available row
        newRow = matchedGroupRowData->row = searchResult->rows[ commonArgs->totalGroupRows ];

        commonArgs->totalGroupRows += 1;


        for ( uint32_t fetchFieldIdx = 0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
        {

            _GroupRowData_Value *thisGroupDataValuePtr;

            thisGroupDataValuePtr = & matchedGroupRowData->values[ fetchFieldIdx ];

            uint32_t matchedIdx;

            uint64_t thisFetchFieldFastHash = U64_LIST_ITEM(fastHashFieldNames, fetchFieldIdx);

            matchedIdx = find_uint64_in_smallist2( thisFetchFieldFastHash, fieldNameFastHashPositions, fields.numItems, &foundIt );

            if ( ! foundIt )
                matchedField = TABLE_RECORD_FIELD_NULL;
            else
                matchedField = fields.items[matchedIdx];

            switch ( aggregateTypes[ fetchFieldIdx ] )
            {
                case EAGLE_QUERY_COMPONENT_FIELD_MIN:
                case EAGLE_QUERY_COMPONENT_FIELD_MAX:
                {

                    if ( TABLE_RECORD_FIELD_IS_NULL ( matchedField ) )
                    {
                        thisGroupDataValuePtr->hasValue = 0;
                    }
                    else
                    {
                        thisGroupDataValuePtr->hasValue = 1;
                        thisGroupDataValuePtr->value = * TABLE_RECORD_FIELD_VALUE_AS( matchedField, int64_t * );
                    }

                    break;
                }

                case EAGLE_QUERY_COMPONENT_FIELD_COUNT:
                {
                    thisGroupDataValuePtr->hasValue = 1;
                    // if null, give a starting count of 0. Otherwise, 1.
                    thisGroupDataValuePtr->value = !! ( matchedField.ptrSize );

                    break;
                }

                case EAGLE_QUERY_COMPONENT_FIELD_SUM:
                case EAGLE_QUERY_COMPONENT_FIELD_AVG:
                {
                   // printf("ON 4\n");
                    double *doubleValuePtr = (double*) & thisGroupDataValuePtr->value;

                    // For AVG, we use hasValue as the count with a value, for division later.
                    if ( TABLE_RECORD_FIELD_IS_NULL ( matchedField ) )
                    {
                        thisGroupDataValuePtr->hasValue = 0;
                        *doubleValuePtr = 0;
                    }
                    else
                    {
                        thisGroupDataValuePtr->hasValue = 1;
                        *doubleValuePtr = * TABLE_RECORD_FIELD_VALUE_AS( matchedField, double * );
                    }

                    break;
                }

                case EAGLE_QUERY_COMPONENT_FIELD_NORMAL:
                {
                    // We are filling in the group by key values into the record
                    uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

                    newRow[ fieldFillIdx ] = matchedField;

                    break;

                }

                default:
                    pt_print_stderr(PT_CSTR("1Got unknown field type in group by select: "), PT_INT64((int64_t)aggregateTypes[ matchedIdx ]), PT_CSTR("\n"));
                    return NULL;


            }


        } // for each fetch field on the record

        // Insert our new GroupRowData into the map
        MultiHashItem *newItem;

        newItem = multihash_item_create_with_hashes( matchedGroupRowData, groupKeyParts, numGroupByComponents );

        multihash_map_insert_item( groupRowMap, newItem );

        return matchedGroupRowData;


    } // end if we did NOT match an existing GroupRowData
    else
    {
        // We did find a match. Dereference our stored pointer
        matchedGroupRowData = (_GroupRowData *)matchedGroupRowDataExistingItem->dataPtr;

        matchedGroupRowData->numRecordsInGroup += 1;

        EagleTableRecord_Field matchedField;

        for ( uint32_t fetchFieldIdx = 0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
        {

            _GroupRowData_Value *thisGroupDataValuePtr;

            thisGroupDataValuePtr = & matchedGroupRowData->values[ fetchFieldIdx ];

            uint32_t matchedIdx;

            uint64_t thisFetchFieldFastHash = U64_LIST_ITEM(fastHashFieldNames, fetchFieldIdx);

            matchedIdx = find_uint64_in_smallist2( thisFetchFieldFastHash, fieldNameFastHashPositions, fields.numItems, &foundIt );

            EagleTableRecord_Field *matchedFieldPtr;

            if ( ! foundIt )
                matchedFieldPtr = & TABLE_RECORD_FIELD_NULL;
            else
                matchedFieldPtr = & fields.items[matchedIdx];

            matchedField = *matchedFieldPtr;

            if ( TABLE_RECORD_FIELD_IS_NULL( matchedField ) )
                continue;

            int64_t *matchedFieldValuePtr;
            int64_t matchedFieldValue;

            matchedFieldValuePtr = TABLE_RECORD_FIELD_VALUE_AS( matchedField, int64_t *);

            matchedFieldValue = * matchedFieldValuePtr;


            switch ( aggregateTypes[ fetchFieldIdx ] )
            {
                case EAGLE_QUERY_COMPONENT_FIELD_MIN:
                {
                    if ( ! thisGroupDataValuePtr->hasValue )
                    {

                        thisGroupDataValuePtr->value = matchedFieldValue;
                        thisGroupDataValuePtr->hasValue = 1;

                    }

                    else if ( matchedFieldValue < thisGroupDataValuePtr->value )
                    {
                        thisGroupDataValuePtr->value = matchedFieldValue;
                    }

                    break;

                }

                case EAGLE_QUERY_COMPONENT_FIELD_MAX:
                {
                    if ( ! thisGroupDataValuePtr->hasValue )
                    {

                        thisGroupDataValuePtr->value = matchedFieldValue;
                        thisGroupDataValuePtr->hasValue = 1;

                    }

                    else if ( matchedFieldValue > thisGroupDataValuePtr->value )
                    {
                        thisGroupDataValuePtr->value = matchedFieldValue;
                    }

                    break;

                }
                case EAGLE_QUERY_COMPONENT_FIELD_COUNT:
                {
                    thisGroupDataValuePtr->value += 1;

                    break;
                }

                case EAGLE_QUERY_COMPONENT_FIELD_SUM:
                {

                    thisGroupDataValuePtr->hasValue += 1;
                    thisGroupDataValuePtr->value += matchedFieldValue;

                    break;
                }
                case EAGLE_QUERY_COMPONENT_FIELD_AVG:
                {
                    //printf("On 5\n");
                    double *valueAsDoublePtr;

                    valueAsDoublePtr = (double*) & thisGroupDataValuePtr->value;

                    thisGroupDataValuePtr->hasValue += 1;
                    *valueAsDoublePtr += matchedFieldValue;

                    break;
                }
                case EAGLE_QUERY_COMPONENT_FIELD_NORMAL: // disregard non-aggregate fields, already set
                    break;

                default:
                    pt_print_stderr(PT_CSTR("2Got unknown field type in group by select: "), PT_INT64(aggregateTypes[ matchedIdx ]), PT_CSTR("\n"));
                    return NULL;


            }


        } // for each fetch field on the record


    return matchedGroupRowData;

    } // else, we did have a value


}


// TODO: unused optimized function to get aggregates directly instead of row data intermediary. fix function
EagleSearchResult *eagletable_load_aggregates_and_groups_by_record_ids(EagleTable *table, const record_id_t_list recordIds, uint64_t_list fastHashFieldNames, EagleQueryComponent_Field_AggregateType *aggregateTypes, uint32_t *fillTheseFieldIdxs, EagleQueryComponent_List groupByComponents, uint64_t *componentAliases, EagleSearchResult *searchResult, size_t *outNumRecordsFetched)
{

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely(numRecordIds == 0 ) )
    {
        *outNumRecordsFetched = 0;
        return NULL;
    }

    size_t numFetchFields;

    numFetchFields = U64_LIST_SIZE(fastHashFieldNames);

    if ( unlikely(numFetchFields == 0 ) )
    {
        *outNumRecordsFetched = 0;
        return searchResult;
    }


    EagleTableRecord_Field **liveRet = searchResult->rows;

    EagleTableRecord_Field *theseFieldDatas;


    // Allocate space to store the result data
    char *aggregateDataBlock;
    aggregateDataBlock = eagle_search_result_alloc_datablock( searchResult, sizeof(int64_t) * numFetchFields );


    MultiHashMap *groupRowMap;

    groupRowMap = multihash_map_create( 1024,  EAGLE_QUERY_COMPONENT_LIST_SIZE( groupByComponents ));

    UpdateOrCreateGroupRowData_Common commonArgs = { .groupRowMap = groupRowMap,
                                                     .fastHashFieldNames = fastHashFieldNames,
                                                     .aggregateTypes = aggregateTypes,
                                                     .fillTheseFieldIdxs = fillTheseFieldIdxs,
                                                     .groupByComponents = groupByComponents,
                                                     .componentAliases = componentAliases,
                                                     .searchResult = searchResult,
                                                     .totalGroupRows = 0
    };

    for( size_t thisIdIdx=0; thisIdIdx < numRecordIds; thisIdIdx++)
    {
        size_t thisRecordIdx = thisIdIdx;

        record_id_t thisId = RECORD_ID_LIST_ITEM(recordIds, thisIdIdx);

        if ( unlikely(thisId == 0 ) )
        {
//            fprintf(stderr, "Blank id!\n");
            continue; // Blank id
        }

        EagleTableRecord *record;

        record = eagletable_get_record_by_id(table, thisId);

        if ( unlikely(record == NULL ) )
        {
            // Failed to find record, so just skip it
//            fprintf(stderr, "4Failed to get record by id %lu!\n", thisId);
            continue;
        }

        hashed_sized_ptr_t_list fields = record->fields;
        uint64_t *fieldNameFastHashPositions = record->fieldNameFastHashPositions;

        _GroupRowData *groupRowData;

        groupRowData = _eagletable_update_or_create_grouprowdata_by_fields( &commonArgs, fields, fieldNameFastHashPositions);


    }


    _GroupRowData **allGroupRowDatas;
    size_t numAllGroupRowDatas;


    allGroupRowDatas = (_GroupRowData **) multihash_map_get_all_pointers( groupRowMap, &numAllGroupRowDatas );


    for ( size_t groupRowDataIdx=0; groupRowDataIdx < numAllGroupRowDatas; groupRowDataIdx++ )
    {
        _GroupRowData *thisGroupRowData;
        EagleTableRecord_Field *thisResultRow;

        thisGroupRowData = allGroupRowDatas[ groupRowDataIdx ];

        thisResultRow = thisGroupRowData->row;

        for ( uint32_t fetchFieldIdx=0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
        {
            EagleQueryComponent_Field_AggregateType aggregateType;
            uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

            aggregateType = aggregateTypes[ fetchFieldIdx ];

            switch ( aggregateType )
            {
                case EAGLE_QUERY_COMPONENT_FIELD_COUNT:
                {
                    if ( U64_LIST_ITEM( fastHashFieldNames, fetchFieldIdx ) == PRECALC_FAST_HASH_STAR )
                    {
                        thisGroupRowData->values[ fetchFieldIdx ].value = thisGroupRowData->numRecordsInGroup;
                    }
                    TABLE_RECORD_FIELD_VALUE_SIZE( thisResultRow[ fieldFillIdx ] ) = sizeof(int64_t);
                    TABLE_RECORD_FIELD_VALUE( thisResultRow[ fieldFillIdx ] ) = & thisGroupRowData->values[ fetchFieldIdx ].value;

                    break;


                }
                case EAGLE_QUERY_COMPONENT_FIELD_MIN:
                case EAGLE_QUERY_COMPONENT_FIELD_MAX:
                {

                    if ( likely( thisGroupRowData->values[ fetchFieldIdx ].hasValue ) )
                    {
                        TABLE_RECORD_FIELD_VALUE_SIZE( thisResultRow[ fieldFillIdx ] ) = sizeof(int64_t);
                        TABLE_RECORD_FIELD_VALUE( thisResultRow[ fieldFillIdx ] ) = & thisGroupRowData->values[ fetchFieldIdx ].value;
                    }

                    break;
                }

                case EAGLE_QUERY_COMPONENT_FIELD_SUM:
                {
                    TABLE_RECORD_FIELD_VALUE_SIZE( thisResultRow[ fieldFillIdx ] ) = sizeof(int64_t);
                    TABLE_RECORD_FIELD_VALUE( thisResultRow[ fieldFillIdx ] ) = & thisGroupRowData->values[ fetchFieldIdx ].value;

                    break;
                }

                case EAGLE_QUERY_COMPONENT_FIELD_AVG:
                {
                   // printf("ON 1\n");
                    size_t numWithValue = thisGroupRowData->values[ fetchFieldIdx ].hasValue;

                    double *valueAsDoublePtr = (double*) & thisGroupRowData->values[ fetchFieldIdx ].value;

                    if ( likely( numWithValue != 0 ) ) // don't divide by 0
                    {
                        *valueAsDoublePtr /= numWithValue;
                    }
                    else
                    {
                        *valueAsDoublePtr = 0.0f;
                    }
                    TABLE_RECORD_FIELD_VALUE_SIZE( thisResultRow[ fieldFillIdx ] ) = sizeof(double);
                    TABLE_RECORD_FIELD_VALUE( thisResultRow[ fieldFillIdx ] ) = & thisGroupRowData->values[ fetchFieldIdx ].value;

                    break;
                }

                case EAGLE_QUERY_COMPONENT_FIELD_NORMAL:
                {
                    // Already handled
                    break;
                }


            }

        }

    } // for each group row data

    je_free(allGroupRowDatas);

    multihash_map_destroy( groupRowMap );

    *outNumRecordsFetched = numAllGroupRowDatas;

    searchResult->numRows = numAllGroupRowDatas;

    return searchResult;

}

// Backfill field data
EagleSearchResult *eagletable_backfill_fielddata_by_record_id(EagleTable *table, record_id_t recordId, size_t *fillTheseResultRows, size_t numRowsToFill, uint64_t_list fastHashFieldNames, uint32_t *fillTheseFieldIdxs, EagleSearchResult *searchResult)
{

    size_t numFetchFields;

    numFetchFields = U64_LIST_SIZE(fastHashFieldNames);

    EagleTableRecord *record;

    record = eagletable_get_record_by_id(table, recordId);

    if ( unlikely(record == NULL ) )
    {
        // Failed to find record, so just skip it
//        fprintf(stderr, "3Failed to get record by id %lu!\n", recordId);
        return searchResult;
    }

    hashed_sized_ptr_t_list fields;
    size_t numFields;


    fields = record->fields;

    numFields = HASHED_SIZED_PTR_LIST_SIZE(fields);


    //hashed_sized_ptr_t *fetchPositionToRecordField[ numFetchFields ];

    EagleTableRecord_Field **existingRows;

    existingRows = searchResult->rows;

    // Match requested fields to record fields
    for ( uint32_t fetchFieldIdx = 0; fetchFieldIdx < numFetchFields; fetchFieldIdx++ )
    {
        bool foundIt;

        hashed_sized_ptr_t thisRecordField;

        foundIt = false;

        uint32_t fieldFillIdx = fillTheseFieldIdxs[ fetchFieldIdx ];

        uint32_t recordFieldIdx;

        for ( recordFieldIdx = 0; recordFieldIdx < numFields; recordFieldIdx++ )
        {
            thisRecordField = HASHED_SIZED_PTR_LIST_ITEM(fields, recordFieldIdx );

            if ( HASHED_SIZED_PTR_HASH_KEY(thisRecordField) != U64_LIST_ITEM(fastHashFieldNames, fetchFieldIdx) )
                continue;


            for ( size_t fillTheseResultRowIdx= 0; fillTheseResultRowIdx < numRowsToFill; fillTheseResultRowIdx++ )
            {
                size_t fillResultIdx = fillTheseResultRows[ fillTheseResultRowIdx ];

                EagleTableRecord_Field *existingRow;

                existingRow = existingRows[ fillResultIdx ];

                if ( unlikely(existingRow == NULL ) )
                    continue;

                existingRow [ fieldFillIdx ] = thisRecordField;

            }

            foundIt = true;
            break; // We have a match!
        }

        if ( likely(foundIt == true ))
        {
//                fetchPositionToRecordField[fetchFieldIdx] = & HASHED_SIZED_PTR_LIST_ITEM(fields, recordFieldIdx );
        }
        else
        {

            for ( size_t fillTheseResultRowIdx= 0; fillTheseResultRowIdx < numRowsToFill; fillTheseResultRowIdx++ )
            {
                size_t fillResultIdx = fillTheseResultRows[ fillTheseResultRowIdx ];

                if ( existingRows [ fillResultIdx ] )
                    existingRows[ fillResultIdx ] [ fieldFillIdx ] = TABLE_RECORD_FIELD_NULL;

            }

        }
    }

    return searchResult;
}

//////////////////////////////////////////////////////////////////
////////////////////////  UPDATES HERE ///////////////////////////
//////////////////////////////////////////////////////////////////


typedef enum __attribute__((__packed__))
{
    FIELD_UPDATE_ACTION_WAS_NONE = 0,
    FIELD_UPDATE_ACTION_WAS_CHANGE = 1,
    FIELD_UPDATE_ACTION_WAS_REMOVE = 2

} _FieldUpdateAction;

typedef struct
{
    EagleTableRecord_Field *oldField;
    EagleTableRecord_Field *newField;

} _FieldUpdate_ChangedFields;

static hashed_sized_ptr_t _eagletable_fields_create_new_field_with_hashes( uint64_t keyFastHash, sized_ptr_t newData, Multi64Hashes dataHashes )
{
    hashed_sized_ptr_t newField;

    newField.keyFastHash = keyFastHash;
    newField.ptrMultiHash = dataHashes;
    newField.ptrSize = SIZED_PTR_SIZE(newData);

    size_t alignedSize;

    alignedSize = align_size64( SIZED_PTR_SIZE(newData ) );

    newField.ptr = je_malloc( alignedSize );

   // memcpy( newField.ptr, newData.ptr, alignedSize ); // NOTE: Is it safe to do this? We need to ensure EagleSQL_common is padding all the values it processes, which I don't think it is when values can come directly from the query string for performance.

    // Zero out the last 64-bit block, so we can do an aligned memset here and always have initilized zeroed padding at the end
    memset( & ((char*)newField.ptr)[ alignedSize - sizeof(uint64_t) ], 0x0, sizeof(uint64_t) );

    memcpy ( newField.ptr, newData.ptr, SIZED_PTR_SIZE(newData) );

    return newField;
}


// TODO: FILL IN "outFieldPtrsToFree" AS A LIST OF FIELDS WHICH HAVE BECOME UNLINKED! WE WILL DELAYED FREE THESE

// TODO: make leftFieldTypes part of UpdateInfo
EagleTableRecord eagletable_record_recreate_with_new_fields( EagleTableRecord *oldRecordPtr, EagleTable_UpdateInfo *updateInfo, EagleSet_PositiveUnique64_AddlDataMap *indexedFastHashesToOffsetIndexNum, uint32_t numIndexesOffset, EagleSchema_Field_Type *leftFieldTypes, sized_ptr_t *outFieldPtrsToFree, _FieldUpdate_ChangedFields ***outChangedFieldsByIndex, uint32_t **outNumChangedFieldsByIndex )
{
    EagleTableRecord oldRecord;
    EagleTableRecord newRecord;

    oldRecord = *( oldRecordPtr ); // unroll the pointer here, we will use all members and don't want any surprises.

    newRecord._id = oldRecord._id;


    uint64_t *oldFieldNameFastHashPositions = oldRecord.fieldNameFastHashPositions;
    hashed_sized_ptr_t_list oldFields;

    oldFields = oldRecord.fields;

    size_t numOldFields;

    numOldFields = HASHED_SIZED_PTR_LIST_SIZE( oldFields );


    uint64_t_list allLeftFieldNameFastHashes;

    allLeftFieldNameFastHashes = updateInfo->allLeftFieldNameFastHashes;

    // I think this set makes sense to create because we have all our types split already, and we don't need 100 iterations over every field to match
    EagleSet_PositiveUnique64_AddlDataMap *existingRecordFieldHashToIdxMap;


    // 32 fields max
//    static size_t STATIC_FIELD_ORDER[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32 };

    size_t fieldOrder[ numOldFields ];

    for ( uint32_t i=0; i < numOldFields; i++ )
    {
        fieldOrder[i] = i;
    }


    existingRecordFieldHashToIdxMap = eagleset_positiveunique64_addldata_map_create( oldRecord.fieldNameFastHashPositions, numOldFields, fieldOrder );

    void **fieldPtrsToFree;
    size_t numFieldPtrsToFree = 0;

    fieldPtrsToFree = je_malloc( sizeof(void*) * U64_LIST_SIZE(allLeftFieldNameFastHashes) ); // also could be numOldFields, it's actually the MIN of the two but that adds a branch so pick the always-correct size

    // Create a local max-sized pointer array on the stack, we will copy into the heap when we know our final number
    hashed_sized_ptr_t *changedIndexedFieldDataLcl[ U64_LIST_SIZE(allLeftFieldNameFastHashes) ];
    uint32_t            numIndexedFieldsChanged = 0;



    hashed_sized_ptr_t      addedFields[ U64_LIST_SIZE( allLeftFieldNameFastHashes ) ];
    uint32_t                numAddedFields = 0;

    uint32_t                removedFieldIdxs[ numOldFields ];
    uint32_t                numRemovedFieldIdxs = 0;

    hashed_sized_ptr_t      updatedFields[ numOldFields ];
    uint32_t                numChangedFields = 0;

    _FieldUpdateAction      fieldUpdateActions[ numOldFields ];

    memset( fieldUpdateActions, 0x0, numOldFields * sizeof(_FieldUpdateAction) );

    // So now, let's iterate over each type, and build our new members.
/*{



}*/

    ///////////////////////////// CONSTANT FIELDS ///////////////////////////
    /////////////////////////////////////////////////////////////////////////

    if ( likely(updateInfo->numConstantFieldNameFastHashes > 0 ) )
    { // begin constant block

        uint64_t *constantFieldNameFastHashes     = updateInfo->constantFieldNameFastHashes;
        uint32_t  numConstantFieldNameFastHashes  = updateInfo->numConstantFieldNameFastHashes;
        EagleQueryComponent_Constant_Hashed *constantFieldValueComponents    = updateInfo->constantFieldValueComponents;

        uint64_t constantFieldToExistingFieldIdxs[ numConstantFieldNameFastHashes ];

        eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers_into( existingRecordFieldHashToIdxMap,
                constantFieldNameFastHashes, numConstantFieldNameFastHashes,
                constantFieldToExistingFieldIdxs // into
        );


        for ( uint32_t constantFieldNameIdx = 0; constantFieldNameIdx < numConstantFieldNameFastHashes; constantFieldNameIdx++ )
        {
            uint64_t thisConstantFieldNameFastHash;

            thisConstantFieldNameFastHash = constantFieldNameFastHashes[ constantFieldNameIdx ];


            EagleQueryComponent_Constant_Hashed * thisFieldValueComponentPtr;

            thisFieldValueComponentPtr = & constantFieldValueComponents[ constantFieldNameIdx ];

            sized_ptr_t thisFieldValueComponentData;

            thisFieldValueComponentData = thisFieldValueComponentPtr->data;

            uint64_t curRecordFieldIdx;

            curRecordFieldIdx = constantFieldToExistingFieldIdxs[ constantFieldNameIdx ];

            if ( unlikely( SIZED_PTR_SIZE( thisFieldValueComponentData ) == 0 ) )
            {
                if ( likely( curRecordFieldIdx != EAGLESET_NO_RESULT_SENTINAL ) )
                {
                    // Updating to NULL, removing this field.
                    removedFieldIdxs[ numRemovedFieldIdxs++ ] = curRecordFieldIdx;

                    fieldUpdateActions[ curRecordFieldIdx ] = FIELD_UPDATE_ACTION_WAS_REMOVE;

                }
                // else, no such record to remove, no-op

                continue; // onto the next field
            }

            if (curRecordFieldIdx != EAGLESET_NO_RESULT_SENTINAL )
            {
                /* Updating an existing field */
                updatedFields[curRecordFieldIdx] = _eagletable_fields_create_new_field_with_hashes( thisConstantFieldNameFastHash,
                            thisFieldValueComponentPtr->data, thisFieldValueComponentPtr->dataHashes
                );

                // TODO: Should we check the hash to see if we actually have to change the value? Or just overwrite with the same value (current) ?
                fieldUpdateActions[ curRecordFieldIdx ] = FIELD_UPDATE_ACTION_WAS_CHANGE;
                numChangedFields++;

            }
            else
            {
                // Adding new field
                addedFields[numAddedFields++] = _eagletable_fields_create_new_field_with_hashes( thisConstantFieldNameFastHash,
                            thisFieldValueComponentPtr->data, thisFieldValueComponentPtr->dataHashes
                );
                /* Update existing field */
            }

        }

    } // Block marker for constant process

    /////////////////////////// CALCULATION FIELDS //////////////////////////
    /////////////////////////////////////////////////////////////////////////
    if ( unlikely(updateInfo->numCalculationFieldNameFastHashes > 0 ) )
    {
        uint64_t   *calculationFieldNameFastHashes;
        uint32_t   numCalculationFieldNameFastHashes;
        EagleQueryComponent_Calculation *calculationFieldValueComponents;
        EagleSchema_Field_Type *calculationLeftFieldTypes;

        PRNCompiledExpression **compiledCalculations;

        calculationFieldNameFastHashes    = updateInfo->calculationFieldNameFastHashes;
        numCalculationFieldNameFastHashes = updateInfo->numCalculationFieldNameFastHashes;
        calculationFieldValueComponents   = updateInfo->calculationFieldValueComponents;
        calculationLeftFieldTypes         = updateInfo->calculationLeftFieldTypes;

        compiledCalculations              = updateInfo->compiledCalculations;

        uint64_t calculationFieldToExistingFieldIdxs[ numCalculationFieldNameFastHashes ];

        eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers_into( existingRecordFieldHashToIdxMap,
                calculationFieldNameFastHashes, numCalculationFieldNameFastHashes,
                calculationFieldToExistingFieldIdxs // into
        );


        for ( uint32_t calculationFieldNameIdx = 0; calculationFieldNameIdx < numCalculationFieldNameFastHashes; calculationFieldNameIdx++ )
        {
            uint64_t thisCalculationFieldNameFastHash;

            thisCalculationFieldNameFastHash = calculationFieldNameFastHashes[ calculationFieldNameIdx ];

            PRNCompiledExpression *thisCompiledExpression;

            thisCompiledExpression = compiledCalculations[ calculationFieldNameIdx ];

            EagleQueryComponent_Calculation thisCalculationComponent;

            thisCalculationComponent = calculationFieldValueComponents[ calculationFieldNameIdx ];

            EagleSchema_Field_Type compiledExpressionFieldType;
            compiledExpressionFieldType = thisCompiledExpression->compiledAsType;


            void *expressionFieldData[ thisCalculationComponent.numReferencedFields + 1 ];

            uint64_t *expressionFieldDataAsUint;
            int64_t *expressionFieldDataAsInt;
            double  *expressionFieldDataAsDouble;

            expressionFieldDataAsInt = (int64_t *) expressionFieldData;
            expressionFieldDataAsUint = (uint64_t *) expressionFieldData;
            expressionFieldDataAsDouble = (double *) expressionFieldData;

            sized_ptr_t newData = {0}; // Start with null incase we have to disqualify the expression
            bool expressionIsValid = true;

            uint64_t curRecordFieldIdx;

            curRecordFieldIdx = calculationFieldToExistingFieldIdxs[ calculationFieldNameIdx ];


            for ( uint32_t refFieldIdx = 0; refFieldIdx < thisCalculationComponent.numReferencedFields; refFieldIdx ++ )
            {
                EagleQueryComponent_Field_Hashed *refedFieldPtr;

                refedFieldPtr = & thisCalculationComponent.referencedFields [ refFieldIdx ];

                // Do we check if this is for the same table? We will just null it.

                // Find the local record index for this referenced field
                uint64_t refedFieldFastHash;

                refedFieldFastHash = refedFieldPtr->fieldNameFastHash;

                size_t refedRecordFieldIdx;

                refedRecordFieldIdx = eagleset_positiveunique64_addldata_map_get_addl_data_for_number( existingRecordFieldHashToIdxMap, refedFieldFastHash );

                if ( unlikely(refedRecordFieldIdx == EAGLESET_NO_RESULT_SENTINAL ) )
                {
                    // Tried to math on a NULL field
                    expressionIsValid = false;
                    break;
                }

                sized_ptr_t rowVal;

                // Copy the pointer data
                memcpy( & rowVal, & HASHED_SIZED_PTR_LIST_ITEM( oldFields, refedRecordFieldIdx ), sizeof(sized_ptr_t) );

                if ( unlikely( SIZED_PTR_SIZE(rowVal) != sizeof(uint64_t) ) )
                {
                    // Tried to MATH on some mixed field data
                    expressionIsValid = false;
                    break;
                }

                // Convert from the current field type to PRN's expected type
                switch ( thisCalculationComponent.referencedFieldTypes[ refFieldIdx ] )
                {
                   case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:
                    {
                        uint64_t uval = *(SIZED_PTR_AS(rowVal, uint64_t *));

                        if ( compiledExpressionFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                        {
                            expressionFieldDataAsDouble[ refFieldIdx ] = (double)uval;
                        }
                        else
                        {
                            expressionFieldDataAsUint[ refFieldIdx ] = uval;
                        }

                        break;
                    }

                    case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
                    {
                        int64_t sval = *(SIZED_PTR_AS(rowVal, int64_t *));

                        if ( compiledExpressionFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                        {
                            expressionFieldDataAsDouble[ refFieldIdx ] = (double)sval;
                        }
                        else
                        {
                            expressionFieldDataAsInt[ refFieldIdx ] = sval;
                        }

                        break;
                    }
                    case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                    {
                        double dval = *(SIZED_PTR_AS(rowVal, double *));

                        if ( compiledExpressionFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                        {
                            expressionFieldDataAsDouble[ refFieldIdx ] = dval;
                        }
                        else
                        {
                            expressionFieldDataAsInt[ refFieldIdx ] = (int64_t)dval;
                        }
                        break;
                    }

                    default:
                        break;
                }


            }
            if ( unlikely( ! expressionIsValid ) )
            {
                // Invalid expression, NULL result, remove the field.
                removedFieldIdxs[ numRemovedFieldIdxs++ ] = curRecordFieldIdx;
                fieldUpdateActions[ curRecordFieldIdx ] = FIELD_UPDATE_ACTION_WAS_REMOVE;

                continue; // onto the next calculation
            }

            EagleSchema_Field_Type thisLeftFieldType;

            thisLeftFieldType = calculationLeftFieldTypes[ calculationFieldNameIdx ];

            uint64_t newValueSlot[1];

            uint64_t *newValueSlotAsUint;
            int64_t *newValueSlotAsInt;
            double  *newValueSlotAsDouble;

            newValueSlotAsUint = newValueSlot;
            newValueSlotAsInt  = (int64_t *)newValueSlot;
            newValueSlotAsDouble = (double *) newValueSlot;

            switch ( compiledExpressionFieldType )
            {
//                case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED:

                case EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED:
                {

                    int64_t newValueSigned;

                    newValueSigned = prn_evaluate_expression_as_int( thisCompiledExpression, expressionFieldDataAsInt);

                    if ( thisLeftFieldType == EAGLE_SCHEMA_FIELD_TYPE_FLOAT )
                        *newValueSlotAsDouble = (double) newValueSigned;
                    else
                        *newValueSlotAsInt = newValueSigned;

                    break;
                }
                case EAGLE_SCHEMA_FIELD_TYPE_FLOAT:
                {
                    double newValueDouble;

                    newValueDouble = prn_evaluate_expression_as_double( thisCompiledExpression, expressionFieldDataAsDouble);

                    if ( thisLeftFieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED )
                        *newValueSlotAsUint = (uint64_t) newValueDouble;
                    else if ( thisLeftFieldType == EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED )
                        *newValueSlotAsInt  = (int64_t) newValueDouble;
                    else
                        *newValueSlotAsDouble = newValueDouble;

                    break;
                }
            }


             // The add function will copy from this item, so it is fine on the stack
            newData.ptr = (void *)newValueSlot;
            newData.ptrSize = sizeof(int64_t);

            Multi64Hashes dataHashes;

            calculate_multi_hashes(newData, &dataHashes );

            if (curRecordFieldIdx != EAGLESET_NO_RESULT_SENTINAL )
            {
                /* Updating an existing field */
                updatedFields[curRecordFieldIdx] = _eagletable_fields_create_new_field_with_hashes( thisCalculationFieldNameFastHash,
                            newData, dataHashes
                );
                fieldUpdateActions[ curRecordFieldIdx ] = FIELD_UPDATE_ACTION_WAS_CHANGE;
                numChangedFields++;

            }
            else
            {
                // Adding new field
                addedFields[numAddedFields++] = _eagletable_fields_create_new_field_with_hashes( thisCalculationFieldNameFastHash,
                            newData, dataHashes
                );
            }

        } // for each calculation field

    } // End calculation block

    /////////////////////////////// COPY FIELDS /////////////////////////////
    /////////////////////////////////////////////////////////////////////////
    if ( unlikely(updateInfo->numFieldCopyFieldNameFastHashes > 0 ) )
    { // begin copy field block

        uint64_t *fieldCopyFieldNameFastHashes;
        uint32_t  numFieldCopyFieldNameFastHashes;

        uint64_t *copySourceFieldNameFastHashes;

        fieldCopyFieldNameFastHashes    = updateInfo->fieldCopyFieldNameFastHashes;
        numFieldCopyFieldNameFastHashes = updateInfo->numFieldCopyFieldNameFastHashes;
        copySourceFieldNameFastHashes   = updateInfo->copySourceFieldNameFastHashes;

        uint64_t fieldCopyFieldToExistingFieldIdxs[ numFieldCopyFieldNameFastHashes ];

        eagleset_positiveunique64_addldata_map_get_addl_data_by_numbers_into( existingRecordFieldHashToIdxMap,
                fieldCopyFieldNameFastHashes, numFieldCopyFieldNameFastHashes,
                fieldCopyFieldToExistingFieldIdxs // into
        );


        for ( uint32_t fieldCopyFieldNameIdx = 0; fieldCopyFieldNameIdx < numFieldCopyFieldNameFastHashes; fieldCopyFieldNameIdx++ )
        {
            uint64_t thisFieldCopyFieldNameFastHash;

            thisFieldCopyFieldNameFastHash = fieldCopyFieldNameFastHashes[ fieldCopyFieldNameIdx ];

            uint64_t curRecordFieldIdx;

            curRecordFieldIdx = fieldCopyFieldToExistingFieldIdxs[ fieldCopyFieldNameIdx ];


            // Find the local record index for this referenced field
            uint64_t refedFieldFastHash;

            refedFieldFastHash = copySourceFieldNameFastHashes[ fieldCopyFieldNameIdx ];

            size_t refedRecordFieldIdx;

            refedRecordFieldIdx = eagleset_positiveunique64_addldata_map_get_addl_data_for_number( existingRecordFieldHashToIdxMap, refedFieldFastHash );

            if ( unlikely(refedRecordFieldIdx == EAGLESET_NO_RESULT_SENTINAL ) )
            {
                // Tried to copy from a NULL field

                if ( likely( curRecordFieldIdx != EAGLESET_NO_RESULT_SENTINAL ) )
                {
                    // results in a field remove
                    removedFieldIdxs[ numRemovedFieldIdxs++ ] = curRecordFieldIdx;
                    fieldUpdateActions[ curRecordFieldIdx ] = FIELD_UPDATE_ACTION_WAS_REMOVE;
                }

                continue; // onto the next field, we go!

            }

            hashed_sized_ptr_t *refedFieldPtr;

            refedFieldPtr = & HASHED_SIZED_PTR_LIST_ITEM( oldFields, refedRecordFieldIdx );

            sized_ptr_t  *refedFieldData;

            refedFieldData = (sized_ptr_t *) refedFieldPtr;

            if ( likely(curRecordFieldIdx != EAGLESET_NO_RESULT_SENTINAL ) )
            {
                /* Updating an existing field */
                updatedFields[curRecordFieldIdx] = _eagletable_fields_create_new_field_with_hashes( thisFieldCopyFieldNameFastHash,
                            *refedFieldData, refedFieldPtr->ptrMultiHash
                );
                fieldUpdateActions[ curRecordFieldIdx ] = FIELD_UPDATE_ACTION_WAS_CHANGE;
                numChangedFields++;

            }
            else
            {
                // Adding new field
                addedFields[numAddedFields++] = _eagletable_fields_create_new_field_with_hashes( thisFieldCopyFieldNameFastHash,
                            *refedFieldData, refedFieldPtr->ptrMultiHash
                );
                /* Update existing field */
            }

        } // for each field copy

    } // Block marker for field copy process


    // Allocate the new stuff
    uint64_t            *newFieldNameFastHashPositions;
    size_t               newNumFields;

    newNumFields = numOldFields + numAddedFields - numRemovedFieldIdxs;

    newFieldNameFastHashPositions = je_malloc( sizeof(uint64_t) * newNumFields );

    hashed_sized_ptr_t_list   newFields;
    newFields = hashed_sized_ptr_t_list_alloc( newNumFields );

    uint32_t sourceFieldIdx = 0;
    uint32_t destFieldIdx = 0;

    _FieldUpdate_ChangedFields **changedFieldsByIndex;
    uint32_t              *numChangedFieldsByIndex;


    size_t numLeftFields;

    numLeftFields = U64_LIST_SIZE( allLeftFieldNameFastHashes );

    // TODO: We should just allocate these on an expanding basis maybe, this is a lot of memory to allocate for every row
    size_t sizeForNumChanged;
    sizeForNumChanged = align_size64( sizeof(uint32_t) * numIndexesOffset ); // Keep alignment, 50% chance we offset it by 4, so just pad the end.

    char *dataPtr = je_malloc( sizeof(_FieldUpdate_ChangedFields *) * numIndexesOffset + // changedFieldsByIndex
                               sizeForNumChanged + // numChangedFieldsByIndex
                               sizeof(_FieldUpdate_ChangedFields) * numIndexesOffset * (numLeftFields) // Data enough for every change to be indexed. One deterministic allocation.
    );

    changedFieldsByIndex = (_FieldUpdate_ChangedFields **) dataPtr;
    dataPtr += sizeof(_FieldUpdate_ChangedFields *) * numIndexesOffset;

    numChangedFieldsByIndex = (uint32_t *) dataPtr;
    dataPtr += sizeForNumChanged;

    size_t blockSize;

    blockSize = sizeof(_FieldUpdate_ChangedFields) * (numLeftFields);

    // TODO: Remove this offset nonsense, or understand why it started
    for ( uint32_t i=0; i < numIndexesOffset; i++ )
    {
        changedFieldsByIndex[i] = (_FieldUpdate_ChangedFields*)dataPtr;
        dataPtr += blockSize;
    }

    memset(numChangedFieldsByIndex, 0x0, sizeForNumChanged);

    // Iterate through all the fields on the record, and copy what hasn't changed into the same positions

    for ( sourceFieldIdx=0; sourceFieldIdx < numOldFields; sourceFieldIdx ++ )
    {
        _FieldUpdateAction actionTaken;

        actionTaken = fieldUpdateActions[ sourceFieldIdx ];

        if ( likely(actionTaken == FIELD_UPDATE_ACTION_WAS_NONE ) )
        {
            // No change, copy the field as-is
            newFieldNameFastHashPositions[ destFieldIdx ] = oldFieldNameFastHashPositions[ sourceFieldIdx ];

            HASHED_SIZED_PTR_LIST_ITEM( newFields, destFieldIdx ) = HASHED_SIZED_PTR_LIST_ITEM( oldFields, sourceFieldIdx );

            destFieldIdx++;

            continue;
        }
        size_t indexNum;

        indexNum = eagleset_positiveunique64_addldata_map_get_addl_data_for_number( indexedFastHashesToOffsetIndexNum, oldFieldNameFastHashPositions[ sourceFieldIdx ] );

        if ( unlikely(actionTaken == FIELD_UPDATE_ACTION_WAS_REMOVE ) )
        {

            if ( likely(indexNum != EAGLESET_NO_RESULT_SENTINAL ) )
            {
                // We removed an indexed field. so mark it going from old -> NULL
                uint32_t numChangedFieldsByThisIndex;

                numChangedFieldsByThisIndex = numChangedFieldsByIndex[ indexNum ];

                _FieldUpdate_ChangedFields *changedFieldsSlotPtr;

                changedFieldsSlotPtr = & changedFieldsByIndex[ indexNum ][ numChangedFieldsByThisIndex ];

                changedFieldsSlotPtr->oldField = & HASHED_SIZED_PTR_LIST_ITEM( oldFields, sourceFieldIdx );
                changedFieldsSlotPtr->newField = NULL;

                numChangedFieldsByThisIndex++;

                numChangedFieldsByIndex[ indexNum ] = numChangedFieldsByThisIndex;
            }

            // Removed the field, we will skip this source item in the field copy
            continue;
        }
        // else, WE ARE IN FIELD_UPDATE_ACTION_WAS_CHANGE

        // Copy the field name fast hashes, and load the updated field we generated earlier into the new fields slot
        newFieldNameFastHashPositions[ destFieldIdx ] = oldFieldNameFastHashPositions[ sourceFieldIdx ];
        HASHED_SIZED_PTR_LIST_ITEM( newFields, destFieldIdx ) = updatedFields[ sourceFieldIdx ];

        fieldPtrsToFree[ numFieldPtrsToFree++ ] = HASHED_SIZED_PTR_LIST_ITEM_PTR( oldFields, sourceFieldIdx);


        // We changed the value. Check if it was an indexed field:


        if ( indexNum != EAGLESET_NO_RESULT_SENTINAL ) // What about 0 for the original Offset case? Can we remove that? Is this the 5th comment on the matter, or what?
        {
            // We changed an indexed field. Generate our before-and-after records.
            uint32_t numChangedFieldsByThisIndex;

            numChangedFieldsByThisIndex = numChangedFieldsByIndex[ indexNum ];

            _FieldUpdate_ChangedFields *changedFieldsSlotPtr;

            changedFieldsSlotPtr = & changedFieldsByIndex[ indexNum ][ numChangedFieldsByThisIndex ];

            changedFieldsSlotPtr->oldField = & HASHED_SIZED_PTR_LIST_ITEM( oldFields, sourceFieldIdx );
            changedFieldsSlotPtr->newField = & HASHED_SIZED_PTR_LIST_ITEM( newFields, destFieldIdx );

            numChangedFieldsByThisIndex++;

            numChangedFieldsByIndex[ indexNum ] = numChangedFieldsByThisIndex;

        }

        destFieldIdx++; // Completed a dest field, move onto next slot

    }

    // NOTE: At this point, we have copied all of the existing fields and record info, and generated the changeset members for updated fields.
    //          We need to add the new fields, and generate any additions into indexes

    for ( uint32_t addedFieldIdx=0; addedFieldIdx < numAddedFields; addedFieldIdx++ )
    {
        EagleTableRecord_Field *newFieldPtr;

        uint64_t thisFieldKeyHash;

        // Grab a reference to our local stack data
        newFieldPtr = & addedFields[ addedFieldIdx ];

        // Grab key hash off the item
        thisFieldKeyHash = newFieldPtr->keyFastHash;

        newFieldNameFastHashPositions[ destFieldIdx ] = thisFieldKeyHash;

        // And load it into the allocated fields slot
        memcpy ( & HASHED_SIZED_PTR_LIST_ITEM( newFields, destFieldIdx ), newFieldPtr, sizeof(EagleTableRecord_Field) );

        size_t indexNum;

        indexNum = eagleset_positiveunique64_addldata_map_get_addl_data_for_number( indexedFastHashesToOffsetIndexNum, thisFieldKeyHash );

        destFieldIdx++;

        if ( unlikely(indexNum == EAGLESET_NO_RESULT_SENTINAL ) )
            continue; // No index to worry about

        // We added an indexed field. Our changeset is NULL -> new
        uint32_t numChangedFieldsByThisIndex;

        numChangedFieldsByThisIndex = numChangedFieldsByIndex[ indexNum ];

        _FieldUpdate_ChangedFields *changedFieldsSlotPtr;

        changedFieldsSlotPtr = & changedFieldsByIndex[ indexNum ][ numChangedFieldsByThisIndex ];

        changedFieldsSlotPtr->oldField = NULL;
        changedFieldsSlotPtr->newField = & HASHED_SIZED_PTR_LIST_ITEM( newFields, destFieldIdx );

        numChangedFieldsByThisIndex++;

        numChangedFieldsByIndex[ indexNum ] = numChangedFieldsByThisIndex;

    }

    newNumFields = destFieldIdx;

    if ( unlikely( newNumFields == 0 ) )
    {
        fprintf(stderr, "BAD: Removed all fields on the record, leaving a dangling record... we should delete the record?\n");
    }

    // free temp data we created

    eagleset_positiveunique64_addldata_map_destroy( existingRecordFieldHashToIdxMap );

    // Shrink our data to needed size.

    newFields.numItems = newNumFields;

    newRecord.fieldNameFastHashPositions = newFieldNameFastHashPositions;
    newRecord.fields = newFields;

    *outChangedFieldsByIndex    = changedFieldsByIndex;
    *outNumChangedFieldsByIndex = numChangedFieldsByIndex;


    if ( unlikely(numFieldPtrsToFree == 0 ) )
    {
        je_free(fieldPtrsToFree);
        *outFieldPtrsToFree = (sized_ptr_t) {0};
    }
    else
    {
        *outFieldPtrsToFree = sized_ptr_t_create( fieldPtrsToFree, numFieldPtrsToFree );
    }

    return newRecord;

}

size_t eagletable_update_records_by_ids(EagleTable *table, record_id_t_list recordIds, EagleTable_UpdateInfo *updateInfo)
{
    size_t numRecordsUpdated = 0;

    uint64_t thisRecordIdx;

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely( numRecordIds == 0 ) ) // We already check this in EagleDB, but be extra sure I guess
        return 0;

    size_t allRelevantIndexesSize;

    EagleTableIndex **allRelevantIndexesOffset;

// MARK updates


    uint64_t_list allLeftFieldNameFastHashes;
    allLeftFieldNameFastHashes = updateInfo->allLeftFieldNameFastHashes;

    EagleSet_PositiveUnique64Map *allLeftFieldNameFastHashesMap;

    allLeftFieldNameFastHashesMap = eagleset_positiveunique64_map_create( U64_LIST_ALL( allLeftFieldNameFastHashes), U64_LIST_SIZE( allLeftFieldNameFastHashes ) );

    uint64_t *indexFieldHashesOffset;

    allRelevantIndexesOffset = eagletable_get_all_relevant_indexes_and_fasthashes_offset(table, allLeftFieldNameFastHashesMap, &indexFieldHashesOffset, &allRelevantIndexesSize);

    EagleSet_PositiveUnique64_AddlDataMap *indexedFastHashesToOffsetIndexNum; // Access with current field key

    {
        // Do this in a separate context block so we can reclaim indexPositionArr right away
        size_t indexPositionArr [ allRelevantIndexesSize ];

        for ( uint32_t i=0; i < allRelevantIndexesSize; i++ )
        {
            indexPositionArr[i] = i;
        }


        indexedFastHashesToOffsetIndexNum = eagleset_positiveunique64_addldata_map_create( indexFieldHashesOffset, allRelevantIndexesSize, indexPositionArr );
    }

    eagleset_positiveunique64_map_destroy( allLeftFieldNameFastHashesMap ); // We don't need this map anymore


    EagleSchema_Field_Type leftFieldTypes [ U64_LIST_SIZE(allLeftFieldNameFastHashes) ];

    eagletable_schema_get_field_types( table, allLeftFieldNameFastHashes, leftFieldTypes );

    sized_ptr_t fieldPtrsToFree;

    _FieldUpdate_ChangedFields **changedFieldsByIndex;
    uint32_t                    *numChangedFieldsByIndex;

    // TODO: TEMP TEST

    Eagle_DelayedFree_Queue *delayedFreeQueue;

    delayedFreeQueue = table->delayedFreeQueue;


    for ( size_t recordIdIdx = 0; recordIdIdx < RECORD_ID_LIST_SIZE(recordIds); recordIdIdx++ )
    {
        _main_loop_start: // So we can continue without incrementing recordIdIdx


        record_id_t recordId;

        recordId = RECORD_ID_LIST_ITEM(recordIds, recordIdIdx );

        if ( unlikely( recordId == 0 ) )
        {
            continue;
        }


        HashItem *oldRecordItem;

        oldRecordItem = eagletable_get_record_item_by_id( table, recordId );

        if ( unlikely( oldRecordItem == NULL ) )
        {
            continue;
        }

        EagleTableRecord *oldRecordPtr;

        oldRecordPtr = (EagleTableRecord *) oldRecordItem->data;

        EagleTableRecord newRecord;

        newRecord = eagletable_record_recreate_with_new_fields( oldRecordPtr, updateInfo, indexedFastHashesToOffsetIndexNum, allRelevantIndexesSize, leftFieldTypes,
                         & fieldPtrsToFree, &changedFieldsByIndex, &numChangedFieldsByIndex );

        for ( size_t relevantIndexIdx = 1; relevantIndexIdx < allRelevantIndexesSize; relevantIndexIdx++ )
        {
            uint32_t numChangedFieldsByThisIndex;

            numChangedFieldsByThisIndex = numChangedFieldsByIndex[ relevantIndexIdx ];

            if ( unlikely(numChangedFieldsByThisIndex == 0 ) )
                continue;

            EagleTableIndex *relevantIndex;

            relevantIndex = allRelevantIndexesOffset[ relevantIndexIdx ];

            _FieldUpdate_ChangedFields *changedFieldsAtThisIndex;

            changedFieldsAtThisIndex = changedFieldsByIndex[ relevantIndexIdx ];

            EagleTableIndex_Type relevantIndexType;

            relevantIndexType = relevantIndex->indexType;

            switch ( relevantIndexType )
            {
                case EAGLETABLE_INDEX_TYPE_BYTES:
                {
                    EagleTableIndex_Bytes *bytesIndex;

                    bytesIndex = AS_EAGLETABLE_INDEX_BYTES( relevantIndex );

                    for ( uint32_t changedFieldIdx = 0; changedFieldIdx < numChangedFieldsByThisIndex; changedFieldIdx++ )
                    {
                        _FieldUpdate_ChangedFields *theseChangedFieldsPtr;
                        theseChangedFieldsPtr = & changedFieldsAtThisIndex[ changedFieldIdx ];

                        EagleTableRecord_Field *oldField;

                        oldField = theseChangedFieldsPtr->oldField;

                        if ( unlikely(oldField == NULL ) )
                        {
                            continue; // No index to remove
                        }

                        HashItem *removedItem;

                        removedItem = chainmap_remove_by_hashes_and_uint_value( bytesIndex->valueToIdsMap, oldField->ptrMultiHash, recordId );

                        if ( unlikely(removedItem == NULL ) )
                        {
                            pt_print_stderr( PT_STATSTR("Notice: Failed to remove indexed item from chainmap! This could be a detected collision, and will be resolved if so.\n") );
                            continue;
                        }

                        eagle_delayedfree( delayedFreeQueue, removedItem, je_free, 15 ); // delay free this chain item

                    }

                    break;

                } // case bytes index

                case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
                case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
                case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
                {

                    EagleTableIndex_Numeric64 *numericIndex;

//                    EagleRBTree_unsigned *valueToIdsTreeSigned;

                    numericIndex = AS_EAGLETABLE_INDEX_NUMERIC64( relevantIndex );

                    for ( uint32_t changedFieldIdx = 0; changedFieldIdx < numChangedFieldsByThisIndex; changedFieldIdx++ )
                    {
                        _FieldUpdate_ChangedFields *theseChangedFieldsPtr;
                        theseChangedFieldsPtr = & changedFieldsAtThisIndex[ changedFieldIdx ];

                        EagleTableRecord_Field *oldField;

                        oldField = theseChangedFieldsPtr->oldField;

                        if ( unlikely(oldField == NULL ) )
                        {
                            continue; // No index to remove
                        }


                        bool valueWasNull;
                        bool valueSuccessfullyConverted;

                        if ( relevantIndexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT )
                        {
                            double oldValue;
                            oldValue = *( (double*)oldField->ptr);
                            eagle_rbtree_remove_float( numericIndex->tree.valueToIdsTreeFloat, oldValue, recordId );
                        }
                        else
                        {
                            uint64_t oldValue;
                            oldValue = *( (uint64_t*)oldField->ptr);

                            if ( relevantIndexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED )
                            {
                                eagle_rbtree_remove_unsigned( numericIndex->tree.valueToIdsTreeUnsigned, oldValue, recordId );
                            }
                            else
                            {
                                eagle_rbtree_remove_signed( numericIndex->tree.valueToIdsTreeSigned, (int64_t) oldValue, recordId );
                            }
                        }

                    } // for each changed field

                    break;
                } // Case numeric index

                default:

                    fprintf(stderr, "Unknown index type %d\n", relevantIndexType );
                    break;

            } // switch on index type

        } // for each relevant index

    // MARK SPOT

        HashItem *newItem;

        Multi64Hashes newHashes = { .fastHash = recordId, .xxHash={0}, .sourceSize = sizeof(record_id_t) };

        newItem = hashitem_create_with_hashes( sized_ptr_t_create( & newRecord, sizeof(EagleTableRecord) ), newHashes );

        bool successfulSwap;

        successfulSwap = hashmap_swap_item_by_olditem( table->records, oldRecordItem, newItem );

        if ( unlikely( ! successfulSwap ) )
        {
            // If we failed to swap, one of two things occured:
            //  1. The record was deleted between our original fetch and our attempted swap
            //  2. The record object was swapped (another update) between our original fetch and attempted swap
            //
            //      If #1, just log it and abort.
            //      If #2, Clear/free all of our generated updates on this record, and start the loop over. Generate from a fresh fetch
            //
            //
            //    Somebody always wins, so there isn't a deadlock consideration.
            //
            //  This makes updating atomic.
            HashItem *freshOldItem;

            freshOldItem = hashmap_find_item_by_fast_hash( table->records, recordId );

            if ( unlikely(freshOldItem != NULL ) )
            {
                // Somebody updated this record while we were updating it... so we need to free our generated fields and retry
                je_free(newItem);
                je_free(newRecord.fieldNameFastHashPositions);

                // TODO: free our generated field data as well, not just the outer pointer.
                je_free(newRecord.fields.items);

                pt_print_stderr( PT_STATSTR("Failed to swap record during update on table "), PT_SIZED_PTR(HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName)), PT_STATSTR("! record _id="), PT_UINT64(recordId ), PT_STATSTR( " changed since fetch! Backing off a bit, refetching, and performing update on newest fields...\n") );

                //if ( recordIdIdx + 10 < numRecordIds )
                    usleep( 1000 + (750 * (rand() % 5) ) ); // Perform a short sleep, assuming related records are being updated elsewhere right now, to stagger us a bit and reduce churn


                goto _main_loop_start; // Try again on the same record id
            }

            // We could try searching for it by id, but that means something
            pt_print_stderr( PT_STATSTR("Failed to swap record during update! id="), PT_UINT64( recordId ), PT_STATSTR(" no longer found in DB (deleted?)\n"));
            je_free(newItem);
            je_free(changedFieldsByIndex);
            continue;
        }

        eagle_delayedfree( delayedFreeQueue, oldRecordPtr->fieldNameFastHashPositions, je_free, 10 );
        eagle_delayedfree( delayedFreeQueue, oldRecordPtr->fields.items, je_free, 21 );
        eagle_delayedfree( delayedFreeQueue, oldRecordItem, je_free, 32 );

//        memcpy(oldRecordPtr, & newRecord, sizeof(EagleTableRecord) ); // Just flat overwrite the fields without a care in the world for concurrency :) - Swap instead. Done.

        // Now, add back this record to the new indexes
        for ( size_t relevantIndexIdx = 1; relevantIndexIdx < allRelevantIndexesSize; relevantIndexIdx++ )
        {
            uint32_t numChangedFieldsByThisIndex;

            numChangedFieldsByThisIndex = numChangedFieldsByIndex[ relevantIndexIdx ];

            if ( unlikely(numChangedFieldsByThisIndex == 0 ) )
                continue;

            EagleTableIndex *relevantIndex;

            relevantIndex = allRelevantIndexesOffset[ relevantIndexIdx ];

            _FieldUpdate_ChangedFields *changedFieldsAtThisIndex;

            changedFieldsAtThisIndex = changedFieldsByIndex[ relevantIndexIdx ];

            EagleTableIndex_Type relevantIndexType;

            relevantIndexType = relevantIndex->indexType;

            switch ( relevantIndexType )
            {
                case EAGLETABLE_INDEX_TYPE_BYTES:
                {
                    EagleTableIndex_Bytes *bytesIndex;

                    bytesIndex = AS_EAGLETABLE_INDEX_BYTES( relevantIndex );

                    for ( uint32_t changedFieldIdx = 0; changedFieldIdx < numChangedFieldsByThisIndex; changedFieldIdx++ )
                    {
                        _FieldUpdate_ChangedFields *theseChangedFieldsPtr;
                        theseChangedFieldsPtr = & changedFieldsAtThisIndex[ changedFieldIdx ];

                        EagleTableRecord_Field *newField;

                        newField = theseChangedFieldsPtr->newField;

                        if ( unlikely(newField == NULL ) )
                        {
                            continue; // No index to add
                        }

                        HashItem *newItem;
                        newItem = hashitem_create_with_hashes( sized_ptr_t_create( & recordId, sizeof(record_id_t) ), newField->ptrMultiHash );

                        chainmap_insert_item( bytesIndex->valueToIdsMap, newItem );

                    }

                    break;

                } // case bytes index

                case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
                case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
                case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:
                {

                    EagleTableIndex_Numeric64 *numericIndex;

//                    EagleRBTree_unsigned *valueToIdsTreeSigned;

                    numericIndex = AS_EAGLETABLE_INDEX_NUMERIC64( relevantIndex );

                    for ( uint32_t changedFieldIdx = 0; changedFieldIdx < numChangedFieldsByThisIndex; changedFieldIdx++ )
                    {
                        _FieldUpdate_ChangedFields *theseChangedFieldsPtr;
                        theseChangedFieldsPtr = & changedFieldsAtThisIndex[ changedFieldIdx ];

                        EagleTableRecord_Field *newField;

                        newField = theseChangedFieldsPtr->newField;

                        if ( unlikely(newField == NULL ) )
                        {
                            continue; // No index to remove
                        }


                        if ( relevantIndexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT )
                        {
                            double newValue;

                            newValue = *( (double*)newField->ptr );

                            eagle_rbtree_insert_float( numericIndex->tree.valueToIdsTreeFloat, newValue, recordId );
                        }
                        else if ( relevantIndexType == EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED )
                        {
                            uint64_t newValue; // TODO: Validate that this is sized correctly somewhere, so someone doesn't insert a string

                            newValue = *( (uint64_t*)newField->ptr);
                            // TODO: Resolve numericIndex->tree once?
                            eagle_rbtree_insert_unsigned( numericIndex->tree.valueToIdsTreeUnsigned, newValue, recordId );
                        }
                        else
                        {
                            int64_t newValue; // TODO: Validate that this is sized correctly somewhere, so someone doesn't insert a string

                            newValue = *( (int64_t*)newField->ptr);
                            eagle_rbtree_insert_signed( numericIndex->tree.valueToIdsTreeSigned, newValue, recordId );
                        }

                    } // for each changed field

                    break;
                } // Case numeric index

                default:

                    fprintf(stderr, "Unknown index type %d\n", relevantIndexType );
                    break;

            } // switch on index type

        } // for each relevant index

        numRecordsUpdated += 1;

        je_free(changedFieldsByIndex);

        void **fieldPtrsToFreeData;
        size_t numFieldPtrsToFree;

        numFieldPtrsToFree = SIZED_PTR_SIZE(fieldPtrsToFree);

        fieldPtrsToFreeData = SIZED_PTR_AS( fieldPtrsToFree, void**);

        /* Now, queue the old field data to free on delayed free */
        for ( uint32_t fieldPtrToFreeIdx = 0; fieldPtrToFreeIdx < numFieldPtrsToFree; fieldPtrToFreeIdx++ )
        {
            eagle_delayedfree( delayedFreeQueue, fieldPtrsToFreeData[ fieldPtrToFreeIdx ], je_free, 23 );
        }

        je_free(fieldPtrsToFreeData); // either NULL or valid


    } // for each record id

    size_t loadedChangedIndexes = 0;

    je_free( allRelevantIndexesOffset ); // This includes indexFieldHashesOffset

    eagleset_positiveunique64_addldata_map_destroy(indexedFastHashesToOffsetIndexNum);


    return numRecordsUpdated;
}


// Original batched update path, this version does batched updates. Does not support Calculations or later typees, is very manual, and doesn't play well with others.
//   
#if 0
EagleTableRecord_Fields eagletable_record_new_fields_copy_and_update(EagleTableRecord *oldRecordPtr, uint64_t_list updateFieldNameFastHashes, sized_ptr_t_list updateFieldValues, Multi64Hashes *updateFieldValueDataHashes, uint64_t *changedIndexedFieldHashes, size_t numChangedIndexedFieldHashes, hashed_sized_ptr_t ***outChangedIndexedFieldData, size_t *outNewNumFields)
{

    size_t numUpdateFields = SIZED_PTR_LIST_SIZE(updateFieldValues);

    if ( unlikely(numUpdateFields == 0 ) )
    {
        return oldRecordPtr->fields;
    }

    EagleTableRecord_Fields newFields;

    EagleTableRecord_Fields oldFields;

    EagleTableRecord oldRecord;

    oldRecord = *oldRecordPtr;
    oldFields = oldRecord.fields;

    size_t oldNumFields = HASHED_SIZED_PTR_LIST_SIZE(oldFields);

    ssize_t updateFieldIndexes[numUpdateFields];
    ssize_t recordFieldToUpdateField[oldNumFields];

    size_t  newFieldValueIdxs[numUpdateFields];


    for ( size_t i=0; i < numUpdateFields; i++)
        updateFieldIndexes[i] = -1;

    for ( size_t i=0; i < oldNumFields; i++ )
        recordFieldToUpdateField[i] = -1;


    hashed_sized_ptr_t **changedIndexedFieldData;

    char *changedIndexedFieldData_BlockPointer = NULL; // gcc requires this = NULL because it can't figure out numChangedIndexedFieldHashes gates the allocation and usage


    if ( numChangedIndexedFieldHashes > 0 )
    {
        changedIndexedFieldData = je_malloc( sizeof(hashed_sized_ptr_t*) * numChangedIndexedFieldHashes +
                                         sizeof(hashed_sized_ptr_t) * (numChangedIndexedFieldHashes * 2));

        *outChangedIndexedFieldData = changedIndexedFieldData;

        changedIndexedFieldData_BlockPointer = ((char*) changedIndexedFieldData) + sizeof(hashed_sized_ptr_t*) * numChangedIndexedFieldHashes;

    }
    else
        *outChangedIndexedFieldData = NULL;

//    memset(recordFieldToUpdateField, -1, oldRecord.numFields);
//    memset(updateFieldIndexes, -1, numUpdateFields);


    // TODO: Set difference of the known record hashes to field index for faster results?
    for( ssize_t i=0; i < oldNumFields; i++ )
    {
        EagleTableRecord_Field oldField = HASHED_SIZED_PTR_LIST_ITEM(oldFields, i);

        for ( ssize_t updateFieldIdx=0; updateFieldIdx < numUpdateFields; updateFieldIdx++ )
        {
            if ( U64_LIST_ITEM(updateFieldNameFastHashes, updateFieldIdx ) == HASHED_SIZED_PTR_HASH_KEY(oldField) )
            {
                updateFieldIndexes[ updateFieldIdx ] = (ssize_t)i;
                recordFieldToUpdateField[i] = updateFieldIdx;
                break;
            }
        }
    }

    size_t numNewFields = 0;
    size_t numRemoveFields = 0;

    for ( size_t i=0; i < numUpdateFields; i++ )
    {
        if ( SIZED_PTR_LIST_ITEM_SIZE( updateFieldValues, i ) == 0 )
        {
            numRemoveFields += 1;
        }

        else if ( updateFieldIndexes[i] == -1 )
        {
            newFieldValueIdxs[numNewFields] = i;

            numNewFields += 1;
        }



    }

    size_t totalNumFields = numNewFields + oldNumFields - numRemoveFields;


    // allocate all fields
    newFields = hashed_sized_ptr_t_list_alloc(totalNumFields);

    EagleTableRecord_Field tmpField;

    tmpField = HASHED_SIZED_PTR_NULL;

    size_t newFieldIdx = 0;

    // Track old and new fields so we remove any that are being nulled
    for(size_t oldFieldIdx=0; oldFieldIdx < oldNumFields; oldFieldIdx++)
    {

        ssize_t thisUpdateIdx;

        thisUpdateIdx = recordFieldToUpdateField[oldFieldIdx];

        if ( thisUpdateIdx == -1 )
        {
            // Same field as before, copy old pointers and related attributes
            HASHED_SIZED_PTR_LIST_ITEM(newFields, newFieldIdx) = HASHED_SIZED_PTR_LIST_ITEM(oldFields, oldFieldIdx);

//            memcpy(& HASHED_SIZED_PTR_LIST_ITEM(newFields, newFieldIdx), & HASHED_SIZED_PTR_LIST_ITEM(oldFields, oldFieldIdx), sizeof(hashed_sized_ptr_t));

            newFieldIdx++;

            continue;
        }

        sized_ptr_t thisUpdateFieldValue;
        size_t thisFieldValueSize;

        thisUpdateFieldValue = SIZED_PTR_LIST_ITEM( updateFieldValues, thisUpdateIdx );

        thisFieldValueSize = SIZED_PTR_SIZE(thisUpdateFieldValue);

        EagleTableRecord_Field *newField;


        if ( thisFieldValueSize == 0 )
        {
            // We are nulling the field, just skip it. Continue without incrementing newFieldIdx

            newField = & tmpField;

            newField->keyFastHash = U64_LIST_ITEM( updateFieldNameFastHashes, thisUpdateIdx );
            newField->ptrMultiHash = updateFieldValueDataHashes[ thisUpdateIdx ];

        }
        else
        {

            // Update this field with new data
            newField = & HASHED_SIZED_PTR_LIST_ITEM(newFields, newFieldIdx);


            size_t alignedFieldValueSize;

            alignedFieldValueSize = align_size64( thisFieldValueSize );

            newField->ptrSize = thisFieldValueSize;
            newField->ptr     = je_malloc(alignedFieldValueSize);

            memzero64(newField->ptr, alignedFieldValueSize);

            // Same key hash, copy in the new data hash
            newField->keyFastHash = U64_LIST_ITEM( updateFieldNameFastHashes, thisUpdateIdx );

            newField->ptrMultiHash = updateFieldValueDataHashes[ thisUpdateIdx ];
//            memcpy( & newField->ptrMultiHash, & updateFieldValueDataHashes[ thisUpdateIdx ], sizeof(Multi64Hashes) );


            // TODO: Need to late-free the old field ptr we are replacing

            // TODO: can we Align this from all clients for the copy portion? We already zero above for alignment
            memcpy(newField->ptr, SIZED_PTR_AS(thisUpdateFieldValue, char*), thisFieldValueSize);


        }

        // Check if this field is an indexed field, and if so add the old value to our return
        for ( uint32_t thisChangedIndexHashIdx=0; thisChangedIndexHashIdx < numChangedIndexedFieldHashes; thisChangedIndexHashIdx++ )
        {
            uint64_t thisChangedIndexHash = changedIndexedFieldHashes[ thisChangedIndexHashIdx ];
            if ( thisChangedIndexHash == newField->keyFastHash )
            {
                EagleTableRecord_Field oldField = HASHED_SIZED_PTR_LIST_ITEM(oldFields, oldFieldIdx);
                changedIndexedFieldData[thisChangedIndexHashIdx] = (hashed_sized_ptr_t*)changedIndexedFieldData_BlockPointer;
                changedIndexedFieldData_BlockPointer += sizeof(hashed_sized_ptr_t) * 2;

                // Copy the hashed_sized_ptr_t back
                changedIndexedFieldData[thisChangedIndexHashIdx][0] = oldField;
                changedIndexedFieldData[thisChangedIndexHashIdx][1] = *newField;
//                memcpy( &changedIndexedFieldData[thisChangedIndexHashIdx][0], &oldField, sizeof(hashed_sized_ptr_t) );
 //               memcpy( &changedIndexedFieldData[thisChangedIndexHashIdx][1], newField, sizeof(hashed_sized_ptr_t) );
            }
        }

/*        if ( unlikely(fieldValueSizes[i] < 8 )) //64-bit alignment
        {
            memset( curDataBlockPtr, 0x0, 8 - fieldValueSizes[i] );
            curDataBlockPtr += (8 - fieldValueSizes[i]);
        }
*/
        //ret.fieldValues[i] = fieldValues[i];


        // We added the field, increment newFieldIdx, unless we are nulling the field, then skip
        if ( likely(thisFieldValueSize != 0 ) )
            newFieldIdx++;
    }

    // Add any new fields we may need
    size_t curFieldIdx = newFieldIdx;

    for ( uint32_t i=0; i < numNewFields; i++, curFieldIdx++ )
    {
        size_t thisUpdateIdx;
        size_t thisUpdateSize;

        sized_ptr_t thisUpdateFieldValue;

        thisUpdateIdx = newFieldValueIdxs[i];

        thisUpdateFieldValue = SIZED_PTR_LIST_ITEM( updateFieldValues, thisUpdateIdx );

        thisUpdateSize = SIZED_PTR_SIZE(thisUpdateFieldValue);

        EagleTableRecord_Field *newField;

        newField = & HASHED_SIZED_PTR_LIST_ITEM( newFields, curFieldIdx );

        newField->keyFastHash = U64_LIST_ITEM(updateFieldNameFastHashes, thisUpdateIdx );
        newField->ptrMultiHash = updateFieldValueDataHashes[ thisUpdateIdx ];
//        memcpy( & newField->ptrMultiHash, & updateFieldValueDataHashes[ thisUpdateIdx ], sizeof(Multi64Hashes) );

        size_t alignedUpdateSize;

        alignedUpdateSize = align_size64( thisUpdateSize );
        newField->ptrSize = thisUpdateSize;
        newField->ptr = je_malloc(alignedUpdateSize);

        memcpy( newField->ptr, SIZED_PTR_AS(thisUpdateFieldValue, char*), thisUpdateSize );

        // Check if this field is an indexed field, and if so add the old value to our return
        //   NOTE: This will never intersect with our loop above: existing vs new value
        for ( size_t thisChangedIndexHashIdx=0; thisChangedIndexHashIdx < numChangedIndexedFieldHashes; thisChangedIndexHashIdx++ )
        {
//            printf("SECOND LOOP\n");
            uint64_t thisChangedIndexHash = changedIndexedFieldHashes[ thisChangedIndexHashIdx ];
            if ( thisChangedIndexHash == newField->keyFastHash )
            {
                changedIndexedFieldData[thisChangedIndexHashIdx] = (hashed_sized_ptr_t*)changedIndexedFieldData_BlockPointer;
                changedIndexedFieldData_BlockPointer += sizeof(hashed_sized_ptr_t) * 2;

                // The old value didn't exist, so set an empty field data here

                changedIndexedFieldData[thisChangedIndexHashIdx][0] = HASHED_SIZED_PTR_NULL;

//                memcpy(& changedIndexedFieldData[thisChangedIndexHash][0], & HASHED_SIZED_PTR_NULL, sizeof(hashed_sized_ptr_t) );
//                SIZED_PTR_SIZE(changedIndexedFieldData[thisChangedIndexHash][0]) = 0;
//                SIZED_PTR(changedIndexedFieldData[thisChangedIndexHash][0]) = NULL;;

                // Copy new value in the new slot

                changedIndexedFieldData[thisChangedIndexHashIdx][1] = *newField;

//                memcpy( & changedIndexedFieldData[thisChangedIndexHash][1], newField, sizeof(EagleTableRecord_Field) );
//                memcpy( SIZED_PTR_AS(changedIndexedFieldData[thisChangedIndexHash][1], char*), SIZED_PTR_AS(thisUpdateFieldValue, char*), thisUpdateSize);
//                SIZED_PTR_SIZE( changedIndexedFieldData[thisChangedIndexHash][1] ) = thisUpdateSize;

            }
        }
    }

    *outNewNumFields = oldNumFields + numNewFields;

    return newFields;
}


// Original batched update path, this version does batched updates. Does not support Calculations or later typees, is very manual, and doesn't play well with others.
size_t eagletable_update_records_by_ids__old_batched(EagleTable *table, record_id_t_list recordIds, uint64_t_list updateFieldNameFastHashes, sized_ptr_t_list updateFieldValues)
{
    size_t numRecordsUpdated = 0;

    size_t numUpdateFields;

    numUpdateFields = SIZED_PTR_LIST_SIZE(updateFieldValues);

    uint64_t thisRecordIdx;

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely( numRecordIds == 0  || numUpdateFields == 0 ) )
        return 0;

    size_t numIndexes;

    EagleTableIndex **allIndexes;

    numIndexes = table->numIndexes;

    uint64_t indexFieldHashes[numIndexes];

    allIndexes = eagletable_get_all_indexes_and_fasthashes(table, indexFieldHashes);

    uint64_t *changedIndexedFieldHashes;
    size_t numChangedIndexedFieldHashes;

    changedIndexedFieldHashes = eagleset_positiveunique64_intersect_list(indexFieldHashes, numIndexes, U64_LIST_ALL(updateFieldNameFastHashes), U64_LIST_SIZE(updateFieldNameFastHashes), &numChangedIndexedFieldHashes);

//    je_free( indexFieldHashes ); // TODO: Refactor this to just be an attribute instead of calculated

    size_t loadedChangedIndexes = 0;

    Eagle_DelayedFree_Queue *delayedFreeQueue;

    delayedFreeQueue = table->delayedFreeQueue;


    Multi64Hashes updateFieldValueDataHashes[numUpdateFields];

    for ( size_t i=0; i < numUpdateFields; i++ )
        calculate_multi_hashes( SIZED_PTR_LIST_ITEM(updateFieldValues, i), & updateFieldValueDataHashes[i] );


    // +1 for if there are no changed indexes, this still works
    EagleTableIndex *changedIndexes[ numChangedIndexedFieldHashes + 1 ];


    // We don't know if these are bytes indexes (optimized) or not, so just allocate as if they all are bytes indexes
    size_t        indexToBucketSizes[numChangedIndexedFieldHashes + 1 ];

    uint64_t_list *indexToFastHashBucketsToRecordIds[numChangedIndexedFieldHashes + 1];
    size_t        *indexToFastHashBucketsToRecordIdsNumItems[numChangedIndexedFieldHashes + 1];

    Multi64Hashes **indexToFastHashBucketsToMultiDataHashes[numChangedIndexedFieldHashes + 1];
    size_t        *indexToFastHashBucketsToMultiDataHashesNumItems[numChangedIndexedFieldHashes + 1];
    size_t        *indexToFastHashBucketsToMultiDataHashesMaxItems[numChangedIndexedFieldHashes + 1];




    for( size_t i=0; i < numIndexes; i++ )
    {
        EagleTableIndex *thisIndex;

        thisIndex = allIndexes[i];

        for ( size_t j=0; j < numChangedIndexedFieldHashes; j++ )
        {
            if ( thisIndex->fieldNameFastHash == changedIndexedFieldHashes[j] )
            {
                changedIndexes[j] = thisIndex;
                loadedChangedIndexes += 1;

                if ( thisIndex->indexType == EAGLETABLE_INDEX_TYPE_BYTES )
                {
                    // note bucket size
                    indexToBucketSizes[j] = AS_EAGLETABLE_INDEX_BYTES(thisIndex)->valueToIdsMap->numBuckets;

                    // Create a bunch of uint64_t_list items to represent each bucket in the index hash, NULL by default.
                    indexToFastHashBucketsToRecordIds[j] = je_calloc( indexToBucketSizes[j], sizeof(uint64_t_list) );
                    indexToFastHashBucketsToRecordIdsNumItems[j] = je_calloc(indexToBucketSizes[j], sizeof(size_t));;

                    indexToFastHashBucketsToMultiDataHashes[j] = je_calloc(indexToBucketSizes[j], sizeof(Multi64Hashes*));
                    indexToFastHashBucketsToMultiDataHashesNumItems[j] = je_calloc(indexToBucketSizes[j], sizeof(size_t));
                    indexToFastHashBucketsToMultiDataHashesMaxItems[j] = je_calloc(indexToBucketSizes[j], sizeof(size_t));

                }
                else
                {
                    indexToBucketSizes[j] = 0;
                    indexToFastHashBucketsToRecordIdsNumItems[j] = NULL;
                    indexToFastHashBucketsToRecordIds[j] = NULL;
                    indexToFastHashBucketsToMultiDataHashes[j] = NULL;
                    indexToFastHashBucketsToMultiDataHashesNumItems[j] = NULL;
                    indexToFastHashBucketsToMultiDataHashesMaxItems[j] = NULL;
                }

                break;
            }
        }
        if ( loadedChangedIndexes >= numChangedIndexedFieldHashes )
            break;
    }


    // TODO: Combine these?
    EagleTableRecord_Fields *allNewFields;

    allNewFields = je_malloc( sizeof(EagleTableRecord_Fields) * numRecordIds );

    hashed_sized_ptr_t ***allChangedIndexedFieldData = je_malloc( sizeof( hashed_sized_ptr_t ** ) * numRecordIds);

    for ( thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++ )
    {
        EagleTableRecord *oldRecord;
        record_id_t recordId;

        EagleTableRecord_Fields newFields;
        size_t newNumFields;

        recordId = RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx );

        if ( unlikely(recordId == 0 ) )
        {
//            printf("ZERO RECORD ID\n");
            continue;
        }

        HashItem *oldRecordItem = NULL;

        oldRecordItem = hashmap_find_item_by_fast_hash( table->records, recordId);

        if ( unlikely(!oldRecordItem ) )
        {
            pt_print_stderr( PT_STATSTR("Notice: Delete2 tried to remove record _id="), PT_UINT64( recordId ), PT_STATSTR(" , but the work was already done!\n") );
            continue;
        }

        // This is a live copy, we are going to swap our new fields for the old fields
        oldRecord = (EagleTableRecord*) & oldRecordItem->data;

        hashed_sized_ptr_t **changedIndexedFieldData = NULL;

        //Multi64Hashes recordItemKeyHash = { .fastHash = recordId, .xxHash = {.low64=0, .high64=0}, .sourceSize=sizeof(record_id_t) };

        // Create copy of this record with updates/additions, and note what changed on indexed field
        newFields = eagletable_record_new_fields_copy_and_update(oldRecord, updateFieldNameFastHashes, updateFieldValues, updateFieldValueDataHashes, changedIndexedFieldHashes, numChangedIndexedFieldHashes, &changedIndexedFieldData, &newNumFields);



        allChangedIndexedFieldData[ thisRecordIdx ] = changedIndexedFieldData ;

        // Copy the new field from stack into heap
        allNewFields[thisRecordIdx] = newFields;
//        memcpy( & allNewFields[thisRecordIdx] , &newFields , sizeof(EagleTableRecord_Fields) );

        for ( size_t changedIndexedFieldDataIdx=0; changedIndexedFieldDataIdx < numChangedIndexedFieldHashes; changedIndexedFieldDataIdx++ )
        {
            hashed_sized_ptr_t *thisChangedIndexedFieldData = changedIndexedFieldData[ changedIndexedFieldDataIdx ];
            if ( HASHED_SIZED_PTR_SIZE(thisChangedIndexedFieldData[0]) == 0 )
                continue; // Old data was null, no need to remove from index (unless we have is null indexes, later)

            EagleTableIndex *thisIndex;

            thisIndex = changedIndexes[ changedIndexedFieldDataIdx ];

            switch(thisIndex->indexType)
            {
                case EAGLETABLE_INDEX_TYPE_BYTES:
                // Load our record id into the correct bucket for our associated hash. We are going to batch these per bucket

                    size_t bucketIdx = hash_to_bucket_idx( indexToBucketSizes[ changedIndexedFieldDataIdx ], HASHED_SIZED_PTR_HASH_DATA( thisChangedIndexedFieldData[0] ).fastHash );

                    uint64_t_list thisFastHashBucket;

                    thisFastHashBucket = indexToFastHashBucketsToRecordIds[ changedIndexedFieldDataIdx ][bucketIdx];

                    size_t *bucketCounts = indexToFastHashBucketsToRecordIdsNumItems[changedIndexedFieldDataIdx];

                    size_t curBucketCount = bucketCounts[bucketIdx];

                    if ( U64_LIST_SIZE(thisFastHashBucket) == 0 )
                    {
                        // indexToFastHashBucketsToRecordIdsNumItems[ changedIndexedFieldDataIdx ] = 0; //
                        // Guess that 1/4th of the data will be in here, we will expand if needed

                        indexToFastHashBucketsToRecordIds[ changedIndexedFieldDataIdx ][bucketIdx] = uint64_t_list_alloc( (numRecordIds >> 2) + 4 );

                        thisFastHashBucket = indexToFastHashBucketsToRecordIds[ changedIndexedFieldDataIdx ][bucketIdx];
                    }
                    else if ( curBucketCount + 2 >= U64_LIST_SIZE(thisFastHashBucket)  )
                    {
                        // Need to expand

                        size_t newBucketSize = U64_LIST_SIZE(thisFastHashBucket) << 1;
                        U64_LIST_SIZE(indexToFastHashBucketsToRecordIds[changedIndexedFieldDataIdx][bucketIdx]) = U64_LIST_SIZE(thisFastHashBucket) = newBucketSize;

                        U64_LIST_ALL(indexToFastHashBucketsToRecordIds[changedIndexedFieldDataIdx][bucketIdx]) = U64_LIST_ALL(thisFastHashBucket) = \
                            je_realloc(thisFastHashBucket.items, newBucketSize * sizeof(uint64_t));

                    }


                    U64_LIST_ITEM(thisFastHashBucket, curBucketCount) = recordId;
                    curBucketCount++;

                    indexToFastHashBucketsToRecordIdsNumItems[changedIndexedFieldDataIdx][bucketIdx] = curBucketCount;

                    size_t        maxCurrentHashes = indexToFastHashBucketsToMultiDataHashesMaxItems[ changedIndexedFieldDataIdx ] [ bucketIdx ];
                    size_t        numCurrentHashes = indexToFastHashBucketsToMultiDataHashesNumItems[ changedIndexedFieldDataIdx ] [ bucketIdx ];

                    if ( maxCurrentHashes == 0 )
                    {
                        maxCurrentHashes = indexToFastHashBucketsToMultiDataHashesMaxItems[ changedIndexedFieldDataIdx] [ bucketIdx ] = (numRecordIds >> 8) + 4;
                        indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ] [ bucketIdx ] = je_malloc( maxCurrentHashes * sizeof(Multi64Hashes) );
                    }
                    else if ( numCurrentHashes + 1 >= maxCurrentHashes )
                    {
                        // expand if we are getting close, even though we may not add it.
                        maxCurrentHashes <<= 2;
                        indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ] [ bucketIdx ] = je_realloc( indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ] [ bucketIdx ], maxCurrentHashes * sizeof(Multi64Hashes) );

                        indexToFastHashBucketsToMultiDataHashesMaxItems[ changedIndexedFieldDataIdx ] [ bucketIdx ] = maxCurrentHashes;
                    }

                    if ( numCurrentHashes == 0 )
                    {
                        // If we are the first, copy our value into the slot unconditionally
                        indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ] [bucketIdx ][0] = HASHED_SIZED_PTR_HASH_DATA( thisChangedIndexedFieldData[0]);
//                        memcpy( & indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ] [bucketIdx ][0], & HASHED_SIZED_PTR_HASH_DATA( thisChangedIndexedFieldData[0] ), sizeof(Multi64Hashes) );
                        numCurrentHashes += 1;
                        indexToFastHashBucketsToMultiDataHashesNumItems[ changedIndexedFieldDataIdx ] [ bucketIdx ] = numCurrentHashes;
                    }
                    else
                    {
                        // Check if we are already in the list
                        if ( multi64_in_list( HASHED_SIZED_PTR_HASH_DATA( thisChangedIndexedFieldData[0]), indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx] [ bucketIdx ], numCurrentHashes) )
                        {
                            // We are not in the list, append our value (we have already expanded if we needed to)
                            indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ] [bucketIdx ][numCurrentHashes] = HASHED_SIZED_PTR_HASH_DATA( thisChangedIndexedFieldData[0] );
//                            memcpy( & indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ] [bucketIdx ][numCurrentHashes], & HASHED_SIZED_PTR_HASH_DATA( thisChangedIndexedFieldData[0] ), sizeof(Multi64Hashes) );
                            numCurrentHashes += 1;
                            indexToFastHashBucketsToMultiDataHashesNumItems[ changedIndexedFieldDataIdx ] [ bucketIdx ] = numCurrentHashes;

                        }
                    }

                    break; // End BYTES index

            case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
            case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
            case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

                // TODO: Batch the numeric removals as well

                bool success ;
                success = eagletable_index_numeric64_remove(thisIndex, *( (sized_ptr_t*) & thisChangedIndexedFieldData[0]), recordId);

                if ( ! success )
                {
                    fprintf(stderr, "WARNING: Failed to remove numeric64 index for record id = %lu\n", recordId);
                    fflush(stderr);
                }

                break;
            }

        } // End iterating over changed indexes per record


    } // End iterating over all records

    // At this point, we are removed from all numeric64 indexes, have assembled a list of record ids to remove per bucket in bytes indexes,
    //    and are ready to batch remove from bytes index, then swap values


    for ( size_t changedIndexedFieldDataIdx=0; changedIndexedFieldDataIdx < numChangedIndexedFieldHashes; changedIndexedFieldDataIdx++ )
    {
        EagleTableIndex *thisIndex;

        thisIndex = changedIndexes[ changedIndexedFieldDataIdx ];

        // We only care about bytes index here
        if (thisIndex->indexType != EAGLETABLE_INDEX_TYPE_BYTES )
            continue;

        size_t indexBucketSize = indexToBucketSizes[changedIndexedFieldDataIdx];

        ChainMap *fieldIndexMap = AS_EAGLETABLE_INDEX_BYTES(thisIndex)->valueToIdsMap;

        for ( size_t bucketNum=0; bucketNum < indexBucketSize; bucketNum++ )
        {
            // Skip buckets where we have no ids to remove
            if ( likely(indexToFastHashBucketsToRecordIdsNumItems[changedIndexedFieldDataIdx][bucketNum] == 0 ) )
                continue;

            // Size our list of record ids appropriately
            U64_LIST_SIZE(indexToFastHashBucketsToRecordIds[ changedIndexedFieldDataIdx ] [ bucketNum ] ) = indexToFastHashBucketsToRecordIdsNumItems[ changedIndexedFieldDataIdx ] [ bucketNum ];

            Multi64Hashes *theseBucketHashes = indexToFastHashBucketsToMultiDataHashes[ changedIndexedFieldDataIdx ][ bucketNum ];
            size_t         numMultiHashes = indexToFastHashBucketsToMultiDataHashesNumItems[ changedIndexedFieldDataIdx ] [bucketNum];
            uint64_t_list  thisBucketRecordIds = indexToFastHashBucketsToRecordIds[ changedIndexedFieldDataIdx ] [ bucketNum ];


            HashItem **oldItemChains;
            size_t numOldItemChains;

            size_t *numItemsPerChain;

            oldItemChains = chainmap_remove_by_many_hashes_and_uint64_values( fieldIndexMap, bucketNum, theseBucketHashes, numMultiHashes, thisBucketRecordIds, &numOldItemChains, &numItemsPerChain );

            if ( numOldItemChains == 0 )
            {
                fprintf(stderr, "PROBABLY ERROR: NO CHAINS WERE REMOVED IN REMOVAL OF INDEXES\n");
            }

            else
            {

                for ( size_t chainNum=0; chainNum < numOldItemChains; chainNum++ )
                {
                    HashItem *curItem;
                    HashItem *nextItem;

                    curItem = oldItemChains[chainNum];

                    size_t itemsInChain;

                    itemsInChain = numItemsPerChain[chainNum];

                    do
                    {
                        nextItem = curItem->next;
                        eagle_delayedfree( delayedFreeQueue, curItem, je_free, 5 );
                        curItem = nextItem;

                        itemsInChain -= 1;
                    } while ( itemsInChain > 0 );
                }

                je_free(oldItemChains);
                je_free(numItemsPerChain);
            }


            // TODO: Free old items, free all this data we are using?
       }
    }

    // TODO: We need to check last modified or something to ensure that a record didn't get updated during our update,
    //          in which case we will override their changes potentially here.



    for ( thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++ )
    {
        record_id_t recordId;

        EagleTableRecord_Fields newFields;
        EagleTableRecord_Fields oldFields;

        recordId = RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx );

        if ( unlikely(recordId == 0 ) )
        {
//            printf("ZERO RECORD ID\n");
            continue;
        }

        newFields = allNewFields[ thisRecordIdx ];

        if ( unlikely( HASHED_SIZED_PTR_LIST_SIZE( newFields) == 0 ) )
        {
            fprintf(stderr, "Error: No new fields for record ID %lu  thisRecordIdx=%lu\n", recordId, thisRecordIdx );
            continue;
        }

        HashItem *oldRecordItem = NULL;

        // Fetch the latest item
        oldRecordItem = hashmap_find_item_by_fast_hash( table->records, recordId);

        if ( unlikely(!oldRecordItem ) )
        {
            pt_print_stderr( PT_STATSTR("Notice: Delete1 tried to remove record _id="), PT_UINT64( recordId ), PT_STATSTR(" , but the work was already done!\n") );
            continue;
        }

        // This is a live copy, we are going to swap our new fields for the old fields
        EagleTableRecord *oldRecordData = (EagleTableRecord*) & oldRecordItem->data;

        hashed_sized_ptr_t **changedIndexedFieldData = allChangedIndexedFieldData[ thisRecordIdx ];

        oldFields = oldRecordData->fields;

        // Free old fields on delayed free. Need to capture recordFieldToUpdateField

        for ( size_t changedIndexedFieldDataIdx=0; changedIndexedFieldDataIdx < numChangedIndexedFieldHashes; changedIndexedFieldDataIdx++ )
        {
            eagle_delayedfree( delayedFreeQueue, changedIndexedFieldData[ changedIndexedFieldDataIdx ][0].ptr, je_free, 5);
        }

        size_t numNewFields;

        numNewFields = HASHED_SIZED_PTR_LIST_SIZE( newFields );

        uint64_t *newFieldNameFastHashPositions;
        newFieldNameFastHashPositions = je_malloc(sizeof(uint64_t) * numNewFields );

        for ( size_t i=0; i < numNewFields; i++ )
        {
            newFieldNameFastHashPositions[i] = HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY(newFields, i);
        }

        uint64_t *oldFieldNameFastHashPositions;

        oldFieldNameFastHashPositions = oldRecordData->fieldNameFastHashPositions;

        // TODO: Needs to be atomic
        oldRecordData->fields = newFields;
        oldRecordData->fieldNameFastHashPositions = newFieldNameFastHashPositions;

        eagle_delayedfree( delayedFreeQueue, oldFieldNameFastHashPositions, je_free, 5 );

        bool indexError = false;


        for ( size_t changedIndexedFieldDataIdx=0; changedIndexedFieldDataIdx < numChangedIndexedFieldHashes; changedIndexedFieldDataIdx++ )
        {
            // Remove our old value from the indexes here
            hashed_sized_ptr_t *thisChangedIndexedFieldData = changedIndexedFieldData[ changedIndexedFieldDataIdx ];
            if ( thisChangedIndexedFieldData[1].ptrSize == 0 )
                continue; // New data is null, no need to add to index (unles we start indexing nulls)

            EagleTableIndex *thisIndex;

            thisIndex = changedIndexes[ changedIndexedFieldDataIdx ];

            eagletable_index_insert(thisIndex, *( (sized_ptr_t*) &thisChangedIndexedFieldData[1] ), recordId);

            // TODO: Trap failure to insert and revert record?
            bool indexError = false;

            if ( indexError == true)
                break;

        }

        if ( changedIndexedFieldData != NULL )
            je_free(changedIndexedFieldData); // Frees the ** and all the (copied) data therein

        if ( indexError == true)
        {
            printf("INDEX ERROR! NOT HANDLED\n");
            // TODO: Handle reverting changes, we need to move freeing the old fields down here

            // TODO: Not a very clean abort, swap back the old value.  We should abort earlier.
//            hashmap_swap_item_by_fasthash( table->records, recordId, oldRecordItem);

            //hashitem_destroy(newRecordItem);
            //je_free(newRecordItem);
        }
        else
        {
//            hashed_sized_ptr_t_list_free(oldFields);
            eagle_delayedfree( delayedFreeQueue, oldFields.items, je_free, 5 );
        }

        numRecordsUpdated++;

    }

    for ( size_t j=0; j < numChangedIndexedFieldHashes; j++ )
    {
        if ( indexToFastHashBucketsToRecordIds[j] == NULL )
            continue; // All will be empty  in this case


        size_t numBuckets = indexToBucketSizes[ j ];

        for ( size_t thisBucket=0; thisBucket < numBuckets; thisBucket++ )
        {
            if ( U64_LIST_SIZE(indexToFastHashBucketsToRecordIds[j][thisBucket]) > 0 )
                je_free(indexToFastHashBucketsToRecordIds[j][thisBucket].items);

            if ( indexToFastHashBucketsToMultiDataHashes[j][thisBucket] )
                je_free(indexToFastHashBucketsToMultiDataHashes[j][thisBucket]);
        }

        // Note, many of these items have subitems we are going to leak
        je_free(indexToFastHashBucketsToRecordIds[j]);
        je_free(indexToFastHashBucketsToRecordIdsNumItems[j]);

        je_free(indexToFastHashBucketsToMultiDataHashes[j]);
        je_free(indexToFastHashBucketsToMultiDataHashesNumItems[j]);
        je_free(indexToFastHashBucketsToMultiDataHashesMaxItems[j]);
    }

    je_free(allChangedIndexedFieldData);
/*
 * These are on stack for now, but maybe should be on heap:
 *     je_free(indexToFastHashBucketsToRecordIds);
    je_free(indexToFastHashBucketsToRecordIdsNumItems);

    je_free(indexToFastHashBucketsToMultiDataHashes);
    je_free(indexToFastHashBucketsToMultiDataHashesNumItems);
    je_free(indexToFastHashBucketsToMultiDataHashesMaxItems);
  */


    je_free(allNewFields);

    je_free(changedIndexedFieldHashes);
    je_free(allIndexes);

    return numRecordsUpdated;
}

#endif

//////////////////////////////////////////////////////////////////
////////////////////////  DELETES HERE ///////////////////////////
//////////////////////////////////////////////////////////////////


// Find the fields on record which intersect with the given #indexedFieldNameHashes and return them in the same order as indexedFieldNameHashes came in
hashed_sized_ptr_t* eagletable_record_find_indexed_fields(EagleTableRecord *record, uint64_t *indexedFieldNameHashes, size_t numIndexedFieldNameHashes)
{

    if ( unlikely(numIndexedFieldNameHashes == 0 ) )
    {
        return NULL;
    }

    EagleTableRecord_Fields oldFields;

    oldFields = record->fields;

    size_t oldNumFields = HASHED_SIZED_PTR_LIST_SIZE(oldFields);

    hashed_sized_ptr_t *ret;

    // Everything defaults to HASHED_SIZED_PTR_NULL
    ret = je_calloc( numIndexedFieldNameHashes, sizeof(hashed_sized_ptr_t) );


    // Find the intersections between these indexed fields and the fields present on the records
    for( ssize_t i=0; i < oldNumFields; i++ )
    {
        hashed_sized_ptr_t oldField = HASHED_SIZED_PTR_LIST_ITEM( oldFields, i);

        for ( ssize_t indexedFieldIdx=0; indexedFieldIdx < numIndexedFieldNameHashes; indexedFieldIdx++ )
        {
            if ( indexedFieldNameHashes[ indexedFieldIdx ] == HASHED_SIZED_PTR_HASH_KEY(oldField) )
            {
                ret[ indexedFieldIdx ] = oldField;
//                memcpy( & ret[indexedFieldIdx] , & oldField, sizeof( hashed_sized_ptr_t) );
                break;
            }
        }
    }

    return ret;

}

// TODO: This code is old and needs refactored
size_t eagletable_delete_records_by_ids(EagleTable *table, record_id_t_list recordIds)
{
    size_t numRecordsDeleted = 0;

    uint64_t thisRecordIdx;

    size_t numRecordIds;

    numRecordIds = RECORD_ID_LIST_SIZE(recordIds);

    if ( unlikely( numRecordIds == 0  ) )
        return 0;

    size_t numIndexes;

    EagleTableIndex **allIndexes = NULL;
    uint64_t *indexFieldNameHashes;

    numIndexes = table->numIndexes;

    if ( likely(numIndexes > 0 ) )
    {

        indexFieldNameHashes = alloca( sizeof(uint64_t) * numIndexes );

        allIndexes = eagletable_get_all_indexes_and_fasthashes(table, indexFieldNameHashes);
    }

    Eagle_DelayedFree_Queue *delayedFreeQueue;

    delayedFreeQueue = table->delayedFreeQueue;


    // TODO: Don't modify the source list? Is this bad?
    // Caller isn't going to use them.
    //
    qsort( RECORD_ID_LIST_ALL(recordIds), RECORD_ID_LIST_SIZE(recordIds), sizeof(record_id_t), cmp_uint64_t);

    // We don't know if these are bytes indexes (optimized) or not, so just allocate as if they all are bytes indexes
    size_t        indexToBucketSizes[numIndexes+ 1 ];

    uint64_t_list *indexToFastHashBucketsToRecordIds[numIndexes + 1];
    size_t        *indexToFastHashBucketsToRecordIdsNumItems[numIndexes + 1];

    Multi64Hashes **indexToFastHashBucketsToMultiDataHashes[numIndexes + 1];
    size_t        *indexToFastHashBucketsToMultiDataHashesNumItems[numIndexes + 1];
    size_t        *indexToFastHashBucketsToMultiDataHashesMaxItems[numIndexes + 1];


    for( size_t i=0; i < numIndexes; i++ )
    {
        EagleTableIndex *thisIndex;

        thisIndex = allIndexes[i];

        if ( thisIndex->indexType == EAGLETABLE_INDEX_TYPE_BYTES )
        {
            // note bucket size
            indexToBucketSizes[i] = AS_EAGLETABLE_INDEX_BYTES(thisIndex)->valueToIdsMap->numBuckets;

            // Create a bunch of uint64_t_list items to represent each bucket in the index hash, NULL by default.
            indexToFastHashBucketsToRecordIds[i] = je_calloc( indexToBucketSizes[i], sizeof(uint64_t_list) );
            indexToFastHashBucketsToRecordIdsNumItems[i] = je_calloc(indexToBucketSizes[i], sizeof(size_t));;

            indexToFastHashBucketsToMultiDataHashes[i] = je_calloc(indexToBucketSizes[i], sizeof(Multi64Hashes*));
            indexToFastHashBucketsToMultiDataHashesNumItems[i] = je_calloc(indexToBucketSizes[i], sizeof(size_t));
            indexToFastHashBucketsToMultiDataHashesMaxItems[i] = je_calloc(indexToBucketSizes[i], sizeof(size_t));

        }
        else
        {
            indexToBucketSizes[i] = 0;
            indexToFastHashBucketsToRecordIdsNumItems[i] = NULL;
            indexToFastHashBucketsToRecordIds[i] = NULL;
            indexToFastHashBucketsToMultiDataHashes[i] = NULL;
            indexToFastHashBucketsToMultiDataHashesNumItems[i] = NULL;
            indexToFastHashBucketsToMultiDataHashesMaxItems[i] = NULL;
        }

    }


    hashed_sized_ptr_t **allRecordIndexedFields;
    HashItem **allOldRecordItems;

    allOldRecordItems = je_malloc( sizeof(HashItem*) * numRecordIds );

    allRecordIndexedFields = je_malloc( sizeof(hashed_sized_ptr_t*) * numRecordIds );

    for ( thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++ )
    {
        record_id_t recordId = RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx );

        if ( unlikely(recordId == 0 ) )
        {
//            printf("ZERO RECORD ID\n");
//
            allOldRecordItems[ thisRecordIdx ] = NULL;
            allRecordIndexedFields[ thisRecordIdx ] = NULL;

            continue;
        }

        HashItem *oldRecordItem = NULL;

        // Because of wide trees this is pretty well a bucket for record (with standard growth)
        //  so no need for batch function here.
        oldRecordItem = hashmap_remove_by_fasthash( table->records, recordId);

        if ( unlikely(!oldRecordItem ) )
        {
            pt_print_stderr( PT_STATSTR("Notice: Delete3 tried to remove record _id="), PT_UINT64( recordId ), PT_STATSTR(" , but the work was already done!\n") );
            allOldRecordItems[ thisRecordIdx ] = NULL;
            allRecordIndexedFields[ thisRecordIdx ] = NULL;
            continue;
        }

        allOldRecordItems[ thisRecordIdx ] = oldRecordItem;

        numRecordsDeleted++;
    }

    // Remove the record ids from the global list of ids

    // recordsInfo is guarded by the idMutex lock
    pthread_mutex_lock( & table->locks.idMutex );

    EagleTable_RecordsInfo recordsInfoLcl = *(table->recordsInfo);

    record_id_t *curAllIdsPtr = recordsInfoLcl.recordIds;
    record_id_t *endAllIdsPtr = recordsInfoLcl.recordIdsNextFree;

    // Iterate over all members and zero our record id in the list for each deleted record
    while ( curAllIdsPtr < endAllIdsPtr )
    {
        if ( bsearch( curAllIdsPtr, RECORD_ID_LIST_ALL(recordIds), RECORD_ID_LIST_SIZE(recordIds), sizeof(record_id_t), cmp_uint64_t ) != NULL )
        {
            // Matched this allRecordId member to one of our deleted, zero it.
            *curAllIdsPtr = 0;
        }
        curAllIdsPtr++;
    }

    pthread_mutex_unlock( & table->locks.idMutex );

    // Should we regenerate the list? We already hold the lock.. but a bunch of rapid deletes could create too much churn.


    // Loop again to remove the indexes this time
    for ( thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++ )
    {
        HashItem *oldRecordItem;

        oldRecordItem = allOldRecordItems[ thisRecordIdx ];

        if ( oldRecordItem == NULL )
            continue;

        EagleTableRecord *oldRecord;
        record_id_t recordId;

        recordId = RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx );

        // This is a live copy, we are going to swap our new fields for the old fields
        oldRecord = (EagleTableRecord*) & oldRecordItem->data;

        hashed_sized_ptr_t *oldIndexedFields;

        oldIndexedFields = eagletable_record_find_indexed_fields( oldRecord, indexFieldNameHashes, numIndexes ); // Uninitilized use here is a LIE, it's guarded by numIndexes

        allRecordIndexedFields[ thisRecordIdx ] = oldIndexedFields;


        for ( size_t thisIndexedFieldIdx=0; thisIndexedFieldIdx < numIndexes; thisIndexedFieldIdx++ )
        {
            hashed_sized_ptr_t thisOldIndexedFieldData = oldIndexedFields[ thisIndexedFieldIdx];

            if ( HASHED_SIZED_PTR_SIZE( thisOldIndexedFieldData ) == 0 )
                continue; // Old data in this field was NULL, skip removing it from indexes


            EagleTableIndex *thisIndex;

            thisIndex = allIndexes[ thisIndexedFieldIdx ];

            switch(thisIndex->indexType)
            {
                case EAGLETABLE_INDEX_TYPE_BYTES:
                // Load our record id into the correct bucket for our associated hash. We are going to batch these per bucket

                    size_t bucketIdx = hash_to_bucket_idx( indexToBucketSizes[ thisIndexedFieldIdx ], HASHED_SIZED_PTR_HASH_DATA( thisOldIndexedFieldData ).fastHash );

                    uint64_t_list thisFastHashBucket;

                    thisFastHashBucket = indexToFastHashBucketsToRecordIds[ thisIndexedFieldIdx ][bucketIdx];

                    size_t *bucketCounts = indexToFastHashBucketsToRecordIdsNumItems[thisIndexedFieldIdx];

                    size_t curBucketCount = bucketCounts[bucketIdx];

                    if ( U64_LIST_SIZE(thisFastHashBucket) == 0 )
                    {
                        // indexToFastHashBucketsToRecordIdsNumItems[ thisIndexedFieldIdx ] = 0; //
                        // Guess that 1/4th of the data will be in here, we will expand if needed

                        indexToFastHashBucketsToRecordIds[ thisIndexedFieldIdx ][bucketIdx] = uint64_t_list_alloc( (numRecordIds >> 2) + 4 );

                        thisFastHashBucket = indexToFastHashBucketsToRecordIds[ thisIndexedFieldIdx ][bucketIdx];
                    }
                    else if ( curBucketCount + 2 >= U64_LIST_SIZE(thisFastHashBucket)  )
                    {
                        // Need to expand

                        size_t newBucketSize = U64_LIST_SIZE(thisFastHashBucket) << 1;
                        U64_LIST_SIZE(indexToFastHashBucketsToRecordIds[thisIndexedFieldIdx][bucketIdx]) = U64_LIST_SIZE(thisFastHashBucket) = newBucketSize;

                        U64_LIST_ALL(indexToFastHashBucketsToRecordIds[thisIndexedFieldIdx][bucketIdx]) = U64_LIST_ALL(thisFastHashBucket) = \
                            je_realloc(thisFastHashBucket.items, newBucketSize * sizeof(uint64_t));

                    }


                    U64_LIST_ITEM(thisFastHashBucket, curBucketCount) = recordId;
                    curBucketCount++;

                    indexToFastHashBucketsToRecordIdsNumItems[thisIndexedFieldIdx][bucketIdx] = curBucketCount;

                    size_t        maxCurrentHashes = indexToFastHashBucketsToMultiDataHashesMaxItems[ thisIndexedFieldIdx ] [ bucketIdx ];
                    size_t        numCurrentHashes = indexToFastHashBucketsToMultiDataHashesNumItems[ thisIndexedFieldIdx ] [ bucketIdx ];

                    if ( maxCurrentHashes == 0 )
                    {
                        maxCurrentHashes = indexToFastHashBucketsToMultiDataHashesMaxItems[ thisIndexedFieldIdx] [ bucketIdx ] = (numRecordIds >> 8) + 4;
                        indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx ] [ bucketIdx ] = je_malloc( maxCurrentHashes * sizeof(Multi64Hashes) );
                    }
                    else if ( numCurrentHashes + 1 >= maxCurrentHashes )
                    {
                        // expand if we are getting close, even though we may not add it.
                        maxCurrentHashes <<= 2;
                        indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx ] [ bucketIdx ] = je_realloc( indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx ] [ bucketIdx ], maxCurrentHashes * sizeof(Multi64Hashes) );

                        indexToFastHashBucketsToMultiDataHashesMaxItems[ thisIndexedFieldIdx ] [ bucketIdx ] = maxCurrentHashes;
                    }

                    if ( numCurrentHashes == 0 )
                    {
                        // If we are the first, copy our value into the slot unconditionally
                        indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx ] [bucketIdx ][0] = HASHED_SIZED_PTR_HASH_DATA( thisOldIndexedFieldData );
//                        memcpy( & indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx ] [bucketIdx ][0], & HASHED_SIZED_PTR_HASH_DATA( thisOldIndexedFieldData ), sizeof(Multi64Hashes) );
                        numCurrentHashes += 1;
                        indexToFastHashBucketsToMultiDataHashesNumItems[ thisIndexedFieldIdx ] [ bucketIdx ] = numCurrentHashes;
                    }
                    else
                    {
                        // Check if we are already in the list
                        if ( multi64_in_list( HASHED_SIZED_PTR_HASH_DATA( thisOldIndexedFieldData ), indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx] [ bucketIdx ], numCurrentHashes) )
                        {
                            // We are not in the list, append our value (we have already expanded if we needed to)
                            indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx ] [bucketIdx ][numCurrentHashes] = HASHED_SIZED_PTR_HASH_DATA( thisOldIndexedFieldData );
//                            memcpy( & indexToFastHashBucketsToMultiDataHashes[ thisIndexedFieldIdx ] [bucketIdx ][numCurrentHashes], & HASHED_SIZED_PTR_HASH_DATA( thisOldIndexedFieldData ), sizeof(Multi64Hashes) );
                            numCurrentHashes += 1;
                            indexToFastHashBucketsToMultiDataHashesNumItems[ thisIndexedFieldIdx ] [ bucketIdx ] = numCurrentHashes;

                        }
                    }

                    break; // End BYTES index

            case EAGLETABLE_INDEX_TYPE_NUMERIC64_SIGNED:
            case EAGLETABLE_INDEX_TYPE_NUMERIC64_UNSIGNED:
            case EAGLETABLE_INDEX_TYPE_NUMERIC64_FLOAT:

                // TODO: Batch the numeric removals as well

                bool success ;
                success = eagletable_index_numeric64_remove(thisIndex, *( (sized_ptr_t*) & thisOldIndexedFieldData), recordId);

                if ( ! success )
                {
                    fprintf(stderr, "WARNING: Failed to remove numeric64 index for record id = %lu\n", recordId);
                    fflush(stderr);
                }

                break;
            }

        } // End iterating over all indexes per record


    } // End iterating over all records


    // At this point, we are removed from all numeric64 indexes, have assembled a list of record ids to remove per bucket in bytes indexes,
    //    and are ready to batch remove from bytes index, then delete record


    for ( size_t curIndexIdx=0; curIndexIdx < numIndexes; curIndexIdx++ )
    {
        EagleTableIndex *thisIndex;

        thisIndex = allIndexes[ curIndexIdx ];

        // We only care about bytes index here
        if (thisIndex->indexType != EAGLETABLE_INDEX_TYPE_BYTES )
            continue;

        size_t indexBucketSize = indexToBucketSizes[curIndexIdx];

        ChainMap *fieldIndexMap = AS_EAGLETABLE_INDEX_BYTES(thisIndex)->valueToIdsMap;

        for ( size_t bucketNum=0; bucketNum < indexBucketSize; bucketNum++ )
        {
            // Skip buckets where we have no ids to remove
            if ( likely(indexToFastHashBucketsToRecordIdsNumItems[curIndexIdx][bucketNum] == 0 ) )
                continue;

            // Size our list of record ids appropriately
            U64_LIST_SIZE(indexToFastHashBucketsToRecordIds[ curIndexIdx ] [ bucketNum ] ) = indexToFastHashBucketsToRecordIdsNumItems[ curIndexIdx ] [ bucketNum ];

            Multi64Hashes *theseBucketHashes = indexToFastHashBucketsToMultiDataHashes[ curIndexIdx ][ bucketNum ];
            size_t         numMultiHashes = indexToFastHashBucketsToMultiDataHashesNumItems[ curIndexIdx ] [bucketNum];
            uint64_t_list  thisBucketRecordIds = indexToFastHashBucketsToRecordIds[ curIndexIdx ] [ bucketNum ];


            HashItem **oldItemChains;
            size_t numOldItemChains;

            size_t *numItemsPerChain;

            oldItemChains = chainmap_remove_by_many_hashes_and_uint64_values( fieldIndexMap, bucketNum, theseBucketHashes, numMultiHashes, thisBucketRecordIds, &numOldItemChains, &numItemsPerChain );

            if ( numOldItemChains == 0 )
            {
                fprintf(stderr, "ERROR: NO CHAINS WERE REMOVED IN REMOVAL OF INDEXES\n");
            }

            else
            {

                for ( size_t chainNum=0; chainNum < numOldItemChains; chainNum++ )
                {
                    HashItem *curItem;
                    HashItem *nextItem;

                    size_t itemsInChain;

                    itemsInChain = numItemsPerChain[chainNum];

                    curItem = oldItemChains[chainNum];
                    do
                    {
                        nextItem = curItem->next;
                        eagle_delayedfree( delayedFreeQueue, curItem, je_free, 5);
                        curItem = nextItem;

                        itemsInChain -= 1;

                    } while ( itemsInChain > 0 );
                }

                je_free(oldItemChains);
                je_free( numItemsPerChain );
            }

       }
    }




    // Now, destroy the old fields and free the data on the item
    for ( thisRecordIdx=0; thisRecordIdx < numRecordIds; thisRecordIdx++ )
    {
        HashItem *oldRecordItem;
        record_id_t recordId;
        EagleTableRecord *oldRecord;

        recordId = RECORD_ID_LIST_ITEM(recordIds, thisRecordIdx );

        oldRecordItem = allOldRecordItems[ thisRecordIdx ];

        if ( unlikely(!oldRecordItem ) )
        {
            if ( recordId != 0 ) // Dont print again, a deleted record snuck in somehow
                fprintf(stderr, "ERROR: Record %lu was deleted before we could delete it! Skipping!\n", recordId);
            continue;
        }

        // This is a live copy, we are going to swap our new fields for the old fields
        oldRecord = (EagleTableRecord*) & oldRecordItem->data;

        // Free all the old field data.

        eagle_delayedfree( delayedFreeQueue, & oldRecord->fields, hashed_sized_ptr_t_list_free_and_data_from_ptr, 10 );
//        hashed_sized_ptr_t_list_free_and_data( oldRecord->fields );

        eagle_delayedfree( delayedFreeQueue, oldRecord->fieldNameFastHashPositions, je_free, 10);
//        je_free(oldRecord->fieldNameFastHashPositions);

        // Free the old record item
        eagle_delayedfree( delayedFreeQueue, oldRecordItem, je_free, EAGLE_DELAYFREE_REAPER_POLL_INTERVAL * 2 + 1); // don't free the record item before we process the fields
        //je_free(oldRecordItem);

        je_free(allRecordIndexedFields[ thisRecordIdx ] );

    }

    for ( size_t j=0; j < numIndexes; j++ )
    {
        if ( indexToFastHashBucketsToRecordIds[j] == NULL )
            continue; // All will be empty  in this case


        size_t numBuckets = indexToBucketSizes[ j ];

        for ( size_t thisBucket=0; thisBucket < numBuckets; thisBucket++ )
        {
            if ( U64_LIST_SIZE(indexToFastHashBucketsToRecordIds[j][thisBucket]) > 0 )
                je_free(indexToFastHashBucketsToRecordIds[j][thisBucket].items);

            if ( indexToFastHashBucketsToMultiDataHashes[j][thisBucket] )
                je_free(indexToFastHashBucketsToMultiDataHashes[j][thisBucket]);
        }

        // Note, many of these items have subitems we are going to leak
        je_free(indexToFastHashBucketsToRecordIds[j]);
        je_free(indexToFastHashBucketsToRecordIdsNumItems[j]);

        je_free(indexToFastHashBucketsToMultiDataHashes[j]);
        je_free(indexToFastHashBucketsToMultiDataHashesNumItems[j]);
        je_free(indexToFastHashBucketsToMultiDataHashesMaxItems[j]);
    }

    je_free(allOldRecordItems);
    je_free(allRecordIndexedFields);
    je_free(allIndexes);

    return numRecordsDeleted;
}

/////////////////////////////////////////////////////////////////////
//////////////////////////// GENERATORS /////////////////////////////
/////////////////////////////////////////////////////////////////////

// TODO: need to add an index as well, but we also need to not print the error message on duplicate index

bool eagletable_generators_add_sequence_to_table(EagleTable *table, uint64_t fieldNameFastHash)
{
    if ( table->generators.seqGenerator != NULL )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: Cannot add a second sequence generator on "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    EagleGenerator_Sequence *seqGenerator;

    seqGenerator = eagle_generator_sequence_create( fieldNameFastHash );

    table->generators.seqGenerator = seqGenerator;

    return true;
}

bool eagletable_generators_remove_sequence_from_table(EagleTable *table)
{
    EagleGenerator_Sequence *seqGenerator;

    seqGenerator = table->generators.seqGenerator;

    if ( seqGenerator == NULL )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: No sequence generator set on: "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    table->generators.seqGenerator = NULL;
    eagle_generator_sequence_destroy(seqGenerator);

    return true;
}

bool eagletable_generators_remove_sequence_from_table_by_hash(EagleTable *table, uint64_t fieldNameFastHash)
{
    EagleGenerator_Sequence *seqGenerator;

    seqGenerator = table->generators.seqGenerator;

    if ( seqGenerator == NULL )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: No sequence generator set on: "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    if ( seqGenerator->fieldNameFastHash != fieldNameFastHash )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: Field name mismatch on removing sequence generator for: "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    table->generators.seqGenerator = NULL;
    eagle_generator_sequence_destroy(seqGenerator);

    return true;
}

bool eagletable_generators_add_uuid_to_table(EagleTable *table, uint64_t fieldNameFastHash)
{
    if ( table->generators.uuidGenerator != NULL )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: Cannot add a second uuid generator on "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    EagleGenerator_Uuid *uuidGenerator;

    uuidGenerator = eagle_generator_uuid_create( fieldNameFastHash );

    table->generators.uuidGenerator = uuidGenerator;

    return true;
}

bool eagletable_generators_remove_uuid_from_table(EagleTable *table)
{
    EagleGenerator_Uuid *uuidGenerator;

    uuidGenerator = table->generators.uuidGenerator;

    if ( uuidGenerator == NULL )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: No uuid generator set on: "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    table->generators.uuidGenerator = NULL;
    eagle_generator_uuid_destroy(uuidGenerator);

    return true;
}

bool eagletable_generators_remove_uuid_from_table_by_hash(EagleTable *table, uint64_t fieldNameFastHash)
{
    EagleGenerator_Uuid *uuidGenerator;

    uuidGenerator = table->generators.uuidGenerator;

    if ( uuidGenerator == NULL )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: No uuid generator set on: "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    if ( uuidGenerator->fieldNameFastHash != fieldNameFastHash )
    {
        pt_print_client_error(
            PT_CSTR("ERROR: Field name mismatch on removing uuid generator for: "),
            PT_SIZED_PTR( HASHED_SIZED_PTR_AS_SIZED_PTR(table->tableName) ),
            PT_CSTR("!\n")
        );
        return false;
    }

    table->generators.uuidGenerator = NULL;
    eagle_generator_uuid_destroy(uuidGenerator);

    return true;
}

bool eagletable_generators_add_generated_fields(EagleTable *table, EagleTableRecord_Fields *origFieldsPtr)
{
    EagleGenerator_Sequence *seqGenerator;
    EagleGenerator_Uuid     *uuidGenerator;

    seqGenerator = table->generators.seqGenerator;
    uuidGenerator = table->generators.uuidGenerator;

    // Check if we have to modify the original fields at all
    if ( !seqGenerator && !uuidGenerator )
        return true;

    bool needsSeqInsert = false;
    bool needsUuidInsert = false;

    EagleTableRecord_Field fieldsToPrepend[2];
    uint32_t numFieldsToAdd = 0;

    uint32_t oldFieldIdxToRemove[2];
    uint32_t numFieldsToRemove = 0;

    uint32_t oldNumFields;

    // Move our operating object directly to this stack, we will write back our changes on the original pointer
    EagleTableRecord_Fields origFields = *origFieldsPtr;

    oldNumFields = HASHED_SIZED_PTR_LIST_SIZE(origFields);

    if ( seqGenerator )
    {
        needsSeqInsert = true;

        uint64_t seqFieldNameFastHash = seqGenerator->fieldNameFastHash;

        // Check if we are explicitly inserting this field
        for ( uint32_t i=0; i < oldNumFields; i++ )
        {
            if ( HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY(origFields, i ) == seqFieldNameFastHash )
            {
                /* We don't need to insert the sequence on the field, it's provided already.

                    Let's move our sequence generator past this field's value.
                    TODO: Check for unique here as well, and refuse to insert data which will corrupt a unique sequence
                */

                uint64_t insertingSeqValue;
                hashed_sized_ptr_t thisField;

                bool isInsertedSeqNull;
                bool wasInsertedSeqReadSuccessful;

                thisField = HASHED_SIZED_PTR_LIST_ITEM( origFields, i);

                insertingSeqValue = sized_ptr_t_as_uint64( *((sized_ptr_t*) & thisField), &isInsertedSeqNull, &wasInsertedSeqReadSuccessful );


                if ( !wasInsertedSeqReadSuccessful )
                {
                    // They provided a non-nuemric and non-null field for this value. Abort the whole operation.

                    pt_print_client_error( // TODO: Make both server and client side
                        "ERROR: Tried to insert a non-numeric and non-null value into a sequence field!\n"
                    );
                    return false;

                }
                else if ( isInsertedSeqNull )
                {
                    //  They are trying to insert a NULL, which is not valid, I think?
                    //   We should fill in with the next value here... but we can't do it within this loop
                    //    because we may end up using an id which is explicitly set on a different record within this set

//                    HASHED_SIZED_PTR_LIST_ITEM_PTR( origFields, i ) = NULL; // Null it out, when we copy the fields we will add it back

                    oldFieldIdxToRemove[ numFieldsToRemove ] = i;
                    numFieldsToRemove += 1;

                    needsSeqInsert = true;
//                    numFieldsToAdd += 1; // Called below TODO remove this line

                    break; // Break out of the loop over fields, we are done here.
                }

                // Else, we have validated an explicit insert. Move our next counter past it.
                needsSeqInsert = false;


                // TODO: Check that this id does not already exist

                // Move our counter past this inserted value, if applicable.
                eagle_generator_sequence_ensure_past( seqGenerator, insertingSeqValue );

                break;


            } // If this is a match

        } // For all orig fields, sequence loop

        if ( needsSeqInsert )
        {
            // sequence always comes first
            //   TODO: rearrange fields elsewhere

            HASHED_SIZED_PTR_SIZE( fieldsToPrepend[0] ) = sizeof(uint64_t);
            HASHED_SIZED_PTR( fieldsToPrepend[0] ) = je_malloc( sizeof(uint64_t) );

            // TODO: We need to check all records being inserted so that we don't take ids later in the set
            *((uint64_t*)HASHED_SIZED_PTR( fieldsToPrepend[0] )) = eagle_generator_sequence_next(seqGenerator);

            HASHED_SIZED_PTR_HASH_KEY( fieldsToPrepend[0] ) = seqGenerator->fieldNameFastHash;

            calculate_multi_hashes ( HASHED_SIZED_PTR_AS_SIZED_PTR(fieldsToPrepend[0]) , & HASHED_SIZED_PTR_HASH_DATA(fieldsToPrepend[0]) );


            numFieldsToAdd += 1;
        } // if needsSeqInsert

    } // if seqGenerator

    if ( uuidGenerator )
    {
        needsUuidInsert = true;

        uint64_t uuidFieldNameFastHash = uuidGenerator->fieldNameFastHash;

        // Check if we are explicitly inserting this field
        for ( uint32_t i=0; i < oldNumFields; i++ )
        {
            if ( HASHED_SIZED_PTR_LIST_ITEM_HASH_KEY(origFields, i ) == uuidFieldNameFastHash )
            {
                /* We don't need to insert the sequence on the field, it's provided already.

                    Let's move our sequence generator past this field's value.
                    TODO: Check for unique here as well, and refuse to insert data which will corrupt a unique sequence
                */

                hashed_sized_ptr_t thisField;


                thisField = HASHED_SIZED_PTR_LIST_ITEM( origFields, i);

                size_t thisFieldSize = HASHED_SIZED_PTR_SIZE(thisField);

                if ( thisFieldSize == 0 )
                {
                    // They are trying to insert NULL, just clear this field.
                    oldFieldIdxToRemove[ numFieldsToRemove ] = i;
                    numFieldsToRemove += 1;

                    needsUuidInsert = true;

                }
                else if ( thisFieldSize != 36 )
                {

                    pt_print_client_error(
                        "ERROR: Tried to insert a value into a  uuid field which is not size 36! not a valid uuid!\n"
                    );
                    return false;

                }

                // Else, we have validated an explicit insert. Move our next counter past it.
                needsUuidInsert = false;


                // TODO: Check that this uuid does not already exist

                break;


            } // If this is a match

        } // For all orig fields, uuid loop

        if ( needsUuidInsert )
        {

            hashed_sized_ptr_t newUuidField;

            HASHED_SIZED_PTR_SIZE(newUuidField) = 36;

            //HASHED_SIZED_PTR( newUuidField ) = je_malloc( align_size64(37) );
            HASHED_SIZED_PTR(newUuidField) = je_calloc(1,  align_size64(37) ); // TODO: Why does this need to be calloc, or else memory sanitizer complains? external lib issue?

            eagle_generator_uuid_next(uuidGenerator, HASHED_SIZED_PTR( newUuidField ));

            // TODO: Ensure we didn't just generate an existing uuid?

            HASHED_SIZED_PTR_HASH_KEY( newUuidField ) = uuidGenerator->fieldNameFastHash;

            calculate_multi_hashes ( HASHED_SIZED_PTR_AS_SIZED_PTR(newUuidField) , & HASHED_SIZED_PTR_HASH_DATA(newUuidField) );

            fieldsToPrepend[numFieldsToAdd] = newUuidField;
            numFieldsToAdd += 1;
        } // if needsUuidInsert

    } // if uuid generator

    // Check if we have anything to rebuild
    if ( numFieldsToAdd == 0 && numFieldsToRemove == 0 )
        return true;

    EagleTableRecord_Fields newFields;
    size_t newNumFields;

    newNumFields = oldNumFields + numFieldsToAdd - numFieldsToRemove;

    newFields = hashed_sized_ptr_t_list_alloc( newNumFields );

    size_t newFieldsIdx = 0;

    // Prepend our fields into the new list
    for ( newFieldsIdx = 0; newFieldsIdx < numFieldsToAdd; newFieldsIdx++ )
    {
        HASHED_SIZED_PTR_LIST_ITEM( newFields, newFieldsIdx ) = fieldsToPrepend [ newFieldsIdx ];
    }

    // Copy our old fields back
    for ( uint32_t oldFieldIdx=0; oldFieldIdx < oldNumFields; oldFieldIdx ++ )
    {
        // Skip any NULL fields we removed earlier. Should we just keep the old NULL fields?
//        if ( HASHED_SIZED_PTR_IS_NULL( thisField ) )
//            continue;

        bool skipField = false;

        for ( uint32_t removeIdx=0; removeIdx < numFieldsToRemove; removeIdx++ )
        {
            if ( removeIdx == oldFieldIdx )
            {
                skipField = true;
                break;
            }
        }

        if ( skipField )
        {
            // Free the old data
            je_free( HASHED_SIZED_PTR_LIST_ITEM_PTR( origFields, oldFieldIdx ) );
            continue;
        }

        // Otherwise, copy the old field into new slot
        HASHED_SIZED_PTR_LIST_ITEM( newFields, newFieldsIdx ) = HASHED_SIZED_PTR_LIST_ITEM( origFields, oldFieldIdx );
        newFieldsIdx++;
    }

    // Free the old fields list
    je_free(HASHED_SIZED_PTR_LIST( origFields ) );


    // Copy from the local stack back into passed pointer
    *origFieldsPtr = newFields;


    return true;
}

EagleDumpItem   *eagletable_generators_dump( EagleTable_Generators generators )
{

    EagleDumpItem *dump;

    size_t dumpSize = sizeof(uint64_t) + sizeof(uint64_t) +   // seqGenerator, fieldNameFastHash and nextNum
                      sizeof(uint64_t)                        // uuidGenerator, fieldNameFastHash
    ;

    dump = je_malloc( EAGLEDUMP_OFFSET_BYTES + dumpSize );

    //char *dumpBytes = dump->bytes;

    uint64_t *dumpInts = (uint64_t*)dump->bytes;

    if ( generators.seqGenerator != NULL )
    {
        dumpInts[0] = generators.seqGenerator->fieldNameFastHash;
        dumpInts[1] = generators.seqGenerator->nextNum;
    }
    else
    {
        dumpInts[0] = 0;
        dumpInts[1] = 0;
    }

    if ( generators.uuidGenerator != NULL )
    {
        dumpInts[2] = generators.uuidGenerator->fieldNameFastHash;
    }
    else
    {
        dumpInts[2] = 0;
    }

    dump->numBytes = dumpSize;

    return dump;
}

EagleTable_Generators    eagletable_generators_load( EagleDumpItem *generatorsDump )
{
    EagleTable_Generators generators;

    uint64_t *dumpInts = (uint64_t *) generatorsDump->bytes;

    uint64_t fieldNameFastHash;

    fieldNameFastHash = dumpInts[0];

    if ( fieldNameFastHash == 0 )
    {
        generators.seqGenerator = NULL;
    }
    else
    {
        generators.seqGenerator = eagle_generator_sequence_create( fieldNameFastHash );

        generators.seqGenerator->nextNum = dumpInts[1];
    }

    fieldNameFastHash = dumpInts[2];

    if ( fieldNameFastHash == 0 )
    {
        generators.uuidGenerator = NULL;
    }
    else
    {
        generators.uuidGenerator = eagle_generator_uuid_create( fieldNameFastHash );
    }

    return generators;
}


bool eagletable_schema_add_field_type( EagleTable *table, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType )
{
    bool success;

    success = eagleschema_fieldmap_add( table->schemaFieldMap, fieldNameFastHash, fieldType );

    if ( unlikely( !success ) )
    {
        pt_print_client_error(PT_CSTR("ERROR: Failed to add field type, type already set! Remove the old type first!\n") );
        return false;
    }

    return true;
}

bool eagletable_schema_set_field_type( EagleTable *table, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType )
{
    bool success;

    success = eagleschema_fieldmap_set( table->schemaFieldMap, fieldNameFastHash, fieldType );

    if ( unlikely( !success ) )
    {
        pt_print_client_error(PT_CSTR("ERROR: Failed to set type of field!\n") );
        return false;
    }

    return true;
}

bool eagletable_schema_remove_field_type( EagleTable *table, uint64_t fieldNameFastHash)
{
    bool success;

    success = eagleschema_fieldmap_remove( table->schemaFieldMap, fieldNameFastHash );

    if ( unlikely( ! success ) )
    {
        pt_print_client_error(PT_CSTR("ERROR: Failed to remove field type from table, not currently set!\n"));
    }

    return success;
}


EagleSchema_Field_Type eagletable_schema_get_field_type( EagleTable *table, uint64_t fieldNameFastHash)
{
    bool didFindType;

    return eagleschema_fieldmap_determine_type( table->schemaFieldMap, fieldNameFastHash, &didFindType );
}

void eagletable_schema_get_field_types( EagleTable *table, uint64_t_list fieldNameFastHashes, EagleSchema_Field_Type *outFieldTypes )
{
    EagleSchema_Field_Map *schemaFieldMap;

    uint32_t numFields;

    numFields = (uint32_t) U64_LIST_SIZE( fieldNameFastHashes );

    schemaFieldMap = table->schemaFieldMap;

    for ( uint32_t i=0; i < numFields; i++ )
    {
        bool didFindType;
        EagleSchema_Field_Type matchedType;

        uint64_t thisFastHash = U64_LIST_ITEM( fieldNameFastHashes, i );


        matchedType = eagleschema_fieldmap_determine_type( schemaFieldMap, thisFastHash, &didFindType );

        if ( didFindType )
            outFieldTypes[i] = matchedType;

    }

}


//void ()

//void ()
