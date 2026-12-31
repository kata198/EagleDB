/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleRBTree.template.c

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

    EagleRBTree.template.c - The template code for Eagle's special RBTree implementation.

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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

#include "jemalloc_or_slow.h"

#include "EagleDump.h"

#include "EagleTypes.h"
#include "EagleDelayedFree.h"

#include "EagleAlign.h"

#include "eagle_opt.h"


// You must define USE_SUFFIX, number_type, MIN_NUMBER_TYPE, MAX_NUMBER_TYPE

#undef TEMPLATE_CONCAT1
#undef TEMPLATE_CONCAT2
#undef TN

#define TEMPLATE_CONCAT_SUB(_x, _y)   _x ## _y
#define TEMPLATE_CONCAT(_x, _y)   TEMPLATE_CONCAT_SUB(_x, _y)

#define TN(_origname)   TEMPLATE_CONCAT(_origname, USE_SUFFIX)


#ifndef TCMP_LT
  #define TCMP_LT(_a, _b)    ( (_a) < (_b) )
  #define TCMP_LTE(_a, _b)   ( (_a) <= (_b) )
  #define TCMP_GT(_a, _b)    ( (_a) > (_b) )
  #define TCMP_GTE(_a, _b)   ( (_a) >= (_b) )
  #define TCMP_EQ(_a, _b)    ( (_a) == (_b) )
#endif

struct TN(_EagleRBTree_Node_Struct);

//#include "EagleRBTree.template.h"


// forward declarations
static TN(EagleRBTree_Node) * TN(eagle_rbtree_node_copy_container)( TN(EagleRBTree_Node) *oldNode );


static TN(EagleRBTree_Balance_ReplacedNodeList) * TN(eagle_rbtree_balance_replacednode_list_create)( size_t maxOrigNodes )
{
    TN(EagleRBTree_Balance_ReplacedNodeList) *nodeList;

    nodeList = je_malloc( sizeof(TN(EagleRBTree_Balance_ReplacedNodeList)) + sizeof(TN(EagleRBTree_Balance_ReplacedNode)) * maxOrigNodes );

    nodeList->numOrigNodes = 0;
    nodeList->numTreeMods  = 0;

    return nodeList;

}

static void TN(eagle_rbtree_balance_replacednode_list_destroy)( TN(EagleRBTree_Balance_ReplacedNodeList) *nodeList )
{
    je_free(nodeList);
}

static TN(EagleRBTree_Balance_ReplacedNodeList) * TN(eagle_rbtree_balance_replacednode_list_expand)( TN(EagleRBTree_Balance_ReplacedNodeList) *nodeList, size_t newMaxOrigNodes )
{
    TN(EagleRBTree_Balance_ReplacedNodeList) *newNodeList;
    TN(EagleRBTree_Balance_ReplacedNodeList) *oldNodeList;

    newNodeList = je_malloc( sizeof(TN(EagleRBTree_Balance_ReplacedNodeList)) + sizeof(TN(EagleRBTree_Balance_ReplacedNode)) * newMaxOrigNodes );

    oldNodeList = nodeList;

    memcpy( newNodeList, oldNodeList, sizeof(TN(EagleRBTree_Balance_ReplacedNodeList)) + sizeof(TN(EagleRBTree_Balance_ReplacedNode)) * oldNodeList->numOrigNodes );

    je_free(oldNodeList);

    return newNodeList;

}

static TN(EagleRBTree_Node) * TN(eagle_rbtree_balance_ghost_node) ( TN(EagleRBTree_Balance_ReplacedNodeList) *nodeList, TN(EagleRBTree_Node) *node )
{

    if ( unlikely(node == NULL ) )
        return NULL;

//    bool foundIt = false;
    TN(EagleRBTree_Node) *newNode;

    for ( size_t i=0; i < nodeList->numOrigNodes; i++ )
    {
        TN(EagleRBTree_Balance_ReplacedNode) origNodes;

        origNodes = nodeList->origNodes[i];

        // Don't allow a second copy to be made
        if( origNodes.newNode == node )
        {
            return node;
//            foundIt = true;
        }
        else if ( origNodes.oldNode == node ) // Does this ever happen?
        {
            return origNodes.newNode;
        }
    }

//    if ( foundIt )
//        return node;


    newNode = TN( eagle_rbtree_node_copy_container ) ( node );

    nodeList->origNodes [ nodeList->numOrigNodes++ ] = (TN(EagleRBTree_Balance_ReplacedNode)) { .oldNode=node, .newNode=newNode };

    return newNode;
}

// debug function to validate tree is balanced
#ifdef RBTREE_EXTRA_DEBUG_FUNCTIONS
static bool TN(isBalancedTree)(TN(EagleRBTree) *tree);
#endif

static void TN(_eagle_rbtree_insert_node)(TN(EagleRBTree) *tree, TN(EagleRBTree_Node) *newNode);


typedef enum
{
    EAGLE_RBTREE_PATH_DIR_SAME=0,
    EAGLE_RBTREE_PATH_DIR_LEFT=1,
    EAGLE_RBTREE_PATH_DIR_RIGHT=2

} TN(EagleRBTree_Path_Dir);

/*typedef struct
{
    EagleRBTree_Node *node;
    EagleRBTree_Path_Dir pathDir;

} EagleRBTree_Path;
*/

#define DEFAULT_RECORDIDS_STORAGE_SIZE 4
#define DEFAULT_RECORDIDS_FIND_SIZE 128



// forward declarations
static size_t TN(_eagle_rbtree_guess_max_height)(TN(EagleRBTree) *tree);

#if 0
void TN(_do_free) ( void *ptr )
{
    printf("Late-freeing %p\n", ptr);
    fflush(stdout);

    je_free(ptr);
}
#endif


// Functions

TN(EagleRBTree) *TN(eagle_rbtree_create)(void)
{
    TN(EagleRBTree) *ret;

    ret = je_malloc( sizeof(TN(EagleRBTree)) +
                     sizeof(pthread_mutex_t) );

    ret->root = NULL;
    ret->numNodes = 0;

    ret->balanceInfo.numWaitingForMutex = 0;
    ret->balanceInfo.curNodeList = NULL;

    ret->delayedFreeQueue = NULL;

    pthread_mutex_init( &ret->balanceInfo.mutex, NULL );
    pthread_mutex_init( &ret->firstInsertMutex, NULL );

    return ret;
}


void TN(free_node)(TN(EagleRBTree_Node) *node)
{
    if (node->left)
    {
        TN(free_node)(node->left);
    }
    if (node->right)
    {
        TN(free_node)(node->right);
    }

    TN(eagle_rbtree_node_destroy)(node);
}

void TN(eagle_rbtree_destroy)(TN(EagleRBTree) *tree)
{

    // TODO: Reimplement this to skip recursion? Maybe a stack? Maybe reassigning right nodes to walk back?
    TN(EagleRBTree_Node) *curNode;
    if ( (curNode = tree->root) != NULL )
    {
        TN(free_node)(curNode);
    }

    pthread_mutex_destroy( & tree->balanceInfo.mutex);
    pthread_mutex_destroy( & tree->firstInsertMutex);

    je_free(tree);

}

void TN(eagle_rbtree_destroy_ptr)(void *treePtr)
{
    TN(EagleRBTree) *tree;

    tree = ( TN(EagleRBTree) *) treePtr;

    TN(eagle_rbtree_destroy)(tree);
}


EagleDumpItem *TN(eagle_rbtree_dump)(TN(EagleRBTree) *tree)
{

    EagleDumpItem *dump;

    TN(EagleRBTree_Node) **allNodes;

    size_t numNodesCollected;
    size_t totalNumRecordIds;


    // Gather all nodes, but don't let the tree change while we are doing it
    pthread_mutex_lock( & tree->balanceInfo.mutex );
    allNodes = TN(eagle_rbtree_collect_all_nodes)(tree, &numNodesCollected, &totalNumRecordIds);
    pthread_mutex_unlock( & tree->balanceInfo.mutex );

    if ( unlikely(numNodesCollected == 0) )
    {
        dump = je_malloc(EAGLEDUMP_OFFSET_BYTES + sizeof(size_t));
        dump->numBytes = sizeof(size_t);
        memcpy(dump->bytes, &numNodesCollected, sizeof(size_t));
        return dump;
    }


    size_t dumpSize = (
        sizeof(size_t) + // number of nodes size t
        sizeof(number_type) * numNodesCollected + // Keys
        sizeof(size_t) * numNodesCollected + // Number of record ids
        sizeof(record_id_t) * totalNumRecordIds // The record ids
    );

    dump = je_malloc( EAGLEDUMP_OFFSET_BYTES + dumpSize );
    dump->numBytes = dumpSize;

    char *curDumpPtr = dump->bytes;

    char *numNodesCollectedPtr;
    size_t origNumNodesCollected = numNodesCollected;

    // First item - Number of nodes
    numNodesCollectedPtr = curDumpPtr;

    memcpy(curDumpPtr, &numNodesCollected, sizeof(size_t));
    curDumpPtr += sizeof(size_t);

    for ( size_t i=0; i < origNumNodesCollected; i++ )
    {
        TN(EagleRBTree_Node) *thisNode;
        size_t numRecordIds;

        thisNode = allNodes[i];

        numRecordIds = thisNode->recordIdsInfo->numRecordIds;

        if ( unlikely(numRecordIds == 0 ) )
        {
            dumpSize -= sizeof(number_type) + sizeof(size_t);
            numNodesCollected--;
            continue;
        }

        record_id_t *recordIds = thisNode->recordIdsInfo->recordIds;
        record_id_t validRecordIds[numRecordIds];

        size_t numValidRecordIds = 0;

        for( size_t recordIdsIdx=0; recordIdsIdx < numRecordIds; recordIdsIdx++ )
        {
            record_id_t thisRecordId = recordIds[ recordIdsIdx ];

            #ifndef EAGLE_RBTREE_ALLOW_ZERO
            if ( likely( thisRecordId != 0 ) )
            #endif
                validRecordIds[ numValidRecordIds++ ] = thisRecordId;
            #ifndef EAGLE_RBTREE_ALLOW_ZERO
            else
                dumpSize -= sizeof(record_id_t);
            #endif
        }

        if ( unlikely(numValidRecordIds== 0 ) )
        {
            dumpSize -= sizeof(number_type) + sizeof(size_t);
            numNodesCollected--;
            continue;
        }

        numRecordIds = numValidRecordIds;

        // Dump the key
        memcpy(curDumpPtr, &thisNode->value, sizeof(number_type));
        curDumpPtr += sizeof(number_type);


        // Dump the number of valid record ids
//        char *numberIdsPtr = curDumpPtr; // Save where this is so we can overwrite it if we trim 0s
        memcpy(curDumpPtr, &numRecordIds, sizeof(size_t));
        curDumpPtr += sizeof(size_t);

        for ( size_t recordIdIdx = 0; recordIdIdx < numRecordIds; recordIdIdx++)
        {

            record_id_t curRecordId = validRecordIds[recordIdIdx];
            memcpy(curDumpPtr, &curRecordId, sizeof(record_id_t));
            curDumpPtr += sizeof(record_id_t);
        }

    }

    // If we stripped nodes, then update our total number of nodes in the dump
    if ( numNodesCollected != origNumNodesCollected )
        memcpy( numNodesCollectedPtr, &numNodesCollected, sizeof(size_t));


    if ( curDumpPtr - dump->bytes != dumpSize )
    {
        fprintf(stderr, "RBTREE DUMP IS CORRUPT Got %lu Expected %lu\n", curDumpPtr - dump->bytes, dumpSize);
    }

    dump->numBytes = dumpSize;


    je_free(allNodes);

    return dump;
}

