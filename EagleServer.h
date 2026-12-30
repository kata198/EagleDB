/********************************************************************************
    Eagle/EagleDB/EagleSQL -- EagleServer.h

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

    EagleServer - The server process for EagleSQL.

        Binds to port 1776 (TODO: make configurable) on 0.0.0.0.
        Has unix domain socket support, as a compile-time option, incompatible with TCP mode.

        Runs a configurable number of threads, default 8. Each thread is capable of serving a client and accessing the database.

        Splits error output between its own console (server-related logging) and user (for user-initiated errors like query issues)

        Runs non-blocking, using 8K chunk sizes between client/server (TODO: make tunable) 

    performance is very good.

**********************************************************************************/
#ifndef _EAGLE_SERVER_H
#define _EAGLE_SERVER_H

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdatomic.h>
#include <signal.h>

#include "EagleTypes.h"

#include "EagleDB.h"

#include "EagleGlobal.h"

#define SERVER_LISTEN_PORT          1776
#define SERVER_RECV_CHUNK_SIZE      (8192) // Read in 8K chunks. TODO: How much does this matter? Needs testing to tune
#define SERVER_MAX_ACCUM_SIZE       (64UL * 1024UL * 1024UL)


// Struct which holds a socket fd and related buffers
typedef struct Socket_Buffers
{
    int     fd;

    char    *recvBuffer;
    size_t  recvBufferSize;
    size_t  recvBufferMaxSize;

    size_t  parseOffset;

    char    *commandScratch;
    size_t  commandScratchMaxSize;
    int     peerWriteClosed;

} Socket_Buffers;


// ThreadPool passes this to the workers when a client connects
typedef struct 
{
    Socket_Buffers *socketBuffers;
    EagleDB *db;
} ClientSession_Threaded_Args;

void * runClientSession_Threaded(void *_args);

// Atomic flag for when we got an interrupt and need to work on shutting it down
extern volatile sig_atomic_t GOT_INTERRUPT;


//int executeCommand(EagleDB *db, sized_ptr_t cmd, char **bigBuffer, Socket_Buffers *socket);

void write_sptr_to_socketbuffers(Socket_Buffers *socket, sized_ptr_t buffer);

sized_ptr_t get_next_command_from_socket(Socket_Buffers *sock);

sized_ptr_t get_next_command_server(char **nextLoadedContentsPtr, char *endPtr,
        char *destBuffer, size_t destMaxSize, int flushRemainder);

void runClientSession(Socket_Buffers *sock, EagleDB *db, char *origBigBuffer);

Socket_Buffers * socket_buffers_create(int socketFd);

void socket_buffers_destroy(Socket_Buffers *sockBuffers);

int loop_accept_connections(EagleDB *db, char *origBigBuffer);

#endif /* SERVER_H */
