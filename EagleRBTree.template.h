/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree.template.h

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

    EagleRBTree.template.h - The template code for Eagle's special RBTree implementation.

        Different templates are for different storage types, or other options.

        Allows range operations against any type key to uint64_t value (record id or otherwise)

        This RBTree in its primary form has NO read locks. All READ operations are possible
        at all times, even during writes to the tree. The tree can be added to, removed, reordered, everything,
        with active users completely unaware that anything is changing. And all results are correct.

        Lockfree reads on concurrently-updating tree.

        As far as I am aware, nobody has done this. If you copy the ideas below, please don't forget to give back to the community. And don't forget the code is GPL2.

        The tree is always operational, but for systems with a ton of DELETES and UPDATES on related fields, it may be useful to OPTIMIZE the table every so often and reload the tree.
        The tree will always stay balanced and perfect, but the underlying memory backing may eventually drift. This is theoretical and has never been observed, but there is a means to restore it to its freshest-state.

        In the current implementation, nodes will NOT be removed when they no longer have values. This is possible in my theories and architecture, but it is not implemented in this version, and has some advantages which may forego it being enabled by default in future versions. Millions of records still fit in a handful of layers, it's log2.


        This is used for numeric indexes, and provides a range-capable method of associating records to indexed values

        May also be used in a lockless form for internal calculations, e.x. EagleRBTree_multi64hash uses Multi64hash for keys and comparisons happen on a struct instead of scalars.
        Anything is possible, this is very tunable and awesome.

        Performance is extremely good. Comprable to HashMap on large values, but this supports range operations. It's very predictable and very cache friendly, but does contain a fair amount of branches.


**********************************************************************************/
#include <stdint.h>
#include <pthread.h>
#include <stdatomic.h>

#include "EagleDump.h"
#include "EagleTypes.h"

#include "EagleDelayedFree.h"

// You must define USE_SUFFIX, number_type, MIN_NUMBER_TYPE, MAX_NUMBER_TYPE


#undef TEMPLATE_CONCAT1
#undef TEMPLATE_CONCAT2
#undef TN

#define TEMPLATE_CONCAT_SUB(_x, _y)   _x ## _y
#define TEMPLATE_CONCAT(_x, _y)   TEMPLATE_CONCAT_SUB(_x, _y)

#define TN(_origname)   TEMPLATE_CONCAT(_origname, USE_SUFFIX)


#define MAX_BATCH_TREE_UPDATES 10



// TODO: Make a "common" rbtree file? this doesn't change
typedef enum {
    TN(EAGLE_RBTREE_COLOR_RED) = 0,
    TN(EAGLE_RBTREE_COLOR_BLACK) = 1

} TN(EagleRBTree_Color);


typedef struct
{
    record_id_t *recordIds;
    size_t numRecordIds;
    size_t maxRecordIds;
    bool isExpanding;

    pthread_mutex_t recordIdsExpandMutex;

} TN(EagleRBTree_RecordIdsInfo);

struct TN(_EagleRBTree_Node_Struct)
{
    number_type value;

    struct TN(_EagleRBTree_Node_Struct) *left;
    struct TN(_EagleRBTree_Node_Struct) *right;

    TN(EagleRBTree_Color) color;

    TN(EagleRBTree_RecordIdsInfo) *recordIdsInfo;

};

typedef struct TN(_EagleRBTree_Node_Struct) TN(EagleRBTree_Node);

typedef struct {

    TN(EagleRBTree_Node) *oldNode;
    TN(EagleRBTree_Node) *newNode;

} TN(EagleRBTree_Balance_ReplacedNode);

typedef struct {

    size_t                numOrigNodes;

    size_t                numTreeMods;

    TN(EagleRBTree_Node)  *newRoot;

    TN(EagleRBTree_Balance_ReplacedNode) origNodes[];

} TN(EagleRBTree_Balance_ReplacedNodeList);

typedef struct
{
    pthread_mutex_t     mutex;
    _Atomic size_t      numWaitingForMutex;

    TN(EagleRBTree_Balance_ReplacedNodeList) *curNodeList;

} TN(EagleRBTree_Balance_Info);