TN(EagleRBTree) *TN(eagle_rbtree_load)(EagleDumpItem *treeDump)
{
    TN(EagleRBTree) *ret;

    ret = TN(eagle_rbtree_create)();

    size_t numDumpedNodes; // Nodes in the dump

    size_t numNewNodes = 0; // Node count after we filter away empty nodes

    char *dumpPtr = treeDump->bytes;

    memcpy(&numDumpedNodes, dumpPtr, sizeof(size_t));
    dumpPtr += sizeof(size_t);

    if ( unlikely(numDumpedNodes == 0 ) )
        return ret;

    number_type *allValues;
    record_id_t **recordIdsForValues;
    size_t       *numRecordIdsForValue;
    size_t       *maxRecordIdsForValue;


    char *dataBlock = je_malloc(
                        (sizeof(number_type)  * numDumpedNodes) + //allValues
                        (sizeof(record_id_t*) * numDumpedNodes) + // recordIdsForValues
                        (sizeof(size_t)       * numDumpedNodes) + //numRecordIdsForValue
                        (sizeof(size_t)       * numDumpedNodes) // maxRecordIdsForValue
    );
    char *curDatablockPtr = dataBlock;

    allValues = (number_type *)curDatablockPtr;
    curDatablockPtr += (sizeof(number_type)  * numDumpedNodes);

    recordIdsForValues = (record_id_t **)curDatablockPtr;
    curDatablockPtr += (sizeof(record_id_t*) * numDumpedNodes);

    numRecordIdsForValue = (size_t *)curDatablockPtr;
    curDatablockPtr += (sizeof(size_t)       * numDumpedNodes);

    maxRecordIdsForValue = (size_t *)curDatablockPtr;
    //curDatablockPtr += (sizeof(size_t)       * numDumpedNodes);

    // Collect our data and filter out empty nodes from dump
    //   TODO: Can we just not dump empty nodes instead? Would require copying and rewriting the queue we use for the dump, and adjusting number of nodes
    for ( size_t i=0; i < numDumpedNodes; i++ )
    {
        number_type nodeValue;
        size_t numRecordIds;

        memcpy(&nodeValue, dumpPtr, sizeof(number_type));
        dumpPtr += sizeof(number_type);

        memcpy(&numRecordIds, dumpPtr, sizeof(size_t));
        dumpPtr += sizeof(size_t);

        if ( numRecordIds == 0 )
            continue; // Skip recreating empty node. We are done with node data as well.

        size_t maxStorageSize = DEFAULT_RECORDIDS_STORAGE_SIZE;
        while ( maxStorageSize < numRecordIds )
            maxStorageSize *= 4; // Less growth than during operation

        maxRecordIdsForValue[ numNewNodes ] = maxStorageSize;

        allValues[ numNewNodes ] = nodeValue;
        recordIdsForValues[ numNewNodes ] = je_malloc( maxStorageSize * sizeof(record_id_t) );
        numRecordIdsForValue[ numNewNodes ] = numRecordIds;

        memcpy(recordIdsForValues[numNewNodes], dumpPtr, numRecordIds * sizeof(record_id_t) );
        dumpPtr += numRecordIds * sizeof(record_id_t);

        numNewNodes += 1;

    }

    for ( size_t i=0; i < numNewNodes; i++ )
    {
        TN(EagleRBTree_Node) *newNode;
        TN(EagleRBTree_RecordIdsInfo) *recordIdsInfo;
        size_t numRecordIds;

        numRecordIds = numRecordIdsForValue[i];

        newNode = je_malloc( sizeof(TN(EagleRBTree_Node)) );

        newNode->value = allValues[i];
        newNode->color = TN(EAGLE_RBTREE_COLOR_RED);

        recordIdsInfo = je_malloc( sizeof( TN(EagleRBTree_RecordIdsInfo) ) );

        newNode->recordIdsInfo = recordIdsInfo;

        recordIdsInfo->numRecordIds = numRecordIds;

        recordIdsInfo->recordIds = recordIdsForValues[i]; // Reuse the list we already made
        recordIdsInfo->maxRecordIds = maxRecordIdsForValue[i];
        recordIdsInfo->isExpanding = false;

        pthread_mutex_init( & recordIdsInfo->recordIdsExpandMutex, NULL );

        newNode->left = newNode->right = NULL;

        TN(_eagle_rbtree_insert_node)(ret, newNode);

    }

    je_free(dataBlock);

    return ret;
}


TN(EagleRBTree_Node) *TN(eagle_rbtree_node_create)(number_type value, record_id_t recordId, TN(EagleRBTree_Color) color)
{
    TN(EagleRBTree_Node) *node;
    TN(EagleRBTree_RecordIdsInfo) *recordsInfo;

    node = je_malloc(sizeof(TN(EagleRBTree_Node)));


    node->value = value;
    node->color = color;

    recordsInfo = node->recordIdsInfo = je_malloc( sizeof( TN( EagleRBTree_RecordIdsInfo) ) );

    recordsInfo->maxRecordIds = DEFAULT_RECORDIDS_STORAGE_SIZE;
    recordsInfo->recordIds = je_malloc(DEFAULT_RECORDIDS_STORAGE_SIZE * sizeof(record_id_t));

    recordsInfo->isExpanding = false;

    pthread_mutex_init( & node->recordIdsInfo->recordIdsExpandMutex, NULL);


#ifndef EAGLE_RBTREE_ALLOW_ZERO
    if ( likely(recordId != 0 ) )
    {
#endif
        recordsInfo->recordIds[0] = recordId;
        recordsInfo->numRecordIds = 1;
#ifndef EAGLE_RBTREE_ALLOW_ZERO
    }
    else
    {
        recordsInfo->numRecordIds = 0;
    }
#endif

    node->left = NULL;
    node->right = NULL;

    return node;
}

static TN(EagleRBTree_Node) * TN(eagle_rbtree_node_copy_container)( TN(EagleRBTree_Node) *oldNode )
{
    TN(EagleRBTree_Node) *newNode;

    if ( oldNode == NULL )
        return NULL;

    newNode = je_malloc( sizeof( TN(EagleRBTree_Node) ) );

    *newNode = *oldNode;

    // Copy everything internally. TODO: Maybe need to wrap recordIds and numRecordIds into an atomic record_id_t_list pointer so they stay linked?
//    memcpy(newNode, oldNode, sizeof( TN(EagleRBTree_Node) ) );

    return newNode;
}

static void TN(eagle_rbtree_recordidsinfo_destroy) ( TN(EagleRBTree_RecordIdsInfo) *recordIdsInfo)
{
    pthread_mutex_destroy( & recordIdsInfo->recordIdsExpandMutex);

    je_free(recordIdsInfo->recordIds);
    je_free(recordIdsInfo);
}


void TN(eagle_rbtree_node_destroy)(TN(EagleRBTree_Node) *node)
{

    TN(eagle_rbtree_recordidsinfo_destroy)( node->recordIdsInfo);

    je_free(node);
}

#define IS_NODE_RED(_node) ( !!(_node != NULL && _node->color == TN(EAGLE_RBTREE_COLOR_RED)) )


static TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_rotateleft)(TN(EagleRBTree_Node) *node, TN(EagleRBTree_Balance_ReplacedNodeList) *replacedNodeList)
{
    TN(EagleRBTree_Node) *nodeChildRight;

    node->right = nodeChildRight = TN(eagle_rbtree_balance_ghost_node) ( replacedNodeList, node->right );

    if ( nodeChildRight->left != NULL )
    {
        nodeChildRight->left = TN( eagle_rbtree_balance_ghost_node) ( replacedNodeList, nodeChildRight->left );
    }

    node->right = nodeChildRight->left;

    nodeChildRight->left = node;
    nodeChildRight->color = node->color;

    node->color = TN(EAGLE_RBTREE_COLOR_RED);

    return nodeChildRight;
}


static TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_rotateright)(TN(EagleRBTree_Node) *node, TN(EagleRBTree_Balance_ReplacedNodeList) *replacedNodeList)
{

    TN(EagleRBTree_Node) *nodeChildLeft;

    node->left = nodeChildLeft = TN( eagle_rbtree_balance_ghost_node) ( replacedNodeList, node->left );

    if ( nodeChildLeft->right != NULL )
    {
        nodeChildLeft->right = TN(eagle_rbtree_balance_ghost_node)( replacedNodeList, nodeChildLeft->right );
    }

    node->left = nodeChildLeft->right;

    nodeChildLeft->right = node;
    nodeChildLeft->color = node->color;

    node->color = TN(EAGLE_RBTREE_COLOR_RED);

    return nodeChildLeft;
}

#define FLIP_COLOR(_color) ((_color) == TN(EAGLE_RBTREE_COLOR_BLACK) ? TN(EAGLE_RBTREE_COLOR_RED) : TN(EAGLE_RBTREE_COLOR_BLACK))

static inline void TN(_eagle_rbtree_node_flip_colors)(TN(EagleRBTree_Node) *node, TN(EagleRBTree_Balance_ReplacedNodeList) *replacedNodeList)
{
    node->color = FLIP_COLOR(node->color);

    node->left = TN( eagle_rbtree_balance_ghost_node) ( replacedNodeList, node->left );
    node->right = TN( eagle_rbtree_balance_ghost_node) ( replacedNodeList, node->right );

    node->left->color = FLIP_COLOR(node->left->color);
    node->right->color = FLIP_COLOR(node->right->color);
}


static TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_rotateleft_nocopy)(TN(EagleRBTree_Node) *node)
{
    TN(EagleRBTree_Node) *nodeChildRight;

    nodeChildRight = node->right;

    node->right = nodeChildRight->left;

    nodeChildRight->left = node;
    nodeChildRight->color = node->color;

    node->color = TN(EAGLE_RBTREE_COLOR_RED);

    return nodeChildRight;
}


static TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_rotateright_nocopy)(TN(EagleRBTree_Node) *node)
{

    TN(EagleRBTree_Node) *nodeChildLeft;

    nodeChildLeft = node->left;

    node->left = nodeChildLeft->right;

    nodeChildLeft->right = node;
    nodeChildLeft->color = node->color;

    node->color = TN(EAGLE_RBTREE_COLOR_RED);

    return nodeChildLeft;
}

static inline void TN(_eagle_rbtree_node_flip_colors_nocopy)(TN(EagleRBTree_Node) *node)
{
    node->color = FLIP_COLOR(node->color);

    node->left->color = FLIP_COLOR(node->left->color);
    node->right->color = FLIP_COLOR(node->right->color);
}

