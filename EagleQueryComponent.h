/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleQueryComponent.h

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

    EagleQueryComponent - Defines the types and functions surrounding an EagleQueryComponent.

    A query component is anything that can go in a select field, filter field, etc.

        It could be a field selection, a constant, a list of constants, or a calculation

    All query components use a union, so be very careful about adding any fields.
    Can probably refactor away some of the ones we do use.

    TODO:

        EAGLE_QUERY_COMPONENT_TYPE_FIELD I think has been eliminated as far as use, but is still present in code.

            Field and field_hashed used to be different types, but hashed would overwrite the tableName / fieldName string pointers with hashes.
              That complicated error messages, so field_hashed became the total type, and field has just been hanging around.

            Was originally the client would produce FIELD and EagleDB would convert to field hashed, but recent additions have moved some hashing requirements to EagleSQL_common

            So revisit removing this field

        Also, revisit more optimized functions which can better reuse hashes we already have calculated during the EagleSQL_common process.

**********************************************************************************/

#ifndef _EAGLE_QUERY_COMPONENT_H
#define _EAGLE_QUERY_COMPONENT_H

#include "EagleTypes.h"
#include "EagleSchema.h"


typedef enum
{
    EAGLE_QUERY_COMPONENT_TYPE_CONSTANT       =   1,
    EAGLE_QUERY_COMPONENT_TYPE_FIELD          =   2,
    EAGLE_QUERY_COMPONENT_TYPE_FIELD_HASHED   =   4,
    EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_LIST  =   8,
    EAGLE_QUERY_COMPONENT_TYPE_CALCULATION    =   16,

    EAGLE_QUERY_COMPONENT_TYPE_CONSTANT_HASHED = 32
}EagleQueryComponent_Type;


typedef enum
{
    EAGLE_QUERY_COMPONENT_FIELD_NORMAL =       0,
    EAGLE_QUERY_COMPONENT_FIELD_COUNT  =       1,
    EAGLE_QUERY_COMPONENT_FIELD_SUM    =       2,
    EAGLE_QUERY_COMPONENT_FIELD_MAX    =       4,
    EAGLE_QUERY_COMPONENT_FIELD_MIN    =       8,
    EAGLE_QUERY_COMPONENT_FIELD_AVG    =       16

} EagleQueryComponent_Field_AggregateType;


typedef struct
{
    EagleQueryComponent_Field_AggregateType aggregateType;

    sized_ptr_t tableName; // TODO: These can be made into pointers to save space, they should stay in L1
    sized_ptr_t fieldName;


} EagleQueryComponent_Field;


typedef struct
{
    // NOTE: THIS FIELD HAS TO BE ON THE TOP FOR PERFORMANCE REASONS, MAKING IT NO LONGER COMPATIBLE WITH EagleQueryComponent_Field. Remove the latter.
    uint64_t  useTableFastHash; // Always the resolved table name

    uint64_t  fieldNameFastHash;
    uint64_t  tableNameFastHash; // Could be alias, could be real table name

    EagleQueryComponent_Field_AggregateType aggregateType;

    sized_ptr_t tableName;
    sized_ptr_t fieldName;

} EagleQueryComponent_Field_Hashed;


typedef struct
{
    sized_ptr_t data;

    EagleSchema_Field_Type dataType;

} EagleQueryComponent_Constant;


typedef struct
{
    sized_ptr_t data;
    Multi64Hashes dataHashes;

} EagleQueryComponent_Constant_Hashed;

typedef struct
{
    size_t numItems;
    sized_ptr_t *items;

    Multi64Hashes *itemDataHashes; // Instead of doing a new type, to keep things simple and clean, this is NULL when hashes need to be calculated, otherwise it is list of hashes

} EagleQueryComponent_ConstantList;

