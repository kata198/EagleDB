
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <stdint.h>

#include "EagleArena.h"

#include "jemalloc_or_slow.h"


__attribute__((always_inline)) uint64_t force_64bit_alignment(uint64_t number)
{
    return ( ((uint64_t)(number)) + sizeof(void*) - 1) & ~(sizeof(void*)-1);
}

//#define force_64bit_alignment(_number) (( (_number) + sizeof(void*)) & ~(sizeof(void*)-1))


// We return this object in the arena itself, do not free it.
EagleArena *eagle_arena_create(size_t initialSize)
{
    EagleArena *arena;

    void *mapPtr;
    void *mapCurPtr;

    int zeroFd = 0;


    initialSize = force_64bit_alignment(initialSize);

//    zeroFd = open("/dev/zero", O_RDWR);
    mapPtr = mmap(NULL, initialSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, zeroFd, 0);

    if ( mapPtr == MAP_FAILED )
    {
        fprintf(stderr, "Failed to allocate memory for arena! Requested %lu bytes!\n", initialSize);
        return NULL;
    }

    // Take the first slot in the arena as the EagleArena object
    arena = (EagleArena *) mapPtr;


    arena->mapStart = mapPtr;
    arena->mapSize = initialSize;
    arena->zeroFd = zeroFd;
    arena->numItems = 0;

    arena->nextItemHere = (void*) (force_64bit_alignment((uint64_t)mapPtr) + sizeof(EagleArena));
    arena->firstItem = arena->nextItemHere;

    return arena;
}

EagleArena *eagle_arena_create_zeroed(size_t initialSize)
{
    EagleArena *arena;

    void *mapPtr;
    void *mapCurPtr;

    int zeroFd = 0;


    initialSize = force_64bit_alignment(initialSize);

    zeroFd = open("/dev/zero", O_RDWR);
    mapPtr = mmap(NULL, initialSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, zeroFd, 0);

    if ( mapPtr == MAP_FAILED )
    {
        fprintf(stderr, "Failed to allocate memory for arena! Requested %lu bytes!\n", initialSize);
        return NULL;
    }

    // Take the first slot in the arena as the EagleArena object
    arena = (EagleArena *) mapPtr;


    arena->mapStart = mapPtr;
    arena->mapSize = initialSize;
    arena->zeroFd = zeroFd;
    arena->numItems = 0;

    arena->nextItemHere = (void*) (force_64bit_alignment((uint64_t)mapPtr) + sizeof(EagleArena));
    arena->firstItem = arena->nextItemHere;

    return arena;
}

void eagle_arena_destroy(EagleArena *arena)
{
    // Copy out what we need before we free the arena object containing them
    int zeroFd = arena->zeroFd;
    void *mapStart = arena->mapStart;
    size_t mapSize = arena->mapSize;


    munmap(mapStart, mapSize);
    close(zeroFd);

    // aaaaaaaaaaaaand it's gone!

}

void* eagle_arena_malloc(EagleArena *arena, size_t numBytes)
{
    EagleArenaItem newArenaItem;

    numBytes = force_64bit_alignment(numBytes);


    EagleArenaItem *ourSlot = arena->nextItemHere;

    arena->nextItemHere = (void*)force_64bit_alignment( ((uint64_t)ourSlot) + sizeof(EagleArenaItem) + numBytes + 1);
    newArenaItem.next = arena->nextItemHere;

    newArenaItem.allocatedSize = numBytes;
    newArenaItem.isFree = false;

    memcpy(ourSlot, & newArenaItem, sizeof(EagleArenaItem) );

    return ( (char*) ourSlot) + sizeof(EagleArenaItem);;

}

void* eagle_arena_calloc( EagleArena *arena, size_t numElements, size_t elementSize )
{
    size_t numBytes = numElements * elementSize;

    void *ret;

    ret = eagle_arena_malloc(arena, numBytes);

    bool wasReused = true;
    if ( wasReused )
        memset(ret, 0x0, numBytes); // We allocated from /dev/zero so do we need this?

    return ret;
}


void eagle_arena_free(EagleArena *arena, void *item)
{
    EagleArenaItem *itemPtr;

    itemPtr = item - sizeof(EagleArenaItem);

    itemPtr->isFree = true;
}

// vim: set ts=4 st=4 sw=4 expandtab :
