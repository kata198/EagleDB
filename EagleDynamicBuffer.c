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
    EagleDynamicBuffer_Block *thisBlock;


    thisBlock = & dynamicBuffer->blocks[0];

    size_t numBlocks;

    numBlocks = dynamicBuffer->numBlocks;

    size_t curBlockNum = 0;

    char *ret;

    allocSize = align_size64(allocSize);

    do
    {
        if ( likely(thisBlock->sizeRemaining >= allocSize ) )
        {
            ret = thisBlock->nextPtr;
            thisBlock->nextPtr += allocSize;
            thisBlock->sizeRemaining -= allocSize;

            return ret;
        }

        thisBlock = & dynamicBuffer->blocks[ ++curBlockNum ];

    }  while ( curBlockNum < numBlocks );

    // Maybe this should move to the start of the function so we don't run through the list for a large alloc...
    //   I don't think a large alloc is likely though
    size_t neededSize;

    neededSize = dynamicBuffer->blockSize;

    if ( allocSize > neededSize )
        neededSize = allocSize;

    if ( curBlockNum >= dynamicBuffer->maxBlocks )
    {
        size_t newMaxBlocks;

        newMaxBlocks = dynamicBuffer->maxBlocks << 1;
        dynamicBuffer->blocks = je_realloc( dynamicBuffer->blocks, sizeof(EagleDynamicBuffer_Block) * newMaxBlocks );

        dynamicBuffer->maxBlocks = newMaxBlocks;

        thisBlock = & dynamicBuffer->blocks[ numBlocks ];
    }

    thisBlock->sizeRemaining = neededSize - allocSize;
    
    ret = thisBlock->startPtr = thisBlock->nextPtr = je_malloc( neededSize );

    thisBlock->nextPtr += allocSize;

    dynamicBuffer->numBlocks++;

    return ret;
}


