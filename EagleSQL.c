/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleSQL.c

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

    EagleSQL.c - Old SQL conversion layer.

    Eagle is a generic database, and was originally written to be its own thing, and this provided the layer to convert from the client / possible library data to the types EagleDB expects.

    Performs things like hashing and reorganizing types.

    It doesn't really serve much purpose anymore other than being a layer of indirection between EagleSQL_common and EagleDB and handle some hashing.

    TODO: Refactor this file away completely

**********************************************************************************/

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

#include "HashMap.h"
#include "EagleFilter.h"
#include "EagleSort.h"
#include "EagleQueryComponent.h"
#include "EagleSearchResult.h"
#include "EagleJoin.h"

#include "jemalloc_or_slow.h"

#include "EagleDB.h"

#include "EagleSQL.h"

EagleDB *sqlmode_create_db(void)
{
    EagleDB *eagleDB;

    eagleDB = eagledb_create();

    return eagleDB;
}

record_id_t sqlmode_insert(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t *insertFieldNames, EagleQueryComponent_Constant *insertFieldValueConstants, size_t numInsertFields)
{

    uint64_t_list fieldNameFastHashes;

    fieldNameFastHashes = uint64_t_list_alloc( numInsertFields );

    for ( size_t i=0; i < numInsertFields; i++ )
    {
        U64_LIST_ITEM(fieldNameFastHashes, i) = FAST_HASH_FUNC_SPTR( insertFieldNames[i] );
    }


    record_id_t ret;

    ret = eagledb_insert(eagleDB, tableName, fieldNameFastHashes, insertFieldValueConstants);

    uint64_t_list_free(fieldNameFastHashes);
//    sized_ptr_t_list_free(fieldValues);

    return ret;
}


size_t      sqlmode_update(EagleDB *eagleDB, sized_ptr_t tableName, sized_ptr_t *updateFieldNames, EagleQueryComponent_List updateFieldComponentsList, EagleFilter *filter)
{
    uint64_t_list updateFieldNameFastHashes;

    size_t numUpdateFields;

    numUpdateFields = EAGLE_QUERY_COMPONENT_LIST_SIZE( updateFieldComponentsList );


    updateFieldNameFastHashes = uint64_t_list_alloc( numUpdateFields );

    for ( size_t i=0; i < numUpdateFields; i++ )
    {
        U64_LIST_ITEM(updateFieldNameFastHashes, i) = FAST_HASH_FUNC_SPTR( updateFieldNames[i] );
    }


    size_t numUpdated;

    numUpdated = eagledb_update_table_with_filters(eagleDB, tableName, updateFieldNameFastHashes, updateFieldComponentsList, filter);

    uint64_t_list_free(updateFieldNameFastHashes);

    return numUpdated;
}

