/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleTableFieldMap.h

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

    EagleTableFieldMap - Abstraction of hashed query components, required fields, associated tables, and fill data.

        Abstracts a lot of the old sequential arrays we had into a still ultra-highly performance form.

        Almost this entire file is optimized away during compilation.

        Used to determine the field fill index on results, what fields are needed for each table, etc. Everything server-side related to query components should use this interface, unless there is a good reason otherwise.

**********************************************************************************/
#ifndef _EAGLE_TABLE_FIELD_MAP_H
#define _EAGLE_TABLE_FIELD_MAP_H

#include <stdint.h>
#include <stddef.h>

#include "EagleTypes.h"
#include "EagleQueryComponent.h"


typedef struct {

    uint64_t tableNameAliasHash;
    uint64_t realTableNameFastHash;

} EagleTableFieldMap_TableAlias;

typedef struct __attribute__ ((__packed__)) {

    // The key - by table name
    uint64_t  tableNameFastHash;
    // alias can go here?

    uint32_t   numFields;
    uint32_t   maxFields;

    // List of fields under this table name
    uint64_t *  fieldNameFastHashes;

    // Field indexes query/fill
    uint32_t   *  fillTheseFieldIdxs;

    EagleQueryComponent_AggregateType *aggregateTypes;

} EagleTableFieldMap_Item;


typedef struct __attribute__((__packed__)){

    uint64_t *allTableFastHashes;
    uint32_t numTables;
    uint32_t totalNumComponents;

    EagleTableFieldMap_Item tableFieldLists[];

} EagleTableFieldMap;

#define EAGLE_TABLE_FIELD_MAP_SIZE_MULTIPLER 2.5


EagleTableFieldMap *eagle_tablefield_map_create( uint32_t numTables );
void eagle_tablefield_map_destroy(EagleTableFieldMap *tableFieldMap);


void      eagle_tablefield_map_insert( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType );
void      eagle_tablefield_map_insert_unique( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType);


void      eagle_tablefield_map_union_unique( EagleTableFieldMap *destMap, EagleTableFieldMap *sourceMap );

EagleTableFieldMap_Item eagle_tablefield_map_get_all_for_table( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash );

uint32_t eagle_tablefield_map_find_field_fill_idx( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, bool *outFoundIt );
uint32_t eagle_tablefield_map_find_field_fill_idx_with_aggregatetype( EagleTableFieldMap *tableFieldMap, uint64_t tableNameFastHash, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType, bool *outFoundIt );
uint32_t eagle_tablefield_map_item_find_field_fill_idx( EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash, bool *outFoundIt );
uint32_t eagle_tablefield_map_item_find_field_fill_idx_with_aggregatetype( EagleTableFieldMap_Item tableFieldMapItem, uint64_t fieldNameFastHash, EagleQueryComponent_AggregateType aggregateType, bool *outFoundIt );


#endif
