/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSchema.c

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

    EagleSchema - The types and related methods definining field schema types and descriptions

        Schema is optional, BYTES covers everything, just the database can't perform some operations on it.

        Other types of supported schema are unsigned integers, signed integers, and doubles/floats.

**********************************************************************************/

#include <stdlib.h>
#include <stdint.h>

#include <pthread.h>

#include "EagleTypes.h"

#include "EagleSchema.h"

#include "jemalloc_or_slow.h"


////////////////// FIELD MAP //////////////


// Support 16 + 64 total typed fields
// TODO: Code to Expand this if necessary, or just go on general heap? If they keep changing field types we will run through this list
#define EXTRA_MEMORY sizeof(EagleSchema_Field_Map_Item) * 64

inline __attribute__((always_inline)) size_t _eagle_schema_hash_to_bucket_idx(uint64_t hashValue)
{
    // Force power of two bucket sizes so we can use a mask here instead of mod
    return hashValue & (DEFAULT_FIELD_MAP_BUCKETS - 1);
}

// numBuckets must be power of 2
EagleSchema_Field_Map * eagleschema_fieldmap_create( void )
{
    EagleSchema_Field_Map *schemaFieldMap;

    size_t numBuckets = DEFAULT_FIELD_MAP_BUCKETS;

    size_t baseSize;

    baseSize = sizeof(EagleSchema_Field_Map) + sizeof(EagleSchema_Field_Map_Item) * numBuckets;

    schemaFieldMap = je_malloc( baseSize + EXTRA_MEMORY );

    memset(schemaFieldMap->items, 0x0, sizeof(EagleSchema_Field_Map_Item) * numBuckets);

    char *extraMemoryBlockStart;

    extraMemoryBlockStart = ((char*)schemaFieldMap) + baseSize;

    schemaFieldMap->extraMemoryBlockStart = schemaFieldMap->extraMemoryBlockNext = extraMemoryBlockStart;

    pthread_mutex_init( & schemaFieldMap->writeMutex, NULL );

    schemaFieldMap->numBuckets = numBuckets;
    schemaFieldMap->numFields = 0;

    return schemaFieldMap;

}

void eagleschema_fieldmap_destroy( EagleSchema_Field_Map *schemaFieldMap )
{
    pthread_mutex_destroy( & schemaFieldMap->writeMutex );
    je_free( schemaFieldMap );
}

bool eagleschema_fieldmap_add( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType )
{
    size_t bucketIdx;

    bucketIdx = _eagle_schema_hash_to_bucket_idx( fieldNameFastHash );

    EagleSchema_Field_Map_Item *curItem;
    EagleSchema_Field_Map_Item *prevItem;


    pthread_mutex_lock( & schemaFieldMap->writeMutex );

    curItem = & schemaFieldMap->items [ bucketIdx ];

    if ( likely(curItem->fieldNameFastHash == 0 ) )
    {

        curItem->fieldType = fieldType;
        curItem->fieldNameFastHash = fieldNameFastHash;

        schemaFieldMap->numFields++;

        pthread_mutex_unlock( & schemaFieldMap->writeMutex );

        return true;
    }



    uint64_t foundDuplicate = 0;

    curItem = & schemaFieldMap->items[ bucketIdx ];

    do
    {
        prevItem = curItem;

        foundDuplicate += ! (curItem->fieldNameFastHash ^ fieldNameFastHash );
        curItem = curItem->next;
    }  while ( curItem != NULL );

//    foundDuplicate += (curItem->fieldNameFastHash & fieldNameFastHash );

    if ( foundDuplicate )
    {
        pthread_mutex_unlock( & schemaFieldMap->writeMutex );

        return false;
    }

    else
    {
        EagleSchema_Field_Map_Item newItem;
        newItem = (EagleSchema_Field_Map_Item) { .next=NULL, .fieldNameFastHash = fieldNameFastHash, .fieldType = fieldType };

        EagleSchema_Field_Map_Item *newItemPtr;

        newItemPtr = (EagleSchema_Field_Map_Item *)schemaFieldMap->extraMemoryBlockNext;
        schemaFieldMap->extraMemoryBlockNext += sizeof(EagleSchema_Field_Map_Item);

        *newItemPtr = newItem;

        prevItem->next = newItemPtr;

        schemaFieldMap->numFields++;
        pthread_mutex_unlock( & schemaFieldMap->writeMutex );
        return true;

    }

}