#if 0
TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_red_move_left)(TN(EagleRBTree_Node) *node)
{
    TN(_eagle_rbtree_node_flip_colors)(node);

    if ( IS_NODE_RED(node->right->left) )
    {
        node->right = TN(_eagle_rbtree_node_rotateright)(node->right);
        node = TN(_eagle_rbtree_node_rotateleft)(node);
        TN(_eagle_rbtree_node_flip_colors)(node);
    }
    return node;
}

TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_red_move_right)(TN(EagleRBTree_Node) *node)
{
    TN(_eagle_rbtree_node_flip_colors)(node);

    if ( IS_NODE_RED(node->left->left) )
    {
        node = TN(_eagle_rbtree_node_rotateright)(node);
        TN(_eagle_rbtree_node_flip_colors)(node);
    }
    return node;
}
#endif

static TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_balance)(TN(EagleRBTree_Node) *node, TN(EagleRBTree_Balance_ReplacedNodeList) *replacedNodeList, bool *didBalance)
{
    *didBalance = false;

    if ( IS_NODE_RED(node->right) && ! IS_NODE_RED(node->left) )
    {
        node = TN(_eagle_rbtree_node_rotateleft)(node, replacedNodeList);
        *didBalance = true;
    }

    if ( IS_NODE_RED(node->left) && IS_NODE_RED(node->left->left) )
    {
        node = TN(_eagle_rbtree_node_rotateright)(node, replacedNodeList);
        *didBalance = true;
    }

    if ( IS_NODE_RED(node->left) && IS_NODE_RED(node->right) )
    {
        TN(_eagle_rbtree_node_flip_colors)(node, replacedNodeList);
        *didBalance = true;
    }

    return node;
}

static TN(EagleRBTree_Node) * TN(_eagle_rbtree_node_balance_nocopy)(TN(EagleRBTree_Node) *node, bool *didBalance)
{
    *didBalance = false;

    if ( IS_NODE_RED(node->right) && ! IS_NODE_RED(node->left) )
    {
        node = TN(_eagle_rbtree_node_rotateleft_nocopy)(node);
        *didBalance = true;
    }

    if ( IS_NODE_RED(node->left) && IS_NODE_RED(node->left->left) )
    {
        node = TN(_eagle_rbtree_node_rotateright_nocopy)(node);
        *didBalance = true;
    }

    if ( IS_NODE_RED(node->left) && IS_NODE_RED(node->right) )
    {
        TN(_eagle_rbtree_node_flip_colors_nocopy)(node);
        *didBalance = true;
    }

    return node;
}


static void TN(_eagle_rbtree_add_record_id_to_existing_node)(TN(EagleRBTree) *tree, TN(EagleRBTree_Node) *node, record_id_t recordId)
{
    // TODO: This is dumb, just lock the whole node for insert and expansion both
    TN(EagleRBTree_RecordIdsInfo) *recordIdsInfo;

    recordIdsInfo = node->recordIdsInfo;

    pthread_mutex_lock( & recordIdsInfo->recordIdsExpandMutex);


    record_id_t *recordIds;

    recordIds = recordIdsInfo->recordIds;

    size_t numRecordIds = recordIdsInfo->numRecordIds;

    if ( numRecordIds + 1 >= recordIdsInfo->maxRecordIds )
    {
        size_t oldMax = recordIdsInfo->maxRecordIds;
        size_t newMax = oldMax << 2;

        record_id_t *oldRecordIds;

        recordIds =  je_malloc( newMax * sizeof(record_id_t));

        oldRecordIds = recordIdsInfo->recordIds;

        // Copy the old record ids, and then zero out the remaining so we can safely increment
        //    numRecordIds below by 1. If we are out of order, we just hit a 0 and ignore it.
        memcpy(recordIds, oldRecordIds, oldMax * sizeof(record_id_t));

        recordIdsInfo->recordIds = recordIds;
        recordIdsInfo->maxRecordIds = newMax;

        eagle_delayedfree( tree->delayedFreeQueue, oldRecordIds, je_free, 5 );
    }

    recordIds[ numRecordIds++ ] = recordId;
    recordIdsInfo->numRecordIds = numRecordIds;


    pthread_mutex_unlock(& recordIdsInfo->recordIdsExpandMutex);

    // NOTE: Should we prevent duplicate insertions here, or just trust the DB to never do that?

}

static void TN(_eagle_rbtree_add_record_id_to_existing_node_nolock)(TN(EagleRBTree) *tree, TN(EagleRBTree_Node) *node, record_id_t recordId)
{
    TN(EagleRBTree_RecordIdsInfo) *recordIdsInfo;

    recordIdsInfo = node->recordIdsInfo;

    record_id_t *recordIds;

    recordIds = recordIdsInfo->recordIds;

    size_t numRecordIds = recordIdsInfo->numRecordIds;

    if ( numRecordIds + 1 >= recordIdsInfo->maxRecordIds )
    {
        size_t oldMax = recordIdsInfo->maxRecordIds;
        size_t newMax = oldMax << 2;

        recordIds =  je_realloc(recordIds, newMax * sizeof(record_id_t));
        recordIdsInfo->recordIds = recordIds;
        recordIdsInfo->maxRecordIds = newMax;
    }

    recordIds[ numRecordIds++ ] = recordId;
    recordIdsInfo->numRecordIds = numRecordIds;


}

static void TN(_eagle_rbtree_add_record_ids_to_existing_node_nolock)(TN(EagleRBTree) *tree, TN(EagleRBTree_Node) *node, record_id_t *recordIdsToAdd, size_t numRecordIdsToAdd)
{
    TN(EagleRBTree_RecordIdsInfo) *recordIdsInfo;

    recordIdsInfo = node->recordIdsInfo;

    record_id_t *recordIds;

    recordIds = recordIdsInfo->recordIds;

    size_t numRecordIds = recordIdsInfo->numRecordIds;

    if ( numRecordIds + numRecordIdsToAdd >= recordIdsInfo->maxRecordIds )
    {
        size_t oldMax = recordIdsInfo->maxRecordIds;
        size_t newMax = (oldMax + numRecordIdsToAdd) << 1;

        // If we are going to exceed capacity, then we likely have more related data on this field, x4 it.
        recordIds =  je_realloc(recordIds, newMax * sizeof(record_id_t));

        recordIdsInfo->recordIds = recordIds;
        recordIdsInfo->maxRecordIds = newMax;
    }

    memcpy( & recordIds[ numRecordIds ], recordIdsToAdd, sizeof(record_id_t) * numRecordIdsToAdd );


    recordIdsInfo->numRecordIds += numRecordIdsToAdd;


}

static inline __attribute__((always_inline)) void TN(_eagle_rbtree_collect_record_ids_from_node)(TN(EagleRBTree_Node) *node, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    size_t numMatchedRecordIds = *outNumMatchedRecordIds;
    size_t endingSize = numMatchedRecordIds + node->recordIdsInfo->numRecordIds;

    // Expand if we are going to overrun
    if ( unlikely(endingSize >= *maxMatchedRecordIds ) )
    {
        size_t newMaxMatchedRecordIds = *maxMatchedRecordIds << 2;

        while ( endingSize >= newMaxMatchedRecordIds )
            newMaxMatchedRecordIds <<= 1;

        *maxMatchedRecordIds = newMaxMatchedRecordIds;

        outMatchedRecordIds[0] = je_realloc(*outMatchedRecordIds,  sizeof(record_id_t) * newMaxMatchedRecordIds );
    }

    TN(EagleRBTree_RecordIdsInfo) *recordIdsInfo;

    recordIdsInfo = node->recordIdsInfo;

    size_t nodeNumRecordIds;
    nodeNumRecordIds = recordIdsInfo->numRecordIds;

    record_id_t *recordIds;

    recordIds = recordIdsInfo->recordIds;


    for ( size_t i=0; i < nodeNumRecordIds; i++ )
    {
#ifndef EAGLE_RBTREE_ALLOW_ZERO
        if ( recordIds[i] == 0 )
            continue;
#endif


        outMatchedRecordIds[0][numMatchedRecordIds] = recordIds[i];
        numMatchedRecordIds++;
    }


    *outNumMatchedRecordIds = numMatchedRecordIds;
}

