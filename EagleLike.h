/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleLike.h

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

    EagleLike - Implement the data structures related to the LIKE operation, and
                    the operation itself.

    Compiles an expression into a sequential tokenized form, executes brilliantly; you'll never see it.

**********************************************************************************/
#ifndef _EAGLE_LIKE_H
#define _EAGLE_LIKE_H

#include <stdint.h>

#include "EagleTypes.h"

typedef enum
{
    EAGLE_LIKE_TOKEN_CHAR = 1,
    EAGLE_LIKE_TOKEN_MATCHALL = 2

} EagleLike_Token_Type;

typedef struct
{
    uint8_t              tokenType;
    char                 tokenChar;
} EagleLike_Token;

typedef struct
{
    size_t numTokens;
    EagleLike_Token tokens[];

} EagleLike_CompiledMatch;

#define EAGLELIKE_COMPILEDMATCH_SIZE( _sizedPtr )    ( sizeof(EagleLike_CompiledMatch) + SIZED_PTR_SIZE( ( _sizedPtr ) ) * sizeof(EagleLike_Token) )

void eaglelike_compiledmatch_create( sized_ptr_t likeStr, EagleLike_CompiledMatch *ret );
bool eaglelike_does_str_match(EagleLike_CompiledMatch *compiledMatch, sized_ptr_t testStr);


#endif