bool eagleschema_fieldmap_set( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType )
{
    size_t bucketIdx;

    bucketIdx = _eagle_schema_hash_to_bucket_idx( fieldNameFastHash );

    EagleSchema_Field_Map_Item *curItem;
    EagleSchema_Field_Map_Item *prevItem;

    pthread_mutex_lock( & schemaFieldMap->writeMutex );

    curItem = & schemaFieldMap->items [ bucketIdx ];

    uint64_t curFieldNameFastHash;

    curFieldNameFastHash = curItem->fieldNameFastHash;

    if ( curFieldNameFastHash == 0 )
    {
        // no field type present for this field, insert

        curItem->fieldType = fieldType;
        curItem->fieldNameFastHash = fieldNameFastHash;

        schemaFieldMap->numFields++;

        pthread_mutex_unlock( & schemaFieldMap->writeMutex );

        return true;
    }
    else if ( curFieldNameFastHash == fieldNameFastHash )
    {
        // found our old field type, modif

        curItem->fieldType = fieldType;

        pthread_mutex_unlock( & schemaFieldMap->writeMutex );

        return true;
    }

    uint64_t foundDuplicate = 0;

    char *duplicateItem = NULL;


    prevItem = & schemaFieldMap->items[ bucketIdx ];
    curItem = prevItem->next;

    while ( curItem != NULL )
    {
        prevItem = curItem;

        foundDuplicate += ! (curItem->fieldNameFastHash ^ fieldNameFastHash );

        duplicateItem = (char*) ((uint64_t)duplicateItem + (foundDuplicate * (uint64_t)curItem));

        curItem = curItem->next;
    }

//    foundDuplicate += (curItem->fieldNameFastHash & fieldNameFastHash );

    if ( foundDuplicate )
    {
        curItem = ( EagleSchema_Field_Map_Item * ) duplicateItem;

        curItem->fieldType = fieldType;

        pthread_mutex_unlock( & schemaFieldMap->writeMutex );

        return false;
    }
    else
    {
        EagleSchema_Field_Map_Item newItem;
        newItem = (EagleSchema_Field_Map_Item) { .next=NULL, .fieldNameFastHash = fieldNameFastHash, .fieldType = fieldType };

        EagleSchema_Field_Map_Item *newItemPtr;

        newItemPtr = (EagleSchema_Field_Map_Item *)schemaFieldMap->extraMemoryBlockNext;
        schemaFieldMap->extraMemoryBlockNext += sizeof(EagleSchema_Field_Map_Item);

        *newItemPtr = newItem;

        prevItem->next = newItemPtr;

        schemaFieldMap->numFields++;
        pthread_mutex_unlock( & schemaFieldMap->writeMutex );
        return true;

    }

}

bool eagleschema_fieldmap_remove( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash )
{
    size_t bucketIdx;

    bucketIdx = _eagle_schema_hash_to_bucket_idx( fieldNameFastHash );

    EagleSchema_Field_Map_Item *curItem;
    EagleSchema_Field_Map_Item *nextItem;

    pthread_mutex_lock( & schemaFieldMap->writeMutex );

    curItem = & schemaFieldMap->items [ bucketIdx ];

    if ( likely(curItem->fieldNameFastHash == fieldNameFastHash ) )
    {
        curItem->fieldNameFastHash = 0; // clear first so select won't fetch it during transition
        curItem->fieldType = 0;

        nextItem = curItem->next;

        if ( nextItem )
        {
            // Take over the next item
            curItem->fieldType = nextItem->fieldType;

            curItem->fieldNameFastHash = nextItem->fieldNameFastHash; // Set ourselves as a duplicate so selects never lose track of field

            curItem->next = nextItem->next; // disconnect next item since we replaced it. delayed FREE HERE if we change to global heap instead of block
        }

        schemaFieldMap->numFields--;

        pthread_mutex_unlock( &schemaFieldMap->writeMutex );
        return true;
    }
    else
    {
        if ( curItem->next == NULL )
        {
            pthread_mutex_unlock( &schemaFieldMap->writeMutex );
            return false;
        }

        EagleSchema_Field_Map_Item *prevItem;

        prevItem = curItem;
        curItem = curItem->next; // Go from head to the next

        bool foundIt = false;

        do
        {
            if ( curItem->fieldNameFastHash == fieldNameFastHash )
            {
                foundIt = true;
                break;
            }

            prevItem = curItem;
            curItem = curItem->next;
        }
        while ( curItem != NULL );

        if ( foundIt )
        {
            // Disconnect it. FREE HERE when different memory than block
            prevItem->next = curItem->next;
            schemaFieldMap->numFields--;
        }

        pthread_mutex_unlock( & schemaFieldMap->writeMutex );
        return foundIt;
    }

    // unreachable
    pthread_mutex_unlock( &schemaFieldMap->writeMutex );
    return false;
}

