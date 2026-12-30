/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleAlign.h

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

    EagleAlign.h - Memory / value alignment functions (e.x. align to 64-bit). Inline, header only.

**********************************************************************************/

#ifndef _EAGLE_ALIGN_H
#define _EAGLE_ALIGN_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

inline __attribute__((always_inline)) uint64_t align_size64(uint64_t number)
{
    return ( ((uint64_t)(number)) + sizeof(void*) - 1) & ~(sizeof(void*)-1);
}

inline __attribute__((always_inline)) uint64_t align_size32(uint64_t number)
{
    return ( ((uint64_t)(number)) + sizeof(uint32_t) - 1) & ~(sizeof(uint32_t)-1);
}

inline __attribute__((always_inline)) uint64_t align_32bytes(uint64_t number)
{
    return ( ((uint64_t)(number)) + 32 - 1 ) & ~(32-1);
}


inline __attribute__((always_inline)) void align_pad_data64(char **dataPtr, size_t origSize)
{
    size_t alignedSize = align_size64(origSize);
    size_t sizeDiff = alignedSize - origSize;

    if ( sizeDiff > 0 )
    {
        memset(*dataPtr, 0x0, sizeDiff);
        *dataPtr += sizeDiff;
    }

}

inline __attribute__((always_inline)) void align_pad_data64_with_alignment(char **dataPtr, size_t origSize, size_t alignedSize)
{
    size_t sizeDiff = alignedSize - origSize;

    if ( sizeDiff > 0 )
    {
        memset(*dataPtr, 0x0, sizeDiff);
        *dataPtr += sizeDiff;
    }

}

inline __attribute__((always_inline)) void align_offset_padding64(char **dataPtr, size_t origSize)
{
    size_t alignedSize = align_size64(origSize);
    *dataPtr += alignedSize;
}

#include <immintrin.h>

__attribute__((always_inline)) inline void memzero64(void *ptr, size_t alignedSize)
{
    // LTO shield: Map through a volatile pointer to hide loops from pattern matchers
    volatile uint8_t *byte_ptr = (volatile uint8_t *)ptr;
    size_t remaining_bytes = alignedSize;

    // 1. HEAD STAGE: Align the pointer to a 32-byte boundary
    // Since input is guaranteed 64-bit (8-byte) aligned, we check up to 3 iterations.
    while (((uintptr_t)byte_ptr & 31) != 0 && remaining_bytes >= sizeof(uint64_t))
    {
        *(volatile uint64_t *)byte_ptr = 0;
        byte_ptr        += sizeof(uint64_t);
        remaining_bytes -= sizeof(uint64_t);
    }

    // 2. CORE STAGE: The pointer is now 32-byte aligned. Run the main AVX loop.
    size_t vec_count = remaining_bytes / 32;
    if (vec_count > 0)
    {
        __m256i zero_vec = _mm256_setzero_si256();

        // Unroll by 4 for maximum pipeline saturation (processing 128 bytes per loop iteration)
        size_t i = 0;
        for (; i + 3 < vec_count; i += 4)
        {
            _mm256_stream_si256((__m256i *)(byte_ptr + (i + 0) * 32), zero_vec);
            _mm256_stream_si256((__m256i *)(byte_ptr + (i + 1) * 32), zero_vec);
            _mm256_stream_si256((__m256i *)(byte_ptr + (i + 2) * 32), zero_vec);
            _mm256_stream_si256((__m256i *)(byte_ptr + (i + 3) * 32), zero_vec);
        }

        // Clean up remaining vectors (less than 4)
        for (; i < vec_count; i++)
        {
            _mm256_stream_si256((__m256i *)(byte_ptr + i * 32), zero_vec);
        }

        byte_ptr        += vec_count * 32;
        remaining_bytes -= vec_count * 32;

        // SFENCE enforces memory visibility rules for weakly-ordered streaming stores.
        // This makes sure the hardware write-combining buffers drain immediately.
        _mm_sfence();
    }

    // 3. TAIL STAGE: Zero out the remainder in 64-bit chunks
    while (remaining_bytes >= sizeof(uint64_t))
    {
        *(volatile uint64_t *)byte_ptr = 0;
        byte_ptr        += sizeof(uint64_t);
        remaining_bytes -= sizeof(uint64_t);
    }
}




#endif