typedef struct {

    TN(EagleRBTree_Node) *root;

    size_t numNodes;

    Eagle_DelayedFree_Queue *delayedFreeQueue;

    TN(EagleRBTree_Balance_Info) balanceInfo;

    pthread_mutex_t firstInsertMutex;

} TN(EagleRBTree);


typedef typeof(record_id_t * (TN(EagleRBTree) *, number_type , size_t *)) TN(EagleRBTree_SearchFunction);


TN(EagleRBTree) *TN(eagle_rbtree_create)(void);

void TN(eagle_rbtree_destroy)(TN(EagleRBTree) *tree);

EagleDumpItem *TN(eagle_rbtree_dump)(TN(EagleRBTree) *tree);
TN(EagleRBTree) *TN(eagle_rbtree_load)(EagleDumpItem *treeDump);

TN(EagleRBTree_Node) *TN(eagle_rbtree_node_create)(number_type value, record_id_t recordId, TN(EagleRBTree_Color) color);


void TN(eagle_rbtree_node_destroy)(TN(EagleRBTree_Node) *node);
void TN(eagle_rbtree_destroy_ptr)(void *treePtr);


//////////////////////////////////////////////////////////
////////////////////////// API ///////////////////////////
//////////////////////////////////////////////////////////

// TODO: Refactor record ids to use record_id_t
void TN(eagle_rbtree_insert)(TN(EagleRBTree) *tree, number_type value, record_id_t recordId);
bool TN(eagle_rbtree_insert_nolock)(TN(EagleRBTree) *tree, number_type value, record_id_t recordId, bool forceUnique);
bool TN(eagle_rbtree_insert_several_nolock)(TN(EagleRBTree) *tree, number_type value, record_id_t_list recordIds, bool forceUnique);

// remove will just 0 the number in the slot, it will not remove the node. TODO: Actual lockless node removal
bool TN(eagle_rbtree_remove)(TN(EagleRBTree) *tree, number_type value, record_id_t recordId);

#ifndef NO_RANGE_SUPPORT

record_id_t * TN(eagle_rbtree_find_record_ids_value_gte)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_gte_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_gte_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds);

record_id_t * TN(eagle_rbtree_find_record_ids_value_gt)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_gt_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_gt_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds);

record_id_t * TN(eagle_rbtree_find_record_ids_value_lte)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_lte_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_lte_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds);

record_id_t * TN(eagle_rbtree_find_record_ids_value_lt)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_lt_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds);
record_id_t * TN(eagle_rbtree_find_record_ids_value_lt_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds);

#endif

record_id_t * TN(eagle_rbtree_find_record_ids_value_eq)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecords);
record_id_t   TN(eagle_rbtree_find_first_record_id_value_eq)(TN(EagleRBTree) *tree, number_type value, bool *didFindValue);

// TODO: Need to add a _force_int64 and _force_double variant for eq

record_id_t * TN(eagle_rbtree_find_all_record_ids)(TN(EagleRBTree) *tree, size_t *outNumRecordIds);

void TN(printTreeLevels)(TN(EagleRBTree_Node) *root);


record_id_t * TN(eagle_rbtree_find_record_ids_value_in)(TN(EagleRBTree) *tree, number_type *values, size_t numValues, size_t *outNumRecords);

// valuesRefPtrs will be a ** of size #numValues, pointing to the slot in the return list of record ids per value. So outValuesRefPtrs[1] is the matches for values[1], sized by #outNumMatchesPerValue
//    Not compatible with EAGLE_RBTREE_ALLOW_ZERO , 0 cannot be a value.
record_id_t * TN(eagle_rbtree_find_record_ids_value_in_with_associations)(TN(EagleRBTree) *tree, number_type *values, size_t numValues, size_t *outNumRecordIds, record_ids_association_info *outAssociationInfo);

TN(EagleRBTree_Node) ** TN(eagle_rbtree_collect_all_nodes)(TN(EagleRBTree) *tree, size_t *outNumCollected, size_t *outTotalNumRecordIds);

#undef TEMPLATE_CONCAT1
#undef TEMPLATE_CONCAT2
#undef TN