EagleSchema_Field_Type eagleschema_fieldmap_determine_type( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash, bool *outDidFindType )
{
    size_t bucketIdx;

    bool didFindType = false;

    bucketIdx = _eagle_schema_hash_to_bucket_idx( fieldNameFastHash );

    EagleSchema_Field_Map_Item *curItem;

    EagleSchema_Field_Type matchedType;

    matchedType = EAGLE_SCHEMA_FIELD_TYPE_BYTES; // default bytes

    curItem = & schemaFieldMap->items [ bucketIdx ];

    do
    {
        if ( curItem->fieldNameFastHash == fieldNameFastHash )
        {
            matchedType = curItem->fieldType;
            didFindType = true;
            break;
        }

        curItem = curItem->next;
    } while ( curItem != NULL );

    *outDidFindType = didFindType;

    return matchedType;

}

EagleDumpItem * eagleschema_fieldmap_dump( EagleSchema_Field_Map *schemaFieldMap )
{
    EagleDumpItem *dumpItem;

    size_t numFields = schemaFieldMap->numFields;

    size_t totalSize =      sizeof( size_t ) + // numFields
                            sizeof( EagleSchema_Field_Map_Item ) * numFields // each field map item
    ;

    dumpItem = je_malloc( EAGLEDUMP_OFFSET_BYTES + totalSize );

    dumpItem->numBytes = totalSize;

    pthread_mutex_lock( & schemaFieldMap->writeMutex );

    char *dumpItemBytesPtr = dumpItem->bytes;

    EagleSchema_Field_Map_Item *curItem;
    EagleSchema_Field_Map_Item *nextItem;

    size_t numBuckets;

    size_t numItemsFound = 0;

    memcpy( dumpItemBytesPtr, & numFields , sizeof(size_t) ); // numFields
    dumpItemBytesPtr += sizeof(size_t);

    numBuckets = schemaFieldMap->numBuckets;

    // each field map item
    for ( size_t i=0; i < numBuckets && numItemsFound < numFields; i++ )
    {
        curItem = & schemaFieldMap->items[ i ];

        if ( curItem->fieldNameFastHash == 0 )
            continue;


        // A field map item
        memcpy( dumpItemBytesPtr, curItem, sizeof( EagleSchema_Field_Map_Item ) );
        dumpItemBytesPtr += sizeof( EagleSchema_Field_Map_Item );

        numItemsFound++;

        while ( (nextItem = curItem->next) != NULL )
        {
            curItem = nextItem;
            if ( likely(curItem->fieldNameFastHash != 0 ) ) // is this check needed? I don't think so.
            {
                // A field map item
                memcpy( dumpItemBytesPtr, curItem, sizeof( EagleSchema_Field_Map_Item ) );
                dumpItemBytesPtr += sizeof( EagleSchema_Field_Map_Item );

                numItemsFound++;
            }
        }

    }


    pthread_mutex_unlock( & schemaFieldMap->writeMutex );

    return dumpItem;

}

EagleSchema_Field_Map * eagleschema_fieldmap_load( EagleDumpItem *dumpItem )
{
    EagleSchema_Field_Map *schemaFieldMap;

    schemaFieldMap = eagleschema_fieldmap_create();

    char *dumpItemBytesPtr;

    dumpItemBytesPtr = dumpItem->bytes;

    size_t numFieldsInDump;

    memcpy( &numFieldsInDump, dumpItemBytesPtr, sizeof(size_t));
    dumpItemBytesPtr += sizeof(size_t);

    EagleSchema_Field_Map_Item *items = (EagleSchema_Field_Map_Item *)dumpItemBytesPtr;


    for ( size_t i=0; i < numFieldsInDump; i++ )
    {
        EagleSchema_Field_Map_Item thisItem = items[i];

        eagleschema_fieldmap_add( schemaFieldMap, thisItem.fieldNameFastHash, thisItem.fieldType );
    }

    return schemaFieldMap;
}

///////////////////   FIELD COLLECTION ///////////////


void   eagleschema_field_collection_create( sized_ptr_t_list fieldNames, EagleSchema_Field_Type *fieldTypes, EagleSchema_Field_Collection *storeHere )
{
    size_t numItems;

    numItems = SIZED_PTR_LIST_SIZE(fieldNames);

    storeHere->numItems = numItems;

    for ( size_t i=0; i < numItems; i++)
    {
        storeHere->items[i] = ( EagleSchema_Field_Collection_Item ) { .fieldName = SIZED_PTR_LIST_ITEM(fieldNames, i), .fieldType=fieldTypes[i] };
    }

}

// vim: set ts=4 st=4 sw=4 expandtab :
