/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSchema.h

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
#ifndef _EAGLE_SCHEMA_H
#define _EAGLE_SCHEMA_H

#include <stdlib.h>
#include <stdint.h>

#include <pthread.h>

#include "EagleTypes.h"

#include "EagleDump.h"

#define DEFAULT_FIELD_MAP_BUCKETS 16

typedef enum : uint64_t
{
    EAGLE_SCHEMA_FIELD_TYPE_BYTES = 0,
    EAGLE_SCHEMA_FIELD_TYPE_INTEGER_SIGNED = 1,
    EAGLE_SCHEMA_FIELD_TYPE_INTEGER_UNSIGNED = 2,
    EAGLE_SCHEMA_FIELD_TYPE_FLOAT = 4,
    EAGLE_SCHEMA_FIELD_TYPE_NULL          = 8

} EagleSchema_Field_Type;

struct _EagleSchema_Field_Map_Item;

typedef struct _EagleSchema_Field_Map_Item
{
    struct _EagleSchema_Field_Map_Item *next;

    uint64_t fieldNameFastHash;

    EagleSchema_Field_Type fieldType;

} EagleSchema_Field_Map_Item;


typedef struct
{
    pthread_mutex_t writeMutex;

    size_t numBuckets;

    size_t numFields;

    char *extraMemoryBlockStart;
    char *extraMemoryBlockNext;

    EagleSchema_Field_Map_Item items[];

} EagleSchema_Field_Map;


typedef struct
{
    sized_ptr_t fieldName;

    EagleSchema_Field_Type fieldType;

} EagleSchema_Field_Collection_Item;


typedef struct
{
    size_t numItems;

    EagleSchema_Field_Collection_Item items[];

} EagleSchema_Field_Collection;


//////////// FIELD MAP ////////////

EagleSchema_Field_Map * eagleschema_fieldmap_create( );

void eagleschema_fieldmap_destroy( EagleSchema_Field_Map *schemaFieldMap );

bool eagleschema_fieldmap_add( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType );

bool eagleschema_fieldmap_remove( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash );

bool eagleschema_fieldmap_set( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash, EagleSchema_Field_Type fieldType );

EagleSchema_Field_Type eagleschema_fieldmap_determine_type( EagleSchema_Field_Map *schemaFieldMap, uint64_t fieldNameFastHash, bool *outDidFindType );


EagleDumpItem * eagleschema_fieldmap_dump( EagleSchema_Field_Map *schemaFieldMap );

EagleSchema_Field_Map * eagleschema_fieldmap_load( EagleDumpItem *dumpItem );


////////// FIELD COLLECTION //////////

void   eagleschema_field_collection_create( sized_ptr_t_list fieldNames, EagleSchema_Field_Type *fieldTypes, EagleSchema_Field_Collection *storeHere );

#endif