// TODO: Rewrite without recursion, or even better use a global list like recordsInfo for speed
//
static void TN(_eagle_rbtree_collect_all_record_ids)(TN(EagleRBTree_Node) *node, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{

    if ( node->left )
    {
        TN(_eagle_rbtree_collect_all_record_ids)(node->left, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);
    }

    if ( node->right )
    {
        TN(_eagle_rbtree_collect_all_record_ids)(node->right, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);
    }

    TN(_eagle_rbtree_collect_record_ids_from_node)( node, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

}


#ifndef NO_RANGE_SUPPORT

static void TN(_eagle_rbtree_collect_record_ids_for_range)(TN(EagleRBTree_Node) *node, number_type minValue, number_type maxValue, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    if ( !node )
        return;

    if ( TCMP_LT(node->value, minValue) )
    {
        TN(_eagle_rbtree_collect_record_ids_for_range)( node->right, minValue, maxValue, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds );
        return;
    }
    else if ( TCMP_GT(node->value,  maxValue) )
    {
        TN(_eagle_rbtree_collect_record_ids_for_range)( node->left, minValue, maxValue, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds );
        return;
    }

    // Matched node

    // Collect record ids off current node
    TN(_eagle_rbtree_collect_record_ids_from_node)( node, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

    // Descend left and right
    TN(_eagle_rbtree_collect_record_ids_for_range)( node->left, minValue, maxValue, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);
    TN(_eagle_rbtree_collect_record_ids_for_range)( node->right, minValue, maxValue, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

}



static void TN(_eagle_rbtree_collect_record_ids_for_lte)(TN(EagleRBTree) *tree, number_type maxValue, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    TN(EagleRBTree_Node) *curNode = tree->root;

    if ( unlikely(curNode == NULL ) )
    {
        *outNumMatchedRecordIds = 0;
        return;
    }

    // TODO: If we get num nodes, we can estimate this size to the maximum using powers of 2
    TN(EagleRBTree_Node) *currentStack[ TN(_eagle_rbtree_guess_max_height)(tree) ];

    unsigned int level = 0;

    do {

        // Go all the way left
        while ( curNode )
        {
            currentStack[level++] = curNode;
            curNode = curNode->left;
        }

        curNode = currentStack[ --level ];

        if ( TCMP_GT(curNode->value, maxValue) )
            return; // We are past where we need to search


        TN(_eagle_rbtree_collect_record_ids_from_node)( curNode, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

        curNode = curNode->right;

    }while ( curNode || level > 0 );

    return;

}

static void TN(_eagle_rbtree_collect_record_ids_for_lte_force_int64)(TN(EagleRBTree) *tree, int64_t maxValue, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    TN(EagleRBTree_Node) *curNode = tree->root;

    if ( unlikely(curNode == NULL ) )
    {
        *outNumMatchedRecordIds = 0;
        return;
    }

    // TODO: If we get num nodes, we can estimate this size to the maximum using powers of 2
    TN(EagleRBTree_Node) *currentStack[ TN(_eagle_rbtree_guess_max_height)(tree) ];

    unsigned int level = 0;

    do {

        // Go all the way left
        while ( curNode )
        {
            currentStack[level++] = curNode;
            curNode = curNode->left;
        }

        curNode = currentStack[ --level ];

        if ( TCMP_GT((int64_t)curNode->value, maxValue) )
            return; // We are past where we need to search


        TN(_eagle_rbtree_collect_record_ids_from_node)( curNode, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

        curNode = curNode->right;

    }while ( curNode || level > 0 );

    return;

}

static void TN(_eagle_rbtree_collect_record_ids_for_lte_force_double)(TN(EagleRBTree) *tree, double maxValue, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    TN(EagleRBTree_Node) *curNode = tree->root;

    if ( unlikely(curNode == NULL ) )
    {
        *outNumMatchedRecordIds = 0;
        return;
    }

    // TODO: If we get num nodes, we can estimate this size to the maximum using powers of 2
    TN(EagleRBTree_Node) *currentStack[ TN(_eagle_rbtree_guess_max_height)(tree) ];

    unsigned int level = 0;

    do {

        // Go all the way left
        while ( curNode )
        {
            currentStack[level++] = curNode;
            curNode = curNode->left;
        }

        curNode = currentStack[ --level ];

        if ( TCMP_GT((double)curNode->value, (double)maxValue) )
            return; // We are past where we need to search


        TN(_eagle_rbtree_collect_record_ids_from_node)( curNode, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

        curNode = curNode->right;

    }while ( curNode || level > 0 );

    return;

}

// TODO: Refactor these function calls, they all use the recursive form but we are non-recursive in newer vefsions
//
static void TN(_eagle_rbtree_collect_record_ids_for_gte)(TN(EagleRBTree) *tree, number_type minValue, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    TN(EagleRBTree_Node) *curNode = tree->root;

    TN(EagleRBTree_Node) *currentStack[ TN(_eagle_rbtree_guess_max_height)(tree) ];

    unsigned int level = 0;

    do {

        // Go all the way right
        while ( curNode )
        {
            currentStack[level++] = curNode;
            curNode = curNode->right;
        }

        curNode = currentStack[ --level ];

        if ( TCMP_LT(curNode->value, minValue) )
            return; // We are past where we need to search


        TN(_eagle_rbtree_collect_record_ids_from_node)( curNode, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

        curNode = curNode->left;

    }while ( curNode || level > 0 );

    return;

}

static void TN(_eagle_rbtree_collect_record_ids_for_gte_force_int64)(TN(EagleRBTree) *tree, int64_t maxValue, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    TN(EagleRBTree_Node) *curNode = tree->root;

    if ( unlikely(curNode == NULL ) )
    {
        *outNumMatchedRecordIds = 0;
        return;
    }

    // TODO: If we get num nodes, we can estimate this size to the maximum using powers of 2
    TN(EagleRBTree_Node) *currentStack[ TN(_eagle_rbtree_guess_max_height)(tree) ];

    unsigned int level = 0;

    do {

        // Go all the way left
        while ( curNode )
        {
            currentStack[level++] = curNode;
            curNode = curNode->right;
        }

        curNode = currentStack[ --level ];

        if ( TCMP_LT((int64_t)curNode->value, maxValue) )
            return; // We are past where we need to search


        TN(_eagle_rbtree_collect_record_ids_from_node)( curNode, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

        curNode = curNode->left;

    }while ( curNode || level > 0 );

    return;

}

static void TN(_eagle_rbtree_collect_record_ids_for_gte_force_double)(TN(EagleRBTree) *tree, double maxValue, record_id_t **outMatchedRecordIds, size_t *outNumMatchedRecordIds, size_t *maxMatchedRecordIds)
{
    TN(EagleRBTree_Node) *curNode = tree->root;

    if ( unlikely(curNode == NULL ) )
    {
        *outNumMatchedRecordIds = 0;
        return;
    }

    // TODO: If we get num nodes, we can estimate this size to the maximum using powers of 2
    TN(EagleRBTree_Node) *currentStack[ TN(_eagle_rbtree_guess_max_height)(tree) ];

    unsigned int level = 0;

    do {

        // Go all the way left
        while ( curNode )
        {
            currentStack[level++] = curNode;
            curNode = curNode->right;
        }

        curNode = currentStack[ --level ];

        if ( TCMP_LT((double)curNode->value, maxValue) )
            return; // We are past where we need to search


        TN(_eagle_rbtree_collect_record_ids_from_node)( curNode, outMatchedRecordIds, outNumMatchedRecordIds, maxMatchedRecordIds);

        curNode = curNode->left;

    }while ( curNode || level > 0 );

    return;

}

#endif // if RANGE_SUPPORT

static size_t TN(_eagle_rbtree_guess_max_height)(TN(EagleRBTree) *tree)
{
    // TODO: Store this as an attribute?
    size_t numNodes = tree->numNodes;

    // 0 1 or 2 or 3 we are going to have a max height same as the number.
    //    3 I don't think is even possible in balanced rbtree, but quick-return it anyway because it's true
    if ( unlikely(numNodes <= 3) )
    {
        if ( numNodes == 0 )
            return 1;

        return numNodes;
    }


    size_t balancedHeight = 4;

    size_t pow2 = 4;

    while ( pow2 < numNodes )
    {
        balancedHeight += 1;
        pow2 <<= 1;
    }

    //balanceHeight represents a perfectly balanced tree, which we always maintain.
    //  But to be conservative, let's assume that there are 3 additional rows possible


    return balancedHeight + 7;
}


TN(EagleRBTree_Node) ** TN(eagle_rbtree_collect_all_nodes)(TN(EagleRBTree) *tree, size_t *outNumCollected, size_t *outTotalNumRecordIds)
{
    // Make sure we always run with the right root, and don't jump to a root that was swapped
    TN(EagleRBTree) *treePtr = tree;

    TN(EagleRBTree_Node) *curNode = treePtr->root;

    if ( unlikely(curNode == NULL ) )
    {
        *outNumCollected = 0;
        *outTotalNumRecordIds = 0;
        return NULL;
    }

    size_t numNodes = treePtr->numNodes;
    size_t totalNumRecordIds = 0;


    TN(EagleRBTree_Node) **allNodesQueue = je_malloc( sizeof(TN(EagleRBTree_Node)*) * numNodes );

    size_t frontIdx;
    size_t rearIdx;

    frontIdx = 0;
    rearIdx = 0;

    // Enqueue the root
    allNodesQueue[rearIdx++] = curNode;

    size_t numCollected = 1;

    while (frontIdx < rearIdx) {
        size_t level_size = rearIdx - frontIdx; // Number of nodes at current level

        // Get all nodes at current level
        for (size_t i = 0; i < level_size; i++)
        {
            curNode = allNodesQueue[frontIdx++];
            totalNumRecordIds += curNode->recordIdsInfo->numRecordIds;

            // Add child nodes to the queue
            if (curNode->left != NULL)
            {
//                totalNumRecordIds += curNode->left->numRecordIds;
                allNodesQueue[rearIdx++] = curNode->left;
                numCollected++;
            }
            if (curNode->right != NULL)
            {
//                totalNumRecordIds += curNode->right->numRecordIds;
                allNodesQueue[rearIdx++] = curNode->right;
                numCollected++;
            }
        }
    }

/*    printf("XXX: Expected %lu found %lu nodes\n", numNodes, numCollected);
    if ( numCollected != numNodes )
    {
        printf("XXX: Expected %lu but found %lu nodes\n", numNodes, numCollected);
    }
*/

    *outNumCollected = numCollected;
    *outTotalNumRecordIds = totalNumRecordIds;

    return allNodesQueue;

}

typedef struct
{
    TN(EagleRBTree_Node) *node;
    TN(EagleRBTree_Path_Dir) pathDir;

} TN(EagleRBTree_Path_Level);


// _eagle_rbtree_copy_path_to_root - Ensures all nodes from current to parent are copied,
//         and replace them in the #pathToNode with the copies
static TN(EagleRBTree_Node) * TN(_eagle_rbtree_copy_path_to_root) (
                                            TN(EagleRBTree_Node) *rootNode,
                                            TN(EagleRBTree_Path_Level) *pathToNode, size_t nodeLevel,
                                            TN(EagleRBTree_Balance_ReplacedNodeList) *replacedNodeList
                                         )
{
    TN(EagleRBTree_Node) *newRoot;

    newRoot = TN(eagle_rbtree_balance_ghost_node) ( replacedNodeList, rootNode );

    pathToNode[0].node = newRoot;

    TN(EagleRBTree_Node) *curNode;

    curNode = newRoot;

    TN(EagleRBTree_Path_Level) prevLevel;

    prevLevel = pathToNode[0];

    for ( size_t curLevel=1; curLevel <= nodeLevel; curLevel++ )
    {
        TN(EagleRBTree_Path_Level) thisLevel;

        thisLevel = pathToNode[curLevel];

        if ( prevLevel.pathDir == EAGLE_RBTREE_PATH_DIR_LEFT )
        {
            curNode->left = TN(eagle_rbtree_balance_ghost_node) ( replacedNodeList, curNode->left );

            curNode = curNode->left;
        }
        else
        {
            curNode->right = TN(eagle_rbtree_balance_ghost_node)( replacedNodeList, curNode->right );

            curNode = curNode->right;
        }

        pathToNode[ curLevel ].node = curNode;
        prevLevel = thisLevel;
    }

    return newRoot;
}

static void TN(_eagle_rbtree_create_insert_and_balance)(
                                                    TN(EagleRBTree) *tree,
                                                    number_type value, record_id_t recordId
                                                )
{
    atomic_fetch_add( & tree->balanceInfo.numWaitingForMutex, 1 );

    pthread_mutex_lock( & tree->balanceInfo.mutex );

    atomic_fetch_sub( & tree->balanceInfo.numWaitingForMutex, 1 );

    // First, walk the tree to find our node again, its location may have changed since original search.
    size_t maxHeight = TN(_eagle_rbtree_guess_max_height)(tree);

    TN(EagleRBTree_Node) *oldRoot;
    TN(EagleRBTree_Node) *newRoot;
    TN(EagleRBTree_Node) *curNode;

    TN(EagleRBTree_Balance_ReplacedNodeList) *prevReplacedNodeList;
    TN(EagleRBTree_Balance_ReplacedNodeList) *replacedNodeList;

    // Check if we are continuing a batch, or starting a new one
    prevReplacedNodeList = (TN(EagleRBTree_Balance_ReplacedNodeList) *)tree->balanceInfo.curNodeList;


    replacedNodeList = prevReplacedNodeList; // We will recreate if we have to, otherwise reference the old one

    /*static size_t numBalance = 0;*/

    int curLevel = 0;

    if ( prevReplacedNodeList == NULL )
    {
        oldRoot = tree->root; // We already know root is not null
    }
    else
    {
        oldRoot = prevReplacedNodeList->newRoot;
        maxHeight += prevReplacedNodeList->numTreeMods; // TODO: Do a proper height calculation, need to modify the guess height function
    }

    TN(EagleRBTree_Path_Level) nodePath[maxHeight];

    curNode = oldRoot;

    while(1)
    {
        nodePath[curLevel].node = curNode; // root

        if ( TCMP_LT(value, curNode->value) )
        {
            nodePath[curLevel].pathDir = EAGLE_RBTREE_PATH_DIR_LEFT;

            if ( ! curNode->left )
            {
                break;
            }
            curNode = curNode->left;

            curLevel++;
            continue;
        }
        else if ( TCMP_GT(value, curNode->value) )
        {
            nodePath[curLevel].pathDir = EAGLE_RBTREE_PATH_DIR_RIGHT;

            if ( ! curNode->right )
            {
                break;
            }

            curNode = curNode->right;

            curLevel++;
            continue;
        }
        else
        {
            // A previous lock-holder must have created this node, no need to insert.
            TN(_eagle_rbtree_add_record_id_to_existing_node)(tree, curNode, recordId);

            if ( tree->balanceInfo.numWaitingForMutex > 0 )
            {
                // Pass the buck to the next guy to apply the currently batched insert/balance
                pthread_mutex_unlock( & tree->balanceInfo.mutex );
                return;
            }
            else
            {
                if ( tree->balanceInfo.curNodeList != NULL )
                {
                    newRoot = oldRoot;

                    goto __apply_batched_updates; // our previous did not apply because of us, so apply it for them.
                }
                else
                {
                    pthread_mutex_unlock( & tree->balanceInfo.mutex );
                    return;

                }
            }

        } // end match at cur node

    }

    //const size_t maxBalanceNodesTouched = ( ( curLevel + 1 ) * curLevel + 1 ) + 3;
    const size_t maxBalanceNodesTouched = 1024;


    if ( unlikely(prevReplacedNodeList == NULL ) )
    {
        replacedNodeList = TN(eagle_rbtree_balance_replacednode_list_create) ( maxBalanceNodesTouched );
    }
    else
    {
        replacedNodeList = TN( eagle_rbtree_balance_replacednode_list_expand) (
                prevReplacedNodeList, prevReplacedNodeList->numOrigNodes + maxBalanceNodesTouched
        );
    }

    tree->balanceInfo.curNodeList = replacedNodeList;

    // Now we have a real locked path to our node, copy the container and reference the internal pointers
    //    all the way back to root node.

    TN(EagleRBTree_Node) *newNode;

    newRoot = TN(_eagle_rbtree_copy_path_to_root)(oldRoot, nodePath, curLevel, replacedNodeList);

    replacedNodeList->newRoot = newRoot;

    newNode = TN(eagle_rbtree_node_create)( value, recordId, TN(EAGLE_RBTREE_COLOR_RED) );


    TN(EagleRBTree_Node) *parentNode;

    parentNode = nodePath[curLevel].node;

    if ( nodePath[curLevel].pathDir == EAGLE_RBTREE_PATH_DIR_LEFT )
        parentNode->left = newNode;
    else
        parentNode->right = newNode;

    // Now, balance the node.
{
        bool didBalance;
        int noRebalanceCounter = 0;

        do
        {
//            printf("Balancing %d\n", level);

            TN(EagleRBTree_Node) *thisNode = nodePath[curLevel].node;
            if ( curLevel > 0 )
            {
                TN(EagleRBTree_Node) *parentNode = nodePath[curLevel - 1].node;
                TN(EagleRBTree_Path_Dir) thisNodeDir = nodePath[curLevel - 1].pathDir;



                if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_LEFT )
                {
                    /*printf("\tBalancing left\n");

                    printf("---------- %lu ---------\n", numBalance);
                    numBalance++;

                    printf("\n\nBEFORE BALANCE: ");
                    printTreeLevels(tree->root);
                    */
                    parentNode->left = TN(_eagle_rbtree_node_balance)(thisNode, replacedNodeList, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                    /*
                    printf("\n\nAFTER BALANCE:");
                    printTreeLevels(tree->root);
                    puts("");
                    */
                }
                else //if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_RIGHT ) // Do we need an else if? Should never be _SAME
                {
                    /*
                    printf("\tBalancing right\n");

                    printf("---------- %lu ---------\n", numBalance);
                    numBalance++;

                    printf("\n\nBEFORE BALANCE: ");
                    printTreeLevels(tree->root);
                    */
                    parentNode->right = TN(_eagle_rbtree_node_balance)(thisNode, replacedNodeList, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                    /*
                    printf("\n\nAFTER BALANCE:");
                    printTreeLevels(tree->root);
                    puts("");
                    */
                }
                /*else
                    printf("NEVER SHOULD HAVE GOT HERE\n");*/

                if ( noRebalanceCounter >= 2 )
                {
                    /* We will never need to keep walking once we hit two parents of no rebalancing
                     *   because nothing is moving upward.
                     * We are done.
                     */
                    break;
                }
            }
            else
            {
                // We are setting the root node

                /*printf("---------- %lu ---------\n", numBalance);
                numBalance++;

                printf("\n\nBEFORE BALANCE: ");
                printTreeLevels(tree->root);
                */

                newRoot = TN(_eagle_rbtree_node_balance)(thisNode, replacedNodeList, &didBalance);
                newRoot->color = TN(EAGLE_RBTREE_COLOR_BLACK); // root is always black

                replacedNodeList->newRoot = newRoot;


                /*printf("\n\nAFTER BALANCE:");
                printTreeLevels(tree->root);
                puts("");*/
            }


        }while( --curLevel > -1 );

        /*if ( ! isBalancedTree(tree) )
        {
            fprintf(stderr, "NOT BALANCED!\n");
            fflush(stdout);
            fflush(stderr);
            exit(0);
        }*/
}
//    tree->numNodes++; // TODO: Ensure atomic

    size_t curNumUpdates;

    curNumUpdates = replacedNodeList->numTreeMods + 1;

    replacedNodeList->numTreeMods = curNumUpdates;

    if ( tree->balanceInfo.numWaitingForMutex == 0 )
        goto __apply_batched_updates;

    if ( curNumUpdates < MAX_BATCH_TREE_UPDATES )
    {
        // We are going to pass onto the next guy to continue updates on the ghost and maybe apply changes
        pthread_mutex_unlock( & tree->balanceInfo.mutex );
        return;
    }


__apply_batched_updates:

/*    printf("APPLYING BATCHED at %lu replacements %lu backlog\n", curNumUpdates, numWaitingForMutex);
    fflush(stdout);

    printf("Replaced node list is %p with %lu orig nodes\n", replacedNodeList, replacedNodeList->numOrigNodes);
*/
    tree->numNodes += replacedNodeList->numTreeMods;
    // swap root for new entries to use new tree
    tree->root = replacedNodeList->newRoot;

    // Clear the current node list so next guy starts a new batch
    tree->balanceInfo.curNodeList = NULL;


    // let 'er rip!
    pthread_mutex_unlock( & tree->balanceInfo.mutex );

    // TODO: Late-free the original node containers

    size_t numOrigNodes;

    numOrigNodes = replacedNodeList->numOrigNodes;

    for ( size_t i=0; i < numOrigNodes; i++ )
    {
        eagle_delayedfree( tree->delayedFreeQueue, replacedNodeList->origNodes[i].oldNode, je_free, 10);
    }


    TN(eagle_rbtree_balance_replacednode_list_destroy) (replacedNodeList);


}

//////////////////////////////////////////////////////////
////////////////////////// API ///////////////////////////
//////////////////////////////////////////////////////////

void TN(eagle_rbtree_insert)(TN(EagleRBTree) *tree, number_type value, record_id_t recordId)
{
    TN(EagleRBTree_Node) *curNode;

    curNode = tree->root;

    if ( unlikely(curNode == NULL ) )
    {
        pthread_mutex_lock( & tree->firstInsertMutex );

        if ( ( curNode = tree->root ) == NULL ) // Check if we were the first one
        {
            tree->root = TN(eagle_rbtree_node_create)(value, recordId, TN(EAGLE_RBTREE_COLOR_BLACK));
            tree->numNodes += 1;
            pthread_mutex_unlock( &tree->firstInsertMutex );
            return;
        }
        pthread_mutex_unlock( &tree->firstInsertMutex );
    }


//    printf("Max height is: %lu\n", maxHeight);

    /*static size_t numBalance = 0;*/

    while(1)
    {
        if ( TCMP_LT(value, curNode->value) )
        {
            if ( ! curNode->left )
            {
                TN(_eagle_rbtree_create_insert_and_balance)(tree, value, recordId);
                return;
                break;
            }
            curNode = curNode->left;

            continue;
        }
        else if ( TCMP_GT(value, curNode->value) )
        {
            if ( ! curNode->right )
            {
                TN(_eagle_rbtree_create_insert_and_balance)(tree, value, recordId);
                return;
            }

            curNode = curNode->right;

            continue;
        }
        else
        {
            TN(_eagle_rbtree_add_record_id_to_existing_node)(tree, curNode, recordId);
            return;
        }

    }

}

// Insert a node and don't go through the multithreaded rebalancing act.
//  Only call this from _load() or when no clients are active
static void TN(_eagle_rbtree_insert_node)(TN(EagleRBTree) *tree, TN(EagleRBTree_Node) *newNode)
{
    TN(EagleRBTree_Node) *curNode;

    curNode = tree->root;

    size_t maxHeight = TN(_eagle_rbtree_guess_max_height)(tree);

    TN(EagleRBTree_Node) *currentStack[maxHeight];
    TN(EagleRBTree_Path_Dir) pathDirs[maxHeight];


    number_type value;

    value = newNode->value;


    /*static size_t numBalance = 0;*/

    int level = 0;


    if ( likely(curNode != NULL ) )
    {
        while(1)
        {
            currentStack[level] = curNode; // root

            if ( TCMP_LT(value, curNode->value) )
            {
                pathDirs[level] = EAGLE_RBTREE_PATH_DIR_LEFT;

                if ( ! curNode->left )
                {
                    curNode->left = newNode;

                    tree->numNodes += 1;
                    break;
                }
                curNode = curNode->left;

                level++;
                continue;
            }
            else if ( TCMP_GT(value, curNode->value) )
            {
                pathDirs[level] = EAGLE_RBTREE_PATH_DIR_RIGHT;

                if ( ! curNode->right )
                {
                    curNode->right = newNode;
                    tree->numNodes += 1;
                    break;
                }

                curNode = curNode->right;

                level++;
                continue;
            }
            else
            {
                fprintf(stderr, "ERROR! TRIED TO ADD DUPLICATE NODE TO TREE!\n");
//                _eagle_rbtree_add_record_id_to_existing_node(tree, curNode, recordId);
                return;
            }

        }


        bool didBalance;
        int noRebalanceCounter = 0;

        do
        {
//            printf("Balancing %d\n", level);

            TN(EagleRBTree_Node) *thisNode = currentStack[level];
            if ( level > 0 )
            {
                TN(EagleRBTree_Node) *parentNode = currentStack[level - 1];
                TN(EagleRBTree_Path_Dir) thisNodeDir = pathDirs[level - 1];



                if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_LEFT )
                {
                    /*printf("\tBalancing left\n");

                    printf("---------- %lu ---------\n", numBalance);
                    numBalance++;

                    printf("\n\nBEFORE BALANCE: ");
                    printTreeLevels(tree->root);
                    */
                    parentNode->left = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                    /*
                    printf("\n\nAFTER BALANCE:");
                    printTreeLevels(tree->root);
                    puts("");
                    */
                }
                else //if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_RIGHT ) // Do we need an else if? Should never be _SAME
                {
                    /*
                    printf("\tBalancing right\n");

                    printf("---------- %lu ---------\n", numBalance);
                    numBalance++;

                    printf("\n\nBEFORE BALANCE: ");
                    printTreeLevels(tree->root);
                    */
                    parentNode->right = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                    /*
                    printf("\n\nAFTER BALANCE:");
                    printTreeLevels(tree->root);
                    puts("");
                    */
                }
                /*else
                    printf("NEVER SHOULD HAVE GOT HERE\n");*/

                if ( noRebalanceCounter >= 2 )
                {
                    /* We will never need to keep walking once we hit two parents of no rebalancing
                     *   because nothing is moving upward.
                     * We are done.
                     */
                    break;
                }
            }
            else
            {
                // We are setting the root node

                /*printf("---------- %lu ---------\n", numBalance);
                numBalance++;

                printf("\n\nBEFORE BALANCE: ");
                printTreeLevels(tree->root);
                */

                tree->root = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);
                tree->root->color = TN(EAGLE_RBTREE_COLOR_BLACK); // root is always black

                /*printf("\n\nAFTER BALANCE:");
                printTreeLevels(tree->root);
                puts("");*/
            }


        }while( --level > -1 );

        /*if ( ! isBalancedTree(tree) )
        {
            fprintf(stderr, "NOT BALANCED!\n");
            fflush(stdout);
            fflush(stderr);
            exit(0);
        }*/

    } // end root != null check

    else // First node
    {
        tree->root = newNode;
        tree->numNodes += 1;
        return;
    }

}


// Insert a value and don't go through the multithreaded rebalancing act.
// only call this when you are the only user of the tree
bool TN(eagle_rbtree_insert_nolock)(TN(EagleRBTree) *tree, number_type value, record_id_t recordId, bool forceUnique)
{
    TN(EagleRBTree_Node) *curNode;

    curNode = tree->root;

    size_t maxHeight = TN(_eagle_rbtree_guess_max_height)(tree);

    TN(EagleRBTree_Node) *currentStack[maxHeight];
    TN(EagleRBTree_Path_Dir) pathDirs[maxHeight];


    /*static size_t numBalance = 0;*/

    int level = 0;


    if ( likely(curNode != NULL ) )
    {
        while(1)
        {
            currentStack[level] = curNode; // root

            if ( TCMP_LT(value, curNode->value) )
            {
                pathDirs[level] = EAGLE_RBTREE_PATH_DIR_LEFT;

                if ( ! curNode->left )
                {
                    curNode->left = TN(eagle_rbtree_node_create)( value, recordId, TN(EAGLE_RBTREE_COLOR_RED) );

                    tree->numNodes += 1; // TODO: Doesnt need to be atomic here
                    break;
                }
                curNode = curNode->left;

                level++;
                continue;
            }
            else if ( TCMP_GT(value, curNode->value) )
            {
                pathDirs[level] = EAGLE_RBTREE_PATH_DIR_RIGHT;

                if ( ! curNode->right )
                {
                    curNode->right = TN(eagle_rbtree_node_create)( value, recordId, TN(EAGLE_RBTREE_COLOR_RED) );
                    tree->numNodes += 1; // TODO: Ensure atomic
                    break;
                }

                curNode = curNode->right;

                level++;
                continue;
            }
            else
            {
                if ( forceUnique == true )
                    return false;

                TN(_eagle_rbtree_add_record_id_to_existing_node_nolock)(tree, curNode, recordId);
                return true;
            }

        }

        #if 0
          fprintf(stderr, "Before balance: ");
          fflush(stderr);
          TN(printTreeLevels)(tree->root);
          fflush(stdout);
          fprintf(stderr, "\n\n");
        #endif

        bool didBalance;
        int noRebalanceCounter = 0;

        do
        {
            TN(EagleRBTree_Node) *thisNode = currentStack[level];
            if ( level > 0 )
            {
                TN(EagleRBTree_Node) *parentNode = currentStack[level - 1];
                TN(EagleRBTree_Path_Dir) thisNodeDir = pathDirs[level - 1];



                if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_LEFT )
                {
                    parentNode->left = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                }
                else //if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_RIGHT ) // Do we need an else if? Should never be _SAME
                {
                    parentNode->right = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                }
                /*else
                    printf("NEVER SHOULD HAVE GOT HERE\n");*/

                if ( noRebalanceCounter >= 2 )
                {
                    /* We will never need to keep walking once we hit two parents of no rebalancing
                     *   because nothing is moving upward.
                     * We are done.
                     */
                    break;
                }
            }
            else
            {
                // We are setting the root node

                tree->root = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);
                tree->root->color = TN(EAGLE_RBTREE_COLOR_BLACK); // root is always black
            }


        }while( --level > -1 );

        /*if ( ! isBalancedTree(tree) )
        {
            fprintf(stderr, "NOT BALANCED!\n");
            fflush(stdout);
            fflush(stderr);
            exit(0);
        }*/

    } // end root != null check

    else // First node
    {
        tree->root = TN(eagle_rbtree_node_create)( value, recordId, TN(EAGLE_RBTREE_COLOR_BLACK) );
        tree->numNodes += 1;
    }

    #if 0
      fprintf(stderr, "After balance: ");
      fflush(stderr);
      TN(printTreeLevels)(tree->root);
      fflush(stdout);
      fprintf(stderr, "\n\n");
    #endif

    return true;

}

bool TN(eagle_rbtree_insert_several_nolock)(TN(EagleRBTree) *tree, number_type value, record_id_t_list recordIds, bool forceUnique)
{
    TN(EagleRBTree_Node) *curNode;

    curNode = tree->root;

    size_t maxHeight = TN(_eagle_rbtree_guess_max_height)(tree);

    TN(EagleRBTree_Node) *currentStack[maxHeight];
    TN(EagleRBTree_Path_Dir) pathDirs[maxHeight];


    /*static size_t numBalance = 0;*/

    int level = 0;


    if ( likely(curNode != NULL ) )
    {
        while(1)
        {
            currentStack[level] = curNode; // root

            if ( TCMP_LT(value, curNode->value) )
            {
                pathDirs[level] = EAGLE_RBTREE_PATH_DIR_LEFT;

                if ( ! curNode->left )
                {
                    TN(EagleRBTree_Node) * newNode;

                    newNode = curNode->left = TN(eagle_rbtree_node_create)( value, RECORD_ID_LIST_ITEM(recordIds, 0), TN(EAGLE_RBTREE_COLOR_RED) );
                    tree->numNodes += 1;

                    if ( RECORD_ID_LIST_SIZE(recordIds) > 1 )
                    {
                        TN(_eagle_rbtree_add_record_ids_to_existing_node_nolock)( tree, newNode, & RECORD_ID_LIST_ITEM(recordIds, 1), RECORD_ID_LIST_SIZE(recordIds) - 1 );
                    }

                    break;
                }
                curNode = curNode->left;

                level++;
                continue;
            }
            else if ( TCMP_GT(value, curNode->value) )
            {
                pathDirs[level] = EAGLE_RBTREE_PATH_DIR_RIGHT;

                if ( ! curNode->right )
                {
                    TN(EagleRBTree_Node) * newNode;

                    newNode = curNode->right = TN(eagle_rbtree_node_create)( value, RECORD_ID_LIST_ITEM(recordIds, 0), TN(EAGLE_RBTREE_COLOR_RED) );
                    tree->numNodes += 1;

                    if ( RECORD_ID_LIST_SIZE(recordIds) > 1 )
                    {
                        TN(_eagle_rbtree_add_record_ids_to_existing_node_nolock)( tree, newNode, & RECORD_ID_LIST_ITEM(recordIds, 1), RECORD_ID_LIST_SIZE(recordIds) - 1 );
                    }

                    break;
                }

                curNode = curNode->right;

                level++;
                continue;
            }
            else
            {
                if ( forceUnique == true )
                    return false;

                TN(_eagle_rbtree_add_record_ids_to_existing_node_nolock)( tree, curNode, RECORD_ID_LIST_ALL(recordIds), RECORD_ID_LIST_SIZE(recordIds));
                return true;
            }

        }

        #if 0
          fprintf(stderr, "Before balance: ");
          fflush(stderr);
          TN(printTreeLevels)(tree->root);
          fflush(stdout);
          fprintf(stderr, "\n\n");
        #endif

        bool didBalance;
        int noRebalanceCounter = 0;

        do
        {
            TN(EagleRBTree_Node) *thisNode = currentStack[level];
            if ( level > 0 )
            {
                TN(EagleRBTree_Node) *parentNode = currentStack[level - 1];
                TN(EagleRBTree_Path_Dir) thisNodeDir = pathDirs[level - 1];



                if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_LEFT )
                {
                    parentNode->left = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                }
                else //if ( thisNodeDir == EAGLE_RBTREE_PATH_DIR_RIGHT ) // Do we need an else if? Should never be _SAME
                {
                    parentNode->right = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);

                    if ( didBalance == true )
                        noRebalanceCounter = 0;
                    else
                        noRebalanceCounter += 1;

                }
                /*else
                    printf("NEVER SHOULD HAVE GOT HERE\n");*/

                if ( noRebalanceCounter >= 2 )
                {
                    /* We will never need to keep walking once we hit two parents of no rebalancing
                     *   because nothing is moving upward.
                     * We are done.
                     */
                    break;
                }
            }
            else
            {
                // We are setting the root node

                tree->root = TN(_eagle_rbtree_node_balance_nocopy)(thisNode, &didBalance);
                tree->root->color = TN(EAGLE_RBTREE_COLOR_BLACK); // root is always black
            }


        }while( --level > -1 );

        /*if ( ! isBalancedTree(tree) )
        {
            fprintf(stderr, "NOT BALANCED!\n");
            fflush(stdout);
            fflush(stderr);
            exit(0);
        }*/

    } // end root != null check

    else // First node
    {
        TN(EagleRBTree_Node) *newNode;

        tree->root = newNode = TN(eagle_rbtree_node_create)( value, RECORD_ID_LIST_ITEM(recordIds, 0), TN(EAGLE_RBTREE_COLOR_BLACK) );
        tree->numNodes += 1;
        for ( size_t recordIdIdx = 1; recordIdIdx < RECORD_ID_LIST_SIZE(recordIds); recordIdIdx++ )
        {
            record_id_t thisRecordId = RECORD_ID_LIST_ITEM(recordIds, recordIdIdx );
            TN(_eagle_rbtree_add_record_id_to_existing_node_nolock)(tree, newNode, thisRecordId);
        }
    }

    #if 0
      fprintf(stderr, "After balance: ");
      fflush(stderr);
      TN(printTreeLevels)(tree->root);
      fflush(stdout);
      fprintf(stderr, "\n\n");
    #endif

    return true;

}

bool TN(eagle_rbtree_remove)(TN(EagleRBTree) *tree, number_type value, record_id_t recordId)
{

    if ( unlikely( !tree->root ) )
        return false;

    TN(EagleRBTree_Node) *curNode;

    curNode = tree->root;

    while ( curNode )
    {
        if ( TCMP_EQ(curNode->value, value) )
        {
            // Found our node, zero our record id for now
            record_id_t *recordIds;
            size_t numRecordIds;

            numRecordIds = curNode->recordIdsInfo->numRecordIds;
            recordIds = curNode->recordIdsInfo->recordIds;

            for ( size_t i=0; i < numRecordIds; i++ )
            {
                if ( recordIds[i] == recordId )
                {
                    // TODO: Inserts should search for this 0 and fill in their new id instead of appending to the list
                    recordIds[i] = 0;

                    return true;
                }
            }

        }

        else if ( TCMP_GT(curNode->value, value) )
            curNode = curNode->left;
        else
            curNode = curNode->right;

    }

    return false;
}

#ifndef NO_RANGE_SUPPORT

record_id_t * TN(eagle_rbtree_find_record_ids_value_gte)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        *outNumRecordIds = 0;
        return NULL;
    }

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_gte)(tree, value, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_gte_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        *outNumRecordIds = 0;
        return NULL;
    }

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_gte_force_int64)(tree, value, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_gte_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        *outNumRecordIds = 0;
        return NULL;
    }

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_gte_force_double)(tree, value, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_gt)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    // Cannot compare here
    if ( unlikely(value >= MAX_NUMBER_TYPE - 1 ) )
        return NULL;

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_gte)(tree, value + 1, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_gt_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    // Cannot compare here
    if ( unlikely(value >= MAX_NUMBER_TYPE - 1 ) )
        return NULL;

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_gte_force_int64)(tree, value + 1, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_gt_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    // Cannot compare here
    if ( unlikely(value >= MAX_NUMBER_TYPE - 1 ) )
        return NULL;

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_gte_force_double)(tree, value + 1, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_lte)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_lte)(tree, value, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_lte_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_lte_force_int64)(tree, value, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_lte_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_lte_force_double)(tree, value, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_lt)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    // Cannot compare here
    if ( unlikely(value == MIN_NUMBER_TYPE ) )
        return NULL;

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_lte)(tree, value - 1, &recordIds, outNumRecordIds, &maxNumRecordIds);
//    _eagle_rbtree_collect_record_ids_for_range(tree->root, MIN_NUMBER_TYPE, value - 1, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_lt_force_int64)(TN(EagleRBTree) *tree, int64_t value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    // Cannot compare here
    if ( unlikely(value == MIN_NUMBER_TYPE ) )
        return NULL;

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_lte_force_int64)(tree, value - 1, &recordIds, outNumRecordIds, &maxNumRecordIds);
//    _eagle_rbtree_collect_record_ids_for_range(tree->root, MIN_NUMBER_TYPE, value - 1, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_lt_force_double)(TN(EagleRBTree) *tree, double value, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    // Cannot compare here
    if ( unlikely(value == MIN_NUMBER_TYPE ) )
        return NULL;

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = DEFAULT_RECORDIDS_FIND_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_record_ids_for_lte_force_double)(tree, value - 1, &recordIds, outNumRecordIds, &maxNumRecordIds);
//    _eagle_rbtree_collect_record_ids_for_range(tree->root, MIN_NUMBER_TYPE, value - 1, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

