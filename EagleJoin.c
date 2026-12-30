/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleJoin.c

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

    EagleJoin - Define and implement the types related to describing a JOIN.

        Specifically, container around which table, the ON filter, and alias info

        Actual join work is performed in EagleDB.c and EagleFilterJoin.c

**********************************************************************************/

#include "EagleTypes.h"
#include "EagleQueryComponent.h"
#include "EagleFilter.h"

#include "EagleJoin.h"

#include "HashMap.h"

#include "jemalloc_or_slow.h"

EagleJoin_List EAGLEJOIN_LIST_NULL = { .numJoins=0, .joins=NULL };

EagleJoin          eagle_join_create( EagleJoin_JoinType joinType, sized_ptr_t joinTableName, EagleFilter joinFilter)
{
    EagleJoin ret;

    ret.joinType = joinType;
    ret.joinTableName = joinTableName;

    ret.joinTableNameFastHash = FAST_HASH_FUNC_SPTR( joinTableName );

    ret.useTableFastHash = 0;

    ret.joinFilter = joinFilter;

    return ret;
}

EagleJoin          eagle_join_create_with_tablehash( EagleJoin_JoinType joinType, sized_ptr_t joinTableName, uint64_t joinTableNameFastHash, uint64_t useTableFastHash, EagleFilter joinFilter)
{
    EagleJoin ret;

    ret.joinType = joinType;
    ret.joinTableName = joinTableName;

    ret.joinTableNameFastHash = joinTableNameFastHash;
    ret.useTableFastHash      = useTableFastHash;

    ret.joinFilter = joinFilter;

    return ret;
}

EagleJoin_List     eagle_join_list_create( size_t numJoins, EagleJoin *joins)
{
    EagleJoin_List ret;

    ret.numJoins = numJoins;
    ret.joins = joins;

    return ret;
}


EagleJoin_List     eagle_join_list_alloc( size_t numJoins )
{
    EagleJoin_List ret;

    ret.numJoins = numJoins;

    ret.joins = je_malloc( sizeof(EagleJoin*) * numJoins );

    return ret;

}

void               eagle_join_list_free( EagleJoin_List joinList )
{
    je_free(joinList.joins);
}


