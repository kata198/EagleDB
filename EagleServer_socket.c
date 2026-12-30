/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleServer_socket.c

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

    EagleServer_socket - Common functions between server/client related to socket work.

**********************************************************************************/

#include "EagleServer.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "jemalloc_or_slow.h"


#define DEFAULT_BUFFER_CAPACITY (SERVER_RECV_CHUNK_SIZE * 2.2 )



static void compactRecvBuffer(Socket_Buffers *sockBuffers)
{
    ssize_t remaining;

    if (sockBuffers->parseOffset == 0)
        return;

    remaining = sockBuffers->recvBufferSize - sockBuffers->parseOffset;
    if (remaining > 0)
        memmove(sockBuffers->recvBuffer, sockBuffers->recvBuffer + sockBuffers->parseOffset, remaining);

    sockBuffers->recvBufferSize = remaining;
    sockBuffers->parseOffset = 0;
    if (sockBuffers->recvBuffer != NULL)
        sockBuffers->recvBuffer[sockBuffers->recvBufferSize] = '\0';
}

static int setNonBlocking(int fd)
{
    int flags;

    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return -1;
    return 0;
}

Socket_Buffers * socket_buffers_create(int socketFd)
{
    Socket_Buffers *ret;

    ret = je_malloc( sizeof(Socket_Buffers) );

    ret->fd = socketFd;

    ret->recvBuffer = je_malloc( sizeof(char*) * DEFAULT_BUFFER_CAPACITY );
    ret->recvBufferSize = 0;

    ret->recvBufferMaxSize = DEFAULT_BUFFER_CAPACITY;

    ret->parseOffset = 0;

    ret->commandScratch = je_malloc( sizeof(char*) * DEFAULT_BUFFER_CAPACITY );;
    ret->commandScratchMaxSize = DEFAULT_BUFFER_CAPACITY;

    ret->peerWriteClosed = 0;

    setNonBlocking(socketFd);

    return ret;

}

void socket_buffers_destroy(Socket_Buffers *socketBuffers)
{
    if ( likely(socketBuffers->fd >= 0) )
    {
        close(socketBuffers->fd);
    }

    je_free(socketBuffers->recvBuffer);
    je_free(socketBuffers->commandScratch);

    je_free(socketBuffers);
}