#endif

record_id_t * TN(eagle_rbtree_find_record_ids_value_eq)(TN(EagleRBTree) *tree, number_type value, size_t *outNumRecords)
{
    *outNumRecords = 0;

    if ( unlikely( !tree->root ) )
        return NULL;

    TN(EagleRBTree_Node) *curNode;

    curNode = tree->root;

    while ( curNode )
    {
        if ( TCMP_EQ(curNode->value, value) )
        {
            // Found our node
            record_id_t *recordIds;
            size_t numRecordIds = curNode->recordIdsInfo->numRecordIds;

            recordIds = je_malloc( sizeof(record_id_t) * numRecordIds );

            memcpy(recordIds, curNode->recordIdsInfo->recordIds, sizeof(record_id_t) * numRecordIds );

            *outNumRecords = numRecordIds;

            return recordIds;
        }

        else if ( TCMP_GT(curNode->value, value) )
            curNode = curNode->left;
        else
            curNode = curNode->right;

    }

    return NULL;
}

record_id_t * TN(eagle_rbtree_find_all_record_ids)(TN(EagleRBTree) *tree, size_t *outNumRecordIds)
{
    *outNumRecordIds = 0;

    if ( unlikely(!tree->root) )
    {
        return NULL;
    }

    record_id_t *recordIds;
    size_t maxNumRecordIds;

    maxNumRecordIds = tree->numNodes * DEFAULT_RECORDIDS_STORAGE_SIZE;
    recordIds = je_malloc( sizeof(record_id_t) * maxNumRecordIds );

    TN(_eagle_rbtree_collect_all_record_ids)(tree->root, &recordIds, outNumRecordIds, &maxNumRecordIds);
//    _eagle_rbtree_collect_record_ids_for_range(tree->root, MIN_NUMBER_TYPE, value - 1, &recordIds, outNumRecordIds, &maxNumRecordIds);

    if ( *outNumRecordIds == 0 )
    {
        je_free(recordIds);
        return NULL;
    }
    // Resize to needed size
    recordIds = je_realloc( recordIds, sizeof(record_id_t) * *outNumRecordIds);

    return recordIds;
}

