/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleDynamicBuffer.h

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
#ifndef _EAGLE_DYNAMIC_BUFFER_H
#define _EAGLE_DYNAMIC_BUFFER_H

typedef struct
{
    size_t sizeRemaining;

    char *nextPtr;
    char *startPtr;

} EagleDynamicBuffer_Block;

// TODO: Make sizeRemaining its own array to fix the speed issue

typedef struct
{
    size_t numBlocks;
    size_t maxBlocks;

    size_t blockSize;

    EagleDynamicBuffer_Block *blocks;

    EagleDynamicBuffer_Block *curSourceBlock;

} EagleDynamicBuffer;

#define EAGLE_DYNAMIC_BUFFER_DEFAULT_MAX_BLOCKS 2


EagleDynamicBuffer * eagle_dynamic_buffer_create( size_t initialSize );

void eagle_dynamic_buffer_destroy( EagleDynamicBuffer *dynamicBuffer );

void * eagle_dynamic_buffer_alloc( EagleDynamicBuffer *dynamicBuffer, size_t allocSize );


#endif
