/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDynamicBuffer.c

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

    EagleDynamicBuffer - A dynamic buffer of memory which expands in block-increments,
            can be allocated from on-demand, and freed all at once.

    Useful for things that perform a lot of small allocations, rather than hitting the memory allocator for each one.

    TODO: Has a measurable performance penalty. Needs to be reimplemented, searching for the next block to satisfy requested alloc size
            becomes very expensive once the first block is cleared.

          Probably needs to only keep one reference to the next available block, and disregard it completely for any failed allocation

    Used throughout filtering staging process

**********************************************************************************/

#include <stdint.h>
#include <stdlib.h>

#include "eagle_opt.h"

#include "EagleDynamicBuffer.h"
#include "EagleAlign.h"

#include "jemalloc_or_slow.h"


EagleDynamicBuffer * eagle_dynamic_buffer_create( size_t blockSize )
{
    EagleDynamicBuffer *ret;
    EagleDynamicBuffer_Block *firstBlock;

    ret = je_malloc( sizeof(EagleDynamicBuffer) );

    ret->numBlocks = 1;
    ret->maxBlocks =  EAGLE_DYNAMIC_BUFFER_DEFAULT_MAX_BLOCKS;
    ret->blockSize = blockSize;

    ret->blocks = je_malloc( sizeof(EagleDynamicBuffer_Block) * EAGLE_DYNAMIC_BUFFER_DEFAULT_MAX_BLOCKS );

    firstBlock = & ret->blocks[0];

    firstBlock->sizeRemaining = blockSize;
    firstBlock->startPtr = firstBlock->nextPtr = je_malloc( blockSize );

    ret->curSourceBlock = firstBlock;

    return ret;

}

void eagle_dynamic_buffer_destroy( EagleDynamicBuffer *dynamicBuffer )
{
    size_t numBlocks;

    numBlocks = dynamicBuffer->numBlocks;

    for ( size_t i=0; i < numBlocks; i++ )
    {
        EagleDynamicBuffer_Block *thisBlockPtr = & dynamicBuffer->blocks[i];

        je_free(thisBlockPtr->startPtr);
    }

    je_free( dynamicBuffer->blocks );

    je_free( dynamicBuffer );


}

void * eagle_dynamic_buffer_alloc( EagleDynamicBuffer *dynamicBuffer, size_t allocSize )
{

    EagleDynamicBuffer_Block *curSourceBlock;

    curSourceBlock = dynamicBuffer->curSourceBlock;

    size_t numBlocks;

    numBlocks = dynamicBuffer->numBlocks;

    char *ret;

    allocSize = align_size64(allocSize);

    if ( likely(curSourceBlock->sizeRemaining >= allocSize ) )
    {
        ret = curSourceBlock->nextPtr;
        curSourceBlock->nextPtr += allocSize;
        curSourceBlock->sizeRemaining -= allocSize;

        return ret;
    }

    // Maybe this should move to the start of the function so we don't run through the list for a large alloc...
    //   I don't think a large alloc is likely though
    size_t neededSize;

    neededSize = dynamicBuffer->blockSize;

    if ( unlikely(allocSize > neededSize * .9 )) // If one big allocation bigger than our block size, add some room
        neededSize += allocSize;

    if ( dynamicBuffer->numBlocks + 1 >= dynamicBuffer->maxBlocks )
    {
        size_t newMaxBlocks;

        newMaxBlocks = dynamicBuffer->maxBlocks << 1;
        dynamicBuffer->blocks = je_realloc( dynamicBuffer->blocks, sizeof(EagleDynamicBuffer_Block) * newMaxBlocks );

        dynamicBuffer->maxBlocks = newMaxBlocks;

    }

    // Move onto the next block
    curSourceBlock = & dynamicBuffer->blocks[ numBlocks ];
    curSourceBlock->sizeRemaining = neededSize - allocSize;
    
    ret = curSourceBlock->startPtr = je_malloc( neededSize );

    curSourceBlock->nextPtr = ret + allocSize;

    // Move the cur source block to our new block
    dynamicBuffer->curSourceBlock = curSourceBlock;

    curSourceBlock->nextPtr += allocSize;

    dynamicBuffer->numBlocks++;

    return ret;
}


