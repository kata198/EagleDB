/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleQueryComponent.c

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

    EagleQueryComponent - Defines the types and functions surrounding an EagleQueryComponent.

    A query component is anything that can go in a select field, filter field, etc.

        It could be a field selection, a constant, a list of constants, or a calculation

    All query components use a union, so be very careful about adding any fields.
    Can probably refactor away some of the ones we do use.

        Also, revisit more optimized functions which can better reuse hashes we already have calculated during the EagleSQL_common process.

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eagle_opt.h"

#include "EagleTypes.h"

#include "EagleQueryComponent.h"
#include "EagleSchema.h"

#include "HashMap.h"

/*
EagleQueryComponent eagle_query_component_field_create(sized_ptr_t tableName, sized_ptr_t fieldName, EagleQueryComponent_AggregateType aggregateType)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD;
    ret.asField.aggregateType = aggregateType;

    memcpy( & ret.asField.tableName, & tableName, sizeof(sized_ptr_t));
    memcpy( & ret.asField.fieldName, & fieldName, sizeof(sized_ptr_t));

    return ret;
}
*/

EagleQueryComponent eagle_query_component_constant_create(sized_ptr_t data, EagleSchema_Field_Type dataType)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT;
    ret.aggregateType = EAGLE_QUERY_COMPONENT_AGGREGATE_NORMAL; // TODO: Set aggregate type

    memcpy( & ret.asConstant.data, &data, sizeof(sized_ptr_t) );

    ret.asConstant.dataType = dataType;

    return ret;
}

EagleQueryComponent eagle_query_component_constant_hashed_create(sized_ptr_t data, Multi64Hashes dataHashes)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_HASHED;

    memcpy( & ret.asConstantHashed.data, &data, sizeof(sized_ptr_t) );
    memcpy( & ret.asConstantHashed.dataHashes, & dataHashes, sizeof(Multi64Hashes ) );

    return ret;
}

EagleQueryComponent eagle_query_component_constant_hashed_create_and_hash(sized_ptr_t data)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_HASHED;

    memcpy( & ret.asConstantHashed.data, &data, sizeof(sized_ptr_t) );

    calculate_multi_hashes( data, & ret.asConstantHashed.dataHashes );

    return ret;
}

void eagle_query_component_constant_convert_to_hashed( EagleQueryComponent *component)
{
    component->componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_HASHED;

    calculate_multi_hashes( component->asConstantHashed.data, & component->asConstantHashed.dataHashes );
}

EagleQueryComponent eagle_query_component_constant_list_create( size_t numItems, sized_ptr_t *items )
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST;
    ret.aggregateType = EAGLE_QUERY_COMPONENT_AGGREGATE_NORMAL; // TODO: Set aggregate type

    ret.asConstantList.numItems = numItems;
    ret.asConstantList.items = items;

    ret.asConstantList.itemDataHashes = NULL;

    return ret;
}

EagleQueryComponent eagle_query_component_constant_list_create_with_hashes( size_t numItems, sized_ptr_t *items, Multi64Hashes *itemDataHashes )
{
    EagleQueryComponent ret;
    ret.aggregateType = EAGLE_QUERY_COMPONENT_AGGREGATE_NORMAL; // TODO: Set aggregate type

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST;

    ret.asConstantList.numItems = numItems;
    ret.asConstantList.items = items;

    ret.asConstantList.itemDataHashes = itemDataHashes;

    return ret;
}

EagleQueryComponent eagle_query_component_constant_list_create_from_hashed_spts( size_t numItems, hashed_sized_ptr_t *items )
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST;
    ret.aggregateType = EAGLE_QUERY_COMPONENT_AGGREGATE_NORMAL; // TODO: Set aggregate type

    char *itemsBuffer = je_malloc( sizeof(sized_ptr_t) * numItems + sizeof(Multi64Hashes) * numItems );

    ret.asConstantList.numItems = numItems;
    ret.asConstantList.items = (sized_ptr_t *)itemsBuffer;

    itemsBuffer += sizeof(sized_ptr_t) * numItems;

    ret.asConstantList.itemDataHashes = (Multi64Hashes *)itemsBuffer;


    sized_ptr_t *newItems;
    Multi64Hashes *itemDataHashes;

    newItems = ret.asConstantList.items;

    itemDataHashes = ret.asConstantList.itemDataHashes;

    for ( size_t i=0; i < numItems; i++ )
    {
        hashed_sized_ptr_t thisItem = items[i];

        newItems[i] = HASHED_SIZED_PTR_AS_SIZED_PTR ( thisItem );
        itemDataHashes[i] = HASHED_SIZED_PTR_HASH_DATA( thisItem );
    }


    return ret;
}