record_id_t * TN(eagle_rbtree_find_record_ids_value_in)(TN(EagleRBTree) *tree, number_type *values, size_t numValues, size_t *outNumRecords)
{
    *outNumRecords = 0;

    TN(EagleRBTree_Node) *rootNode;

    rootNode = tree->root;

    if ( unlikely( !rootNode ) )
            return NULL;

    record_id_t *recordIds;
    size_t numRecordsFound = 0;

    size_t    maxRecordIds = numValues * 4;


    recordIds = je_malloc( sizeof(record_id_t) * maxRecordIds );

    // Walk the tree for each
    for ( size_t valueIdx = 0; valueIdx < numValues; valueIdx++ )
    {
        TN(EagleRBTree_Node) *curNode;

        number_type value;

        value = values[ valueIdx ];

        curNode = rootNode; // Walk from the old tree with ghost nodes

        do
        {
            if ( TCMP_EQ(curNode->value, value) )
            {
                // Found our node
                record_id_t *theseRecordIds = curNode->recordIdsInfo->recordIds;
                size_t    numTheseRecordIds = curNode->recordIdsInfo->numRecordIds;

                if ( numRecordsFound + numTheseRecordIds >= maxRecordIds )
                {
                    maxRecordIds = (numRecordsFound + numTheseRecordIds) * 2;
                    recordIds = je_realloc( recordIds, sizeof(record_id_t) * maxRecordIds );

                }
                for ( size_t i=0; i < numTheseRecordIds ; i++ )
                {
                    record_id_t thisRecordId;

                    thisRecordId = theseRecordIds[i];
                    #ifndef EAGLE_RBTREE_ALLOW_ZERO
                    if ( likely( thisRecordId != 0 ) )
                    {
                    #endif
                        recordIds[ numRecordsFound ] = thisRecordId;
                        numRecordsFound++;
                    #ifndef EAGLE_RBTREE_ALLOW_ZERO
                    }
                    #endif
                }
                // terminate the search
                curNode = NULL;
                break;

            }

            else if ( TCMP_GT(curNode->value, value) )
                curNode = curNode->left;
            else
                curNode = curNode->right;

        } while ( curNode );

    } // for each value

    *outNumRecords = numRecordsFound;

    if ( unlikely(numRecordsFound == 0 ) )
    {
        je_free(recordIds);
        return NULL;
    }

    recordIds = je_realloc(recordIds, sizeof(record_id_t) * numRecordsFound);

    return recordIds;
}

