/********************************************************************************
    Eagle/EagleDB/EagleSQL -- eagle_hash.h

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

#ifndef _EAGLE_HASH_H
#define _EAGLE_HASH_H

#include <stdint.h>
#include <stddef.h>

#define USE_XXHASH 1

#include <xxhash.h>


/* Let's take a different approach to hashing.

    Instead of making a larger hash, so you have 1/N * sourceSize probability of collision in a complete hash,
     or 1/256 in a 256-bit hash, we will use statistics.

    Generate two independent hashes using different methods - fastHash (64-bit FNV) and xxHash (XXH128).
    Since they are independent events, the probability of collision is the multiplication of their individual probabilities of collision

    So we have (1/64 * 1/128) * numBytes or 1/8192 * sourceSize probability of collision, even if we only use 192 bits to represent it.

      Every combination is not possible, and it cannot be compared in such a way.
      We have uncoupled the bit size from collision probability.

    An Eagle will never collide midair.

*/

typedef struct
{
    uint64_t fastHash;
    XXH128_hash_t xxHash;

    size_t sourceSize; // NOTE: This may not be needed, but mathamatically isolates collisions to the multiplied probability
                       //        Also, this makes Multi64Hashes 32 bytes, which AVX absolutely loves, and is very cache friendly

}Multi64Hashes;

struct sized_ptr_t;

typedef struct
{
    size_t        numHashes;
    Multi64Hashes *hashes;

} Multi64Hashes_List;

void calculate_multi_hashes(struct sized_ptr_t dataPtr, Multi64Hashes *out);
bool multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems);
size_t find_multi64_in_list(Multi64Hashes needle, Multi64Hashes *haystack, size_t numHaystackItems, bool *outFoundIt);


#define multi64_hashes_list_create( _hashes, _numHashes) (Multi64Hashes_List) { .numHashes=(_hashes), .hashes=(_hashes) }

// pre-calculated fast hash of "*"
#define PRECALC_FAST_HASH_STAR (12638128926439346813ULL)

uint64_t fnv1a_64(const void *data, size_t length);

#define FAST_HASH_FUNC fnv1a_64

uint64_t fnv1a_64_sptr(struct sized_ptr_t dataPtr);
#define FAST_HASH_FUNC_SPTR         fnv1a_64_sptr


#endif