// Drains all available data directly into the buffer
static int drain_all_available_on_sockbuffers(Socket_Buffers *sockBuffers)
{
    ssize_t nread;
    size_t neededSize;
    int gotAnything;

    if (sockBuffers->peerWriteClosed)
        return 0;

    gotAnything = 0;

    while ( 1 )
    {
        compactRecvBuffer(sockBuffers);

        neededSize = sockBuffers->recvBufferSize + SERVER_RECV_CHUNK_SIZE + 1;
        if (neededSize > SERVER_MAX_ACCUM_SIZE)
        {
            if (gotAnything)
                return 1;
            fprintf(stderr, "drain_all_available_on_sockbuffers: accum buffer exceeded %lu bytes\n",
                    (unsigned long)SERVER_MAX_ACCUM_SIZE);
            return -1;
        }

        size_t maxSize;
        maxSize = sockBuffers->recvBufferMaxSize;

        if ( unlikely( neededSize >= maxSize ) )
        {
            maxSize <<= 1;
            while ( maxSize <= neededSize )
                maxSize <<= 1;

            sockBuffers->recvBuffer = je_realloc( sockBuffers->recvBuffer, sizeof(char*) * maxSize );
//            printf("EXPANDING CAPACITY (recv buffer) FROM %lu TO %lu\n", sockBuffers->recvBufferMaxSize, maxSize);
            sockBuffers->recvBufferMaxSize = maxSize;
        }

        nread = read(sockBuffers->fd,
                sockBuffers->recvBuffer + sockBuffers->recvBufferSize,
                SERVER_RECV_CHUNK_SIZE);
        if (nread < 0)
        {
            if (errno == EINTR)
            {
                if (GOT_INTERRUPT)
                    return -1;
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return sockBuffers->peerWriteClosed ? 0 : 1;
            return -1;
        }

        if (nread == 0)
        {
            sockBuffers->peerWriteClosed = 1;
            return 0;
        }

        sockBuffers->recvBufferSize += (size_t)nread;
        sockBuffers->recvBuffer[sockBuffers->recvBufferSize] = '\0';
        gotAnything = 1;
    }
}

static bool poll_and_wait_for_socket(Socket_Buffers *sockBuffers, bool needWrite)
{
    struct pollfd pollFd;
    int ready;

    pollFd.fd = sockBuffers->fd;

    pollFd.events = needWrite ? POLLIN | POLLOUT : POLLIN;

    pollFd.revents = 0;

    while ( 1 )
    {
        if (GOT_INTERRUPT)
            return false;

        int pollResult;

        pollResult = poll(&pollFd, 1, 250);
        if (unlikely(pollResult < 0))
        {
            if (errno == EINTR)
                continue;
            return false;
        }

        if (pollResult == 0)
            continue; // not ready

        if (pollFd.revents & (POLLERR | POLLNVAL))
            return false; // error


        if (pollFd.revents & POLLIN)
        {
            if (drain_all_available_on_sockbuffers(sockBuffers) < 0)
                return false;
        }

        if (needWrite && (pollFd.revents & (POLLOUT | POLLHUP)))
            return true;
        if (!needWrite && (pollFd.revents & (POLLIN | POLLHUP)))
            return true;
    }
}

void write_sptr_to_socketbuffers(Socket_Buffers *sockBuffers, sized_ptr_t itemToPrint)
{
    char *cursor;
    size_t numBytesToPrint;
    ssize_t numBytesWrote;

    if ( unlikely(sockBuffers == NULL || sockBuffers->fd < 0))
        return;

    if ( unlikely(SIZED_PTR_IS_NULL(itemToPrint)) )
        return;

    cursor = SIZED_PTR_AS(itemToPrint, char*);
    numBytesToPrint = SIZED_PTR_SIZE(itemToPrint);

    do
    {
        if (GOT_INTERRUPT)
            return;

        numBytesWrote = write(sockBuffers->fd, cursor, numBytesToPrint);
        if (numBytesWrote < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
            {
                // Make some room for the client and server to talk
                if (drain_all_available_on_sockbuffers(sockBuffers) < 0)
                    return;

                if ( ! poll_and_wait_for_socket(sockBuffers, true) )
                    return;

                continue;

            }
            if (errno != EPIPE)
                fprintf(stderr, "Failed to write.\n");

            return;
        }
        if ( unlikely( numBytesWrote == 0) )
            return;

        cursor = & cursor[numBytesWrote];
        numBytesToPrint -= numBytesWrote;

    } while ( numBytesToPrint > 0 );
}


sized_ptr_t get_next_command_server(char **nextLoadedContentsPtr, char *endPtr,
        char *destBuffer, size_t destMaxSize, int flushRemainder)
{
    char *origStartPtr;
    char *startPtr;
    char *curPtr;
    char inStr;
    char curChar;

    char *curDestBuffer;

    curDestBuffer = destBuffer;

    size_t validSize;
    size_t stringSize = 0;

    if (nextLoadedContentsPtr == NULL || *nextLoadedContentsPtr == NULL || endPtr == NULL)
        return SIZED_PTR_NULL;

    startPtr = *nextLoadedContentsPtr;
    curPtr = startPtr;

_startOver:

    if (curPtr >= endPtr)
    {
        *nextLoadedContentsPtr = NULL;
        return SIZED_PTR_NULL;
    }

    while (curPtr < endPtr && (*curPtr == '\0' || isspace((unsigned char)*curPtr)))
        curPtr++;

    startPtr = curPtr;

    origStartPtr = startPtr;

    if (curPtr >= endPtr)
    {
        *nextLoadedContentsPtr = NULL;
        return SIZED_PTR_NULL;
    }

    inStr = 0;

    while (curPtr < endPtr && (curChar = *curPtr) != '\0')
    {
        if (inStr)
        {
            /* Same rule as the CLI example: a matching quote ends the
               string unless the previous byte is a backslash. Full SQL
               escape handling is still a TODO on the real client. */
            if (curChar == inStr && (curPtr == startPtr || *(curPtr - 1) != '\\'))
                inStr = 0;
        }
        else
        {
            if (curChar == '\'')
                inStr = '\'';
            else if (curChar == '"')
                inStr = '"';
            else if (curChar == ';')
                break;
            else
            {
                if ( curChar == '-' && curPtr[1] == '-' )
                {

                    validSize = (curPtr - startPtr);

                    // We are in a comment, copy the previous data and we will skip until we reach newline
                    memcpy(curDestBuffer, startPtr, validSize );

                    curDestBuffer += validSize;
                    stringSize += validSize;

                    curPtr += 2;

                    while ( ( curChar = *curPtr ) != '\0' )
                    {
                        if ( curChar == '\n' )
                            break;

                        curPtr++;
                    }

                    startPtr = curPtr;

                }

            }

        }

        curPtr++;
    }

    if (startPtr >= curPtr)
    {
        curPtr += 1;
        goto _startOver;
    }

    if (curPtr >= endPtr || *curPtr != ';')
    {
        if (!flushRemainder)
        {
            /* Incomplete command. Leave the cursor where it was so the
               next recv can append and we resume from startPtr. */
            *nextLoadedContentsPtr = origStartPtr;
            return SIZED_PTR_NULL;
        }

        /* Peer closed. Treat the trailing fragment as the last command
           if it is more than whitespace. */
        {
            char *scan;
            int hasContent;

            hasContent = 0;
            for (scan = startPtr; scan < curPtr; scan++)
            {
                if (!isspace((unsigned char)*scan))
                {
                    hasContent = 1;
                    break;
                }
            }

            if (!hasContent)
            {
                *nextLoadedContentsPtr = NULL;
                return SIZED_PTR_NULL;
            }
        }
    }

    validSize = (size_t)(curPtr - startPtr);
    stringSize += validSize;

    if (destBuffer == NULL || destMaxSize < stringSize + 1)
        return SIZED_PTR_NULL;

    memcpy(curDestBuffer, startPtr, validSize);
    destBuffer[stringSize] = '\0';

    if (curPtr < endPtr && *curPtr == ';')
        *nextLoadedContentsPtr = curPtr + 1;
    else
        *nextLoadedContentsPtr = NULL;

    return sized_ptr_t_create(destBuffer, stringSize);
}

static int recv_more_data(Socket_Buffers *sock)
{
    size_t prevRecvLength;

    int drainStatus;

    prevRecvLength = sock->recvBufferSize;
    drainStatus = drain_all_available_on_sockbuffers(sock);

    if ( unlikely(drainStatus < 0) )
        return -1;

    if ( unlikely(sock->recvBufferSize > prevRecvLength) )
        return 1;

    if ( unlikely(drainStatus == 0 || sock->peerWriteClosed))
        return 0;

    if ( ! poll_and_wait_for_socket(sock, false) )
        return -1;

    prevRecvLength = sock->recvBufferSize;
    drainStatus = drain_all_available_on_sockbuffers(sock);

    if (unlikely(drainStatus < 0))
        return -1;

    if ( unlikely( sock->recvBufferSize > prevRecvLength) )
        return 1;

    if ( unlikely( drainStatus == 0 || sock->peerWriteClosed) )
        return 0;

    return 1;
}

sized_ptr_t get_next_command_from_socket(Socket_Buffers *sock)
{
    char *cursor;
    char *endPtr;
    sized_ptr_t cmd;
    int recvStatus;
    int sawPeerClose;
    ssize_t remainingBytes;

    if (sock == NULL || sock->fd < 0)
        return SIZED_PTR_NULL;

    sawPeerClose = sock->peerWriteClosed;

    while(1)
    {
        if (unlikely(GOT_INTERRUPT))
            return SIZED_PTR_NULL;


        remainingBytes = sock->recvBufferSize - sock->parseOffset;

        if (remainingBytes > 0)
        {

            if ( remainingBytes + 1 >= sock->commandScratchMaxSize )
            {
                size_t newMaxSize;

                newMaxSize = sock->commandScratchMaxSize;

                do
                {
                    newMaxSize <<= 1;
                } while ( newMaxSize < remainingBytes + 1 );

                sock->commandScratch = je_realloc( sock->commandScratch, sizeof(char*) * newMaxSize );
    //            printf("EXPANDING CAPACITY scaratch buffer from %lu to %lu\n" sock->commandScratchMaxSize, newMaxSize);
                sock->commandScratchMaxSize = newMaxSize;
            }



            cursor = sock->recvBuffer + sock->parseOffset;
            endPtr = sock->recvBuffer + sock->recvBufferSize;
            cmd = get_next_command_server(&cursor, endPtr,
                    sock->commandScratch, sock->commandScratchMaxSize,
                    sawPeerClose);

            if (!SIZED_PTR_IS_NULL(cmd))
            {
                if (cursor == NULL)
                    sock->parseOffset = sock->recvBufferSize;
                else
                    sock->parseOffset = (size_t)(cursor - sock->recvBuffer);
                return cmd;
            }

            if (cursor == NULL)
                sock->parseOffset = sock->recvBufferSize;
            else
                sock->parseOffset = (size_t)(cursor - sock->recvBuffer);
        }

        if (sawPeerClose || sock->peerWriteClosed)
        {
            sawPeerClose = 1;
            if (remainingBytes == 0)
                return SIZED_PTR_NULL;
        }

        recvStatus = recv_more_data(sock);
        if (recvStatus < 0)
            return SIZED_PTR_NULL;
        if (recvStatus == 0)
            sawPeerClose = 1;
    }
}