typedef struct
{
    sized_ptr_t calcStr;

    EagleQueryComponent_Field_AggregateType aggregateType;

    size_t                            numReferencedFields;
    EagleQueryComponent_Field_Hashed *referencedFields; // probably client only sets calcStr and we scan it when compiling calcStr into an abstract tree or something
    range_span32                     *referencedFieldSpans;
    EagleSchema_Field_Type           *referencedFieldTypes; // TODO: Implement.


} EagleQueryComponent_Calculation;

typedef struct
{
    EagleQueryComponent_Type componentType;

    union {
        EagleQueryComponent_Field asField;
        EagleQueryComponent_Field_Hashed asFieldHashed;
        EagleQueryComponent_Constant asConstant;
        EagleQueryComponent_Constant_Hashed asConstantHashed;
        EagleQueryComponent_ConstantList asConstantList;
        EagleQueryComponent_Calculation asCalculation;
    };

} EagleQueryComponent;


typedef struct
{
    EagleQueryComponent *components;

    size_t numComponents;

} EagleQueryComponent_List;

#define EAGLE_QUERY_COMPONENT_LIST_ALL(_x)              ( (_x).components )
#define EAGLE_QUERY_COMPONENT_LIST_SIZE(_x)             ( (_x).numComponents )
#define EAGLE_QUERY_COMPONENT_LIST_ITEM(_x, _idx)       ( (_x).components[(_idx)] )
#define EAGLE_QUERY_COMPONENT_LIST_ITEM_TYPE(_x, _idx)  ( EAGLE_QUERY_COMPONENT_LIST_ITEM((_x), (_idx)).componentType )


EagleQueryComponent eagle_query_component_field_create(sized_ptr_t tableName, sized_ptr_t fieldName, EagleQueryComponent_Field_AggregateType aggregateType);

EagleQueryComponent eagle_query_component_field_hashed_create(uint64_t tableNameFastHash, uint64_t fieldNameFastHash, uint64_t useTableFastHash, EagleQueryComponent_Field_AggregateType aggregateType);
EagleQueryComponent eagle_query_component_field_hashed_create_full(sized_ptr_t tableName, uint64_t tableNameFastHash, sized_ptr_t fieldName, uint64_t fieldNameFastHash, uint64_t useTableFastHash, EagleQueryComponent_Field_AggregateType aggregateType);
EagleQueryComponent eagle_query_component_field_hashed_create_from_sptrs(sized_ptr_t tableName, sized_ptr_t fieldName, EagleQueryComponent_Field_AggregateType aggregateType);
EagleQueryComponent eagle_query_component_field_hashed_create_from_sptrs_with_usetable(sized_ptr_t tableName, sized_ptr_t fieldName, sized_ptr_t useTableName, EagleQueryComponent_Field_AggregateType aggregateType);

EagleQueryComponent eagle_query_component_constant_create(sized_ptr_t data, EagleSchema_Field_Type dataType);

EagleQueryComponent eagle_query_component_constant_hashed_create(sized_ptr_t data, Multi64Hashes dataHashes);
EagleQueryComponent eagle_query_component_constant_hashed_create_and_hash(sized_ptr_t data);
void                eagle_query_component_constant_convert_to_hashed( EagleQueryComponent *component);

EagleQueryComponent eagle_query_component_constant_list_create( size_t numItems, sized_ptr_t *items );
EagleQueryComponent eagle_query_component_constant_list_create_from_hashed_spts( size_t numItems, hashed_sized_ptr_t *items );

EagleQueryComponent eagle_query_component_constant_list_create_with_hashes( size_t numItems, sized_ptr_t *items, Multi64Hashes *itemDataHashes );

void eagle_query_component_field_convert_to_hashed( EagleQueryComponent *component );


EagleQueryComponent_List  eagle_query_component_list_create( EagleQueryComponent *components, size_t numComponents );

EagleQueryComponent_List  eagle_query_component_list_alloc( size_t numComponents);



EagleQueryComponent eagle_query_component_calculation_create( sized_ptr_t calcStr, EagleQueryComponent_Field_AggregateType aggregateType );

#endif
