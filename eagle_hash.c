/********************************************************************************
    Eagle/EagleDB/EagleSQL -- eagle_hash.c

    Copyright (c) 2026, 2027 Timothy Savannah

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

    eagle_hash - Define types and related methods for Multi64Hashes

**********************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#include "eagle_hash.h"

#include "EagleTypes.h"


void calculate_multi_hashes(sized_ptr_t dataPtr, Multi64Hashes *out)
{
    out->fastHash = fnv1a_64_sptr( dataPtr );

    out->xxHash = XXH3_128bits( SIZED_PTR_AS(dataPtr, char*),SIZED_PTR_SIZE(dataPtr));

    out->sourceSize = SIZED_PTR_SIZE(dataPtr);
}

bool multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems)
{
    for ( size_t i=0; i < numHaystackItems; i++ )
    {
        if ( memcmp( & needle, & haystack[i], sizeof(Multi64Hashes) ) == 0 )
            return true;
    }
    return false;

}

size_t find_multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems, bool *outFoundIt)
{
    for ( size_t i=0; i < numHaystackItems; i++ )
    {
        if ( memcmp( & needle, & haystack[i], sizeof(Multi64Hashes) ) == 0 )
        {
            *outFoundIt = true;
            return i;
        }
    }

    *outFoundIt = false;
    return 0;

}

#define FNV_OFFSET_BASIS_64 14695981039346656037ULL
#define FNV_PRIME_64 1099511628211ULL

uint64_t fnv1a_64(const void *data, size_t length)
{
    const unsigned char *byte_ptr = (const unsigned char *)data;
    uint64_t hash = FNV_OFFSET_BASIS_64;

    for (size_t i = 0; i < length; i++) {
        hash ^= byte_ptr[i];
        hash *= FNV_PRIME_64;
    }

    return hash;
}

uint64_t fnv1a_64_sptr(sized_ptr_t dataPtr)
{
    size_t length = SIZED_PTR_SIZE(dataPtr);
    const unsigned char *byte_ptr = SIZED_PTR_AS(dataPtr, const unsigned char *);
    uint64_t hash = FNV_OFFSET_BASIS_64;

    for (size_t i = 0; i < length; i++) {
        hash ^= byte_ptr[i];
        hash *= FNV_PRIME_64;
    }

    return hash;
}