EagleQueryComponent eagle_query_component_field_hashed_create(uint64_t tableNameFastHash, uint64_t fieldNameFastHash, uint64_t useTableFastHash, EagleQueryComponent_AggregateType aggregateType)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED;

    ret.aggregateType = aggregateType;

    ret.asFieldHashed.tableNameFastHash = tableNameFastHash;
    ret.asFieldHashed.fieldNameFastHash = fieldNameFastHash;
    ret.asFieldHashed.useTableFastHash      = useTableFastHash;

    return ret;
}

EagleQueryComponent eagle_query_component_field_hashed_create_full(sized_ptr_t tableName, uint64_t tableNameFastHash, sized_ptr_t fieldName, uint64_t fieldNameFastHash, uint64_t useTableFastHash, EagleQueryComponent_AggregateType aggregateType)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED;
    ret.aggregateType = aggregateType;

    ret.asFieldHashed = (EagleQueryComponent_Field_Hashed) { .tableName=tableName, .tableNameFastHash=tableNameFastHash, .fieldName=fieldName, .fieldNameFastHash=fieldNameFastHash, .useTableFastHash=useTableFastHash };

    return ret;
}

EagleQueryComponent eagle_query_component_field_hashed_create_from_sptrs_with_usetable(sized_ptr_t tableName, sized_ptr_t fieldName, sized_ptr_t useTableName, EagleQueryComponent_AggregateType aggregateType)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED;
    ret.aggregateType = aggregateType;

    uint64_t tableNameFastHash;
    uint64_t fieldNameFastHash;
    uint64_t useTableFastHash;

    if ( likely( ! SIZED_PTR_IS_NULL(tableName) ) ) // TODO: Can we get rid of this conditional?
        tableNameFastHash = FAST_HASH_FUNC_SPTR(tableName);
    else
        tableNameFastHash = 0;

    fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);

    useTableFastHash = SIZED_PTR_IS_NULL(useTableName) ? tableNameFastHash : FAST_HASH_FUNC_SPTR(useTableName);


    ret.asFieldHashed = (EagleQueryComponent_Field_Hashed) { .tableName=tableName, .fieldName=fieldName,
                                                               .tableNameFastHash = tableNameFastHash,   .fieldNameFastHash = fieldNameFastHash,  .useTableFastHash = useTableFastHash
    };

    return ret;
}

EagleQueryComponent eagle_query_component_field_hashed_create_from_sptrs(sized_ptr_t tableName, sized_ptr_t fieldName, EagleQueryComponent_AggregateType aggregateType)
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED;
    ret.aggregateType = aggregateType;

    uint64_t tableNameFastHash;
    uint64_t fieldNameFastHash;
    uint64_t useTableFastHash;

    if ( likely( ! SIZED_PTR_IS_NULL(tableName) ) ) // TODO: Can we get rid of this conditional?
        tableNameFastHash = FAST_HASH_FUNC_SPTR(tableName);
    else
        tableNameFastHash = 0;

    fieldNameFastHash = FAST_HASH_FUNC_SPTR(fieldName);

    useTableFastHash = 0;

    ret.asFieldHashed = (EagleQueryComponent_Field_Hashed) { .tableName=tableName, .fieldName=fieldName,
                                                               .tableNameFastHash = tableNameFastHash,   .fieldNameFastHash = fieldNameFastHash,  .useTableFastHash = useTableFastHash
    };

    return ret;
}

EagleQueryComponent_List  eagle_query_component_list_create( EagleQueryComponent *components, size_t numComponents)
{
    EagleQueryComponent_List ret;

    ret.numComponents = numComponents;
    //ret.aggregateType = EAGLE_QUERY_COMPONENT_AGGREGATE_NORMAL; // TODO: Set aggregate type

    ret.components = components;

    return ret;
}

EagleQueryComponent_List  eagle_query_component_list_alloc( size_t numComponents)
{
    EagleQueryComponent_List ret;

    ret.numComponents = numComponents;
    ret.components = je_malloc( sizeof(EagleQueryComponent) * numComponents);

    return ret;
}

EagleQueryComponent eagle_query_component_calculation_create( sized_ptr_t calcStr, EagleQueryComponent_AggregateType aggregateType )
{
    EagleQueryComponent ret;

    ret.componentType = EAGLE_QUERY_COMPONENT_TYPE_CALCULATION;
    ret.aggregateType = aggregateType;

    ret.asCalculation.calcStr = calcStr;

    ret.asCalculation.numReferencedFields = 0;
    ret.asCalculation.referencedFields = NULL;

    return ret;
}

// vim: set ts=4 st=4 sw=4 expandtab :
