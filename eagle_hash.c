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

