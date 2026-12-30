/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleJoin.h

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

#ifndef _EAGLE_JOIN_H
#define _EAGLE_JOIN_H

#include "EagleTypes.h"
#include "EagleQueryComponent.h"
#include "EagleFilter.h"


typedef enum
{
    EAGLE_JOIN_TYPE_INNER = 0,
    EAGLE_JOIN_TYPE_OUTER_LEFT = 1,
    EAGLE_JOIN_TYPE_OUTER_RIGHT = 2

} EagleJoin_JoinType;

typedef struct
{
    EagleJoin_JoinType joinType;

    sized_ptr_t        joinTableName;
    uint64_t           joinTableNameFastHash;

    uint64_t           useTableFastHash;
    // TODO: Add table fast hash here

    EagleFilter        joinFilter;

} EagleJoin;


typedef struct
{
    size_t numJoins;

    EagleJoin *joins;

} EagleJoin_List;

#define EAGLE_JOIN_LIST_ALL(_x)      ( (_x).joins )
#define EAGLE_JOIN_LIST_SIZE(_x)     ( (_x).numJoins )
#define EAGLE_JOIN_LIST_ITEM(_x, _idx)     ( (_x).joins[ (_idx) ] )
#define EAGLE_JOIN_LIST_ITEM_TYPE(_x, _idx)     ( EAGLE_JOIN_LIST_ITEM((_x), (_idx)).joinType )
#define EAGLE_JOIN_LIST_ITEM_FILTER(_x, _idx)     ( EAGLE_JOIN_LIST_ITEM((_x), (_idx)).joinFilter )
#define EAGLE_JOIN_LIST_ITEM_TABLE_NAME(_x, _idx)     ( EAGLE_JOIN_LIST_ITEM((_x), (_idx)).joinTableName )

EagleJoin          eagle_join_create( EagleJoin_JoinType joinType, sized_ptr_t joinTableName, EagleFilter joinFilter);

EagleJoin_List     eagle_join_list_create( size_t numJoins, EagleJoin *joins);
EagleJoin          eagle_join_create_with_tablehash( EagleJoin_JoinType joinType, sized_ptr_t joinTableName, uint64_t joinTableNameFastHash, uint64_t useTableFastHash, EagleFilter joinFilter);


EagleJoin_List     eagle_join_list_alloc( size_t numJoins );

void               eagle_join_list_free( EagleJoin_List joinList );

#endif
