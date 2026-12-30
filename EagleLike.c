/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleLike.c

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

#include <stdio.h>
#include <stdlib.h>

#include "eagle_opt.h"

#include "EagleLike.h"
#include "EagleTypes.h"
#include "EagleAlign.h"

#include "jemalloc_or_slow.h"

void eaglelike_compiledmatch_create( sized_ptr_t likeStr, EagleLike_CompiledMatch *ret )
{
    char *curPtr = SIZED_PTR(likeStr);
    size_t likeStrSize = SIZED_PTR_SIZE(likeStr);
    size_t tokenPos = 0;

    if ( unlikely( likeStrSize == 0 ) )
    {
        goto __after_loop;
    }


    char *endPtr = curPtr + likeStrSize;

    do
    {
        char curChar = *curPtr;
        if ( unlikely(curChar == '%') )
        {
            if ( curPtr + 1 == endPtr )
            {
                ret->tokens[ tokenPos++ ] = (EagleLike_Token) { .tokenType = EAGLE_LIKE_TOKEN_MATCHALL, .tokenChar='%' };
                break;
            }
            else if ( *(curPtr + 1) == '%' )
            {
                // Double %
                ret->tokens[ tokenPos++ ] = (EagleLike_Token) { .tokenType = EAGLE_LIKE_TOKEN_CHAR, .tokenChar='%' };
                curPtr += 2;
                continue;
            }

            else
            {
                ret->tokens[ tokenPos++ ] = (EagleLike_Token) { .tokenType = EAGLE_LIKE_TOKEN_MATCHALL, .tokenChar='%' };
                curPtr++;
                continue;
            }

        } // if %
        else
        {
            ret->tokens[ tokenPos++ ] = (EagleLike_Token) { .tokenType = EAGLE_LIKE_TOKEN_CHAR, .tokenChar = curChar };
            curPtr++;
        }
    } while ( curPtr <= endPtr );

__after_loop:
    
    ret->numTokens = tokenPos;
    return;
    
}


bool eaglelike_does_str_match(EagleLike_CompiledMatch *compiledMatch, sized_ptr_t testStr)
{
    char *curPtr;
    size_t testStrSize;

    testStrSize = SIZED_PTR_SIZE(testStr);

    if ( unlikely(testStrSize == 0 ) )
    {
        // Only match a null string if we are testing against '' 
        return !!( compiledMatch->numTokens == 0 );
    }

    curPtr = SIZED_PTR(testStr);

    char *endPtr = curPtr + testStrSize;
    size_t tokenPos = 0;
    size_t tokenPosMax = compiledMatch->numTokens;

    if ( unlikely(tokenPosMax == 0 ) )
        return false; // String has a length, but we are matching no length

    do
    {
        EagleLike_Token thisToken = compiledMatch->tokens[ tokenPos++ ];

        if ( likely(thisToken.tokenType == EAGLE_LIKE_TOKEN_CHAR ) )
        {
            if ( *curPtr != thisToken.tokenChar )
                return false;

            curPtr++;
            continue;
        }
        else
        {
            // type must be MATCH_ALL
            if ( tokenPos == tokenPosMax )
            {
                // We are on a final %, we passed.
                return true;
            }

            char terminatorToken = compiledMatch->tokens[ tokenPos++ ].tokenChar;

            while ( *curPtr != terminatorToken )
            {
                curPtr++;
                if ( unlikely( curPtr == endPtr ) )
                    return false; // We never found our next token, this is a miss.
            }

            // We just matched the terminator token, so advance again.
            curPtr++; 

        }



    } while ( curPtr < endPtr );

    
    if ( tokenPos >= tokenPosMax )
        return true; // We matched all the tokens and completed the string
    else if ( tokenPos + 1 == tokenPosMax && compiledMatch->tokens[ tokenPos ].tokenType == EAGLE_LIKE_TOKEN_MATCHALL )
        return true; // We matched an exact str and ended on a matchall


    return false; // We finished the string, but did not match all of our tokens
}