// valuesRefPtrs will be a ** of size #numValues, pointing to the slot in the return list of record ids per value. So outValuesRefPtrs[1] is the matches for values[1], sized by #outNumMatchesPerValue
//    Not compatible with EAGLE_RBTREE_ALLOW_ZERO , 0 cannot be a value.
record_id_t * TN(eagle_rbtree_find_record_ids_value_in_with_associations)(TN(EagleRBTree) *tree, number_type *values, size_t numValues, size_t *outNumRecordIds, record_ids_association_info *outAssociationInfo)
{

    #define NO_MATCH_SENTINAL UINT64_MAX

    TN(EagleRBTree_Node) *rootNode;

    rootNode = tree->root;

    if ( unlikely( !rootNode ) )
    {
        *outNumRecordIds = 0;
        return NULL;
    }

    record_id_t *recordIds;
    size_t numFoundRecordIds = 0;

    size_t    maxRecordIds = numValues * 2;

    size_t *numMatchesPerValue;

    numMatchesPerValue = je_malloc( sizeof(size_t) * numValues );

    record_id_t **valuesRefPtrs;


    // First, this will store just the indexes, so we can realloc recordIDs. At the end, we will convert this to a list of pointers.
    valuesRefPtrs = je_malloc( sizeof( number_type *) * numValues );

    size_t *valuesRefPtrsOverloadedIdxs;

    valuesRefPtrsOverloadedIdxs = (size_t*) valuesRefPtrs;


    recordIds = je_malloc( sizeof(record_id_t) * maxRecordIds );


    // Walk the tree for each
    for ( size_t valueIdx = 0; valueIdx < numValues; valueIdx++ )
    {

        size_t numMatchedForThisValue = 0;
        size_t thisValueRecordIdsIdx = 0;

        TN(EagleRBTree_Node) *curNode;

        number_type value;

        value = values[ valueIdx ];

        curNode = rootNode; // Walk from the old tree, keep it fresh

        do
        {

            if ( TCMP_EQ(curNode->value, value) )
            {
                // Found our node
                record_id_t *theseRecordIds = curNode->recordIdsInfo->recordIds;
                size_t    numTheseRecordIds = curNode->recordIdsInfo->numRecordIds;

                thisValueRecordIdsIdx = numFoundRecordIds; // Grab the start index where the results will lay

                numMatchedForThisValue = 0;

                if ( numFoundRecordIds + numTheseRecordIds >= maxRecordIds )
                {
                    maxRecordIds = (numFoundRecordIds + numTheseRecordIds) * 2;
                    recordIds = je_realloc( recordIds, sizeof(record_id_t) * maxRecordIds );

                }
                for ( size_t i=0; i < numTheseRecordIds ; i++ )
                {
                    record_id_t thisRecordId;

                    thisRecordId = theseRecordIds[i];
                    #ifndef EAGLE_RBTREE_ALLOW_ZERO
                    if ( likely( thisRecordId != 0 ) )
                    {
                    #endif
                        recordIds[ numFoundRecordIds ] = thisRecordId;
                        numFoundRecordIds++;
                        numMatchedForThisValue++;
                    #ifndef EAGLE_RBTREE_ALLOW_ZERO
                    }
                    #endif


                }
                // terminate the search
                curNode = NULL;
                break;
            }

            else if ( TCMP_GT(curNode->value, value) )
                curNode = curNode->left;
            else
                curNode = curNode->right;

        } while ( curNode );

        numMatchesPerValue[ valueIdx ] = numMatchedForThisValue;

        if ( numMatchedForThisValue > 0 )
        {
            valuesRefPtrsOverloadedIdxs[ valueIdx ] = thisValueRecordIdsIdx;


        }
        else
        {
            valuesRefPtrsOverloadedIdxs[ valueIdx ] = NO_MATCH_SENTINAL;
        }

    } // for each value

    *outNumRecordIds = numFoundRecordIds;

    if ( unlikely(numFoundRecordIds == 0 ) )
    {
        je_free(recordIds);
        je_free(valuesRefPtrs);
        je_free(numMatchesPerValue);
        recordIds = NULL;

        *outAssociationInfo = record_ids_association_info_create_empty();

    }
    else
    {
        recordIds = je_realloc(recordIds, sizeof(record_id_t) * numFoundRecordIds );

        // Now that we are done reallocing, set our pointers
        for ( size_t valueIdx = 0; valueIdx < numValues; valueIdx++ )
        {
            size_t matchedValueIdx = valuesRefPtrsOverloadedIdxs[ valueIdx ];

            if ( unlikely( matchedValueIdx == NO_MATCH_SENTINAL ) )
            {
                valuesRefPtrs[ valueIdx ] = NULL;
            }
            else
            {
                valuesRefPtrs[ valueIdx ] = & recordIds[ matchedValueIdx ];
            }
        }

        *outAssociationInfo = record_ids_association_info_create( recordIds, numFoundRecordIds, numValues, valuesRefPtrs, numMatchesPerValue );
    }


    return recordIds;

    #undef NO_MATCH_SENTINAL
}


record_id_t TN(eagle_rbtree_find_first_record_id_value_eq)(TN(EagleRBTree) *tree, number_type value, bool *didFindValue)
{
    *didFindValue = false;

    if ( unlikely( !tree->root ) )
        return 0;

    TN(EagleRBTree_Node) *curNode;

    curNode = tree->root;

    while ( curNode )
    {
        if ( TCMP_EQ(curNode->value, value) )
        {
            // Found our node
            *didFindValue = true;

            return curNode->recordIdsInfo->recordIds[0];
        }

        else if ( TCMP_GT(curNode->value, value) )
            curNode = curNode->left;
        else
            curNode = curNode->right;

    }

    return 0;
}

#ifdef RBTREE_EXTRA_DEBUG_FUNCTIONS

static bool TN(is23Node)(TN(EagleRBTree) *tree, TN(EagleRBTree_Node) *node)
{
    if ( node == NULL )
        return true;
    if ( IS_NODE_RED(node->right) )
        return false;

    if ( node != tree->root && IS_NODE_RED(node) && IS_NODE_RED(node->left))
        return false;

    return TN(is23Node)(tree, node->left) && TN(is23Node)(tree, node->right);
}


static bool TN(isBalancedNode)(TN(EagleRBTree_Node) *node, int blackCount)
{
    if ( node == NULL )
        return blackCount == 0;

    if ( ! IS_NODE_RED(node) )
        blackCount--;

    return TN(isBalancedNode)(node->left, blackCount) && TN(isBalancedNode)(node->right, blackCount);
}



static bool TN(isBalancedTree)( TN(EagleRBTree) *tree)
{
    int blackCount = 0;
    TN(EagleRBTree_Node) *node;

    node = tree->root;

    while( node != NULL )
    {
        if ( ! IS_NODE_RED(node) )
            blackCount += 1;

        node = node->left;
    }
    return TN(isBalancedNode)(tree->root, blackCount);
}

static char **printResults;

static void TN(printInOrder)(TN(EagleRBTree_Node) *node, int depth, size_t *totalCount)
{
    if ( node == NULL )
        return;

    *totalCount += 1;

    depth++;

    TN(printInOrder)(node->left, depth, totalCount);
    sprintf(printResults[depth], "%s%lu(%s) > ", printResults[depth], node->value, node->color == TN(EAGLE_RBTREE_COLOR_BLACK) ? "black" : "red");
    TN(printInOrder)(node->right, depth, totalCount);

    printf("Depth is %d\n", depth);

}

static void TN(printTreeLevels)(TN(EagleRBTree_Node) *root) {
    if (root == NULL) {
        printf("The tree is empty.\n");
        return;
    }

    // Initialize a simple queue using an array
    int max_nodes = 20000;
    TN(EagleRBTree_Node) **queue = (TN(EagleRBTree_Node) **)je_malloc(max_nodes * sizeof(TN(EagleRBTree_Node) *));
    int front = 0, rear = 0;

    // Enqueue the root
    queue[rear++] = root;

    while (front < rear) {
        int level_size = rear - front; // Number of nodes at current level

        // Print all nodes at the current level
        for (int i = 0; i < level_size; i++) {
            TN(EagleRBTree_Node) *current = queue[front++];
            printf("%lu (%s) ", current->value,  current->color == TN(EAGLE_RBTREE_COLOR_BLACK) ? "black" : "red");

            // Add child nodes to the queue
            if (current->left != NULL) {
                queue[rear++] = current->left;
            }
            if (current->right != NULL) {
                queue[rear++] = current->right;
            }
        }
        printf("\n\n"); // Move to the next line for the next level
    }
    je_free(queue);
}

#endif


//////////////////////////////////////////////////////////
////////////////////////  TEST  //////////////////////////
//////////////////////////////////////////////////////////



//#define INCLUDE_TEST

#if 0

#ifdef INCLUDE_TEST
int main(int argc, char* argv[])
{
    EagleRBTree *tree;

    tree = eagle_rbtree_create();

    #if 0
    puts("Inserting 10...");
    eagle_rbtree_insert(tree, 10, 10);
    puts("Inserting 20...");
    eagle_rbtree_insert(tree, 20, 20);
    eagle_rbtree_insert(tree, 22, 22);
    puts("Inserting 30...");
    eagle_rbtree_insert(tree, 30, 30);
    puts("Inserting 15...");
    eagle_rbtree_insert(tree, 15, 15);
    eagle_rbtree_insert(tree, 51, 51);
    eagle_rbtree_insert(tree, 8, 8);
    #endif

    printResults = je_malloc(sizeof(char*) * 200);

    for ( int i=0; i < 100; i ++)
    {
        uint64_t thisNum;

        if ( i % 2 == 0 )
            thisNum = 170 + i * 1.1 + 1;
        else
            thisNum = 170 -  i * 1.1 + 1;

//        printf("%d: inserting %lu\n", i, thisNum);
        eagle_rbtree_insert(tree, thisNum, thisNum);

        printResults[i] = je_calloc(1024 * 1024 * 5, sizeof(char));
    }

/*    printInOrder(tree->root, -1);

    for ( int i=0; i < 100; i++ )
    {
        if ( printResults[i][0] )
            printf("%s\n", printResults[i]);
    }
*/
    printf("\n\n");

    printTreeLevels(tree->root);
    return 0;


    printf("is 23 tree? %s\n", is23Node(tree, tree->root) ? "yes" : "no" );
    printf("is balanced tree? %s\n", isBalancedTree(tree) ? "yes" : "no" );

    size_t numResults;

    eagle_rbtree_find_record_ids_value_lt(tree, 170, &numResults);

    printf("Got %lu results\n", numResults);

    return 0;
}

#else

int main(int argc, char* argv[]) {
    srand(5000);

    EagleRBTree *tree;

    tree = eagle_rbtree_create();

    /*printResults = calloc(100, sizeof(char*));
    for(int i=0; i < 100; i++)
        printResults[i] = calloc(1024 * 1024 * 2, sizeof(char));
*/
        //printf("\n=== RUN %d (%s reference numbers) ===\n",
        //       run, run == 0 ? "WITHOUT" : "WITH");

        uint64_t refs[5];
        size_t count_lt[5] = {0}, count_gt[5] = {0}, count_eq[5] = {0};

        for (int i = 0; i < 5; i++) {
            //refs[i] = rand() % 999999999 + 1;
            refs[i] = ((uint64_t)rand() << 32) | rand();
        }

        for (int thisR = 0; thisR < 5; thisR++) {
            for (int otherR = 0; otherR < 5; otherR++) {
                uint64_t val = refs[otherR];
                if (val < refs[thisR])       count_lt[thisR]++;
                else if (val > refs[thisR])  count_gt[thisR]++;
                else                         count_eq[thisR]++;
            }
        }

        //uint64_t vals[100];
        int64_t vals[14000];

        for (int i = 0; i < 14000; i++) {
            uint64_t val = ((uint64_t)rand() << 32) | rand();
            //uint64_t val = rand() % 999999999 + 1;

            vals[i] = val;

            for (int r = 0; r < 5; r++) {
                if (val < refs[r])       count_lt[r]++;
                else if (val > refs[r])  count_gt[r]++;
                else                     count_eq[r]++;
            }
        }
        //qsort(vals, sizeof(int64_t), 14000, cmp_int64);

        for (int i=0; i < 14000; i++ )
//        for (int i=0; i < 100; i++ )
        {
            uint64_t val = vals[i];
            eagle_rbtree_insert(tree, val, val);

        }

        for (int i = 0; i < 5; i++) {
            eagle_rbtree_insert(tree, refs[i], refs[i]);
        }

#if 0
    size_t numNodes = 0;

    printInOrder(tree->root, -1, &numNodes);

    printf("Collected %lu nodes\n", numNodes);


    for ( int i=0; i < 100; i++ )
    {
        if ( printResults[i][0] )
            printf("%s\n", printResults[i]);
    }

#endif
    printf("\n\n\n");

    //printTreeLevels(tree->root);

    size_t numNodes;

    EagleRBTree_Node** allNodes;

    allNodes = eagle_rbtree_collect_all_nodes(tree, &numNodes);

    //return 0;

    for (int run = 1; run < 10000 / 5 + 1; run++) {
    //for (int run = 1; run < 2; run++) {
        int errors = 0;
        for (int r = 0; r < 5; r++) {
            size_t got;
            uint64_t* res;

            res = eagle_rbtree_find_record_ids_value_lt(tree, refs[r], &got);
            if (got != count_lt[r]) { printf("FAIL lt[%d]: exp=%zu got=%zu\n", r, count_lt[r], got); errors++; }
            if (res) { for (size_t j=0; j<got; j++) if ((uint64_t)res[j] >= refs[r]) errors++; je_free(res); }

/*            res = fast_integer_index_gr(index, refs[r], &got);
            if (got != count_gt[r]) { printf("FAIL gr[%d]: exp=%zu got=%zu\n", r, count_gt[r], got); errors++; }
            if (res) { for (size_t j=0; j<got; j++) if ((uint64_t)res[j] <= refs[r]) errors++; je_free(res); }

            res = fast_integer_index_eq(index, refs[r], &got);
            size_t exp_eq = count_eq[r];
            if (got != exp_eq) { printf("FAIL eq[%d]: exp=%zu got=%zu\n", r, exp_eq, got); errors++; }
            if (res) { for (size_t j=0; j<got; j++) if ((uint64_t)res[j] != refs[r]) errors++; je_free(res); }
*/
        }

//        printf("Errors in this run: %d\n", errors);
    }
    eagle_rbtree_destroy(tree);

    return 0;
}

#endif

#endif

#undef TEMPLATE_CONCAT1
#undef TEMPLATE_CONCAT2
#undef TN
