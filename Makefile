##################################################################################
#    Eagle/EagleDB/EagleSQL -- Makefile
#
#    Copyright (c) 2026, 2027 Timothy Savannah
#
#    This program is free software; you can redistribute it and/or modify
#    it under the terms of the GNU General Public License as published by
#    the Free Software Foundation; version 2 of the License only.
#
#    This program is distributed in the hope that it will be useful,
#    but WITHOUT ANY WARRANTY; without even the implied warranty of
#    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#    GNU General Public License for more details.
#
#    You should have received a copy of the GNU General Public License
#    along with this program as LICENSE; if not, see <https://www.gnu.org/licenses/>
#
#SPDX-License-Identifier: GPL-2.0-only
#
#    Makefile - make the project
#
##################################################################################


TEST_EAGLEDB_EXECUTABLE=test_eagledb

SQLCLIENT_EXECUTABLE=eagle_sql_cli
PSQLCLIENT_EXECUTABLE=psql_multi_cli
SQLITE3CLIENT_EXECUTABLE=sqlite3_multi_cli

SQLSERVER_EXECUTABLE=eagle_sql_server
SQLSERVER_CLIENT_EXECUTABLE=eagle_sql_server_client

ALL_TEST_EXECUTABLE=${TEST_EAGLEDB_EXECUTABLE}
#ALL_CLIENT_EXECUTABLE=${SQLCLIENT_EXECUTABLE} ${PSQLCLIENT_EXECUTABLE} ${SQLITE3CLIENT_EXECUTABLE}
ALL_CLIENT_EXECUTABLE=${SQLCLIENT_EXECUTABLE}

ALL_SERVER_EXECUTABLE=${SQLSERVER_EXECUTABLE} ${SQLSERVER_CLIENT_EXECUTABLE}


DESTDIR?=


ALL_OBJECTS=HashMap.o eagle_hash.o EagleTable.o EagleDB.o EagleSet.o EagleFilter.o EagleRBTree_signed.o EagleRBTree_unsigned.o EagleTypes.o EagleQueryComponent.o EagleSort.o EagleJoin.o EagleSearchResult.o EaglePrint.o EagleGenerator.o EagleLike.o EagleDelayedFree.o PincerSort.o EagleSchema.o MultiHashMap.o EagleTableFieldMap.o EagleDynamicBuffer.o EagleFilterJoin.o EagleRBTree_unsigned_with0.o EagleRBTree_multi64hash.o EagleRBTree_float.o EagleDatabaseStore.o ChainMap.o EagleRBTree__many_multi64hash.o EagleKeyedListMap.o EaglePRN.o EagleGlobal.o
STATIC_LIBS=./jemalloc/lib/libjemalloc.a ./xxhash/xxhash.o ./pthreadpool/ThreadPool.o ./pthreadpool/DataQueue.o

ALL_SERVER_OBJECTS=EagleSQL.o EagleSQL_common.o EagleServer.o EagleServer_socket.o EagleServer_Client.o EagleFortunes.o

# wow, eagledb used to be just this?
#ALL_OBJECTS=HashMap.o EagleTable.o murmur3/murmur3.o EagleDB.o

ALL_HEADERS=HashMap.h EagleTable.h EagleDB.h EagleDump.h eagle_hash.h EagleSet.h eagle_opt.h EagleFilter.h EagleTypes.h EagleQueryComponent.h EagleSort.h EagleJoin.h EagleSearchResult.h EaglePrint.h EagleRBTree_signed.h EagleRBTree_unsigned.h EagleRBTree.template.h EagleGenerator.h EagleAlign.h EagleDelayedFree.h EagleSchema.h EagleFilterJoin.h ChainMap.h

INCLUDED_FOREIGN_DEPS=xxhash jemalloc pthreadpool


# gcc produces a faster executable in my testing
CC?=gcc
#CC?=clang

#CC=clang
export CC

CFLAGS?=
LDFLAGS?=

#CFLAGS+=-O0 -ggdb3 -DALLOC_SLOW=1 -fsanitize=undefined,bounds,memory -march=x86-64-v3
#CFLAGS+=-O0 -ggdb3 -DALLOC_SLOW=1 -fsanitize=undefined,bounds,address -march=x86-64-v3
#CFLAGS+=-O0 -ggdb3 -DALLOC_SLOW=1 -fsanitize=undefined,bounds,address -march=x86-64-v3 -ffunction-sections -Wl,--gc-sections -Wl,--print-gc-sections
#CFLAGS+=-O0 -ggdb3 -mavx2
#CFLAGS+=-O1 -mavx2
#CFLAGS+=-O1 -ggdb3 -DALLOC_SLOW=1 -fsanitize=address,undefined,bounds -march=x86-64-v3 -fno-inline -fno-unroll-loops -fno-vectorize -fno-strict-aliasing -fwrapv

#CFLAGS+=-O2 -ggdb3 -march=native
CFLAGS+=-O3 -ggdb3 -march=native


# Minimum good support is x86-64-v3
#CFLAGS+=-O3 -s -march=x86-64-v3
#CFLAGS+=-O3 -s -march=native


#CFLAGS+=-O3 -ggdb3 -march=native -ffunction-sections -Wl,--gc-sections
#CFLAGS+=-O3 -ggdb3 -march=native
#CFLAGS+=-O3 -ggdb3 -march=native -DALLOC_SLOW -fsanitize=address,undefined,bounds

#CFLAGS+=-O3 -ggdb3 -march=native -fprofile-generate
#CFLAGS+=-O3 -ggdb3 -march=native -fprofile-use


#CFLAGS+=-O3 -ggdb3 -march=native -fprofile-instr-generate -fcoverage-mapping
#CFLAGS+=-O3 -ggdb3 -march=native -fprofile-instr-use=app_profile.profdata

#LDFLAGS=
LDFLAGS=-flto=jobserver

CFLAGS+=-D_GNU_SOURCE # Doesn't seem to be needed
CFLAGS+=-fPIC
CFLAGS+=-std=gnu23
CFLAGS+=-pthread
CFLAGS+=-Wall -Wno-format -Wdisabled-optimization -Wno-nullability-completeness -Wno-unused-command-line-argument -Wno-incompatible-pointer-types-discards-qualifiers -Wno-strict-aliasing -Wno-discarded-qualifiers -Wno-unknown-warning-option
CFLAGS+=-lm -luuid

CFLAGS+=-Wno-unused-variable -Wno-unused-but-set-variable

CFLAGS+=-I./xxhash/

CFLAGS+=-I./jemalloc/include/

CFLAGS+=-I/usr/include/uuid

CFLAGS+=-I./pthreadpool

export CFLAGS
export LDFLAGS

ifneq ($(filter -DALLOC_SLOW%,${CFLAGS}),)
  STATIC_LIBS:=$(filter-out %libjemalloc.a,${STATIC_LIBS})
endif

all: ensure_cflags_match
	${MAKE} ${STATIC_LIBS}
	${MAKE} ${ALL_TEST_EXECUTABLE} ${ALL_CLIENT_EXECUTABLE} ${ALL_SERVER_EXECUTABLE}
	echo "${CFLAGS}_${CC}_${LDFLAGS}" > .last_used_cflags;

all_for_rebuild:
	${MAKE} ${STATIC_LIBS}
	${MAKE} ${ALL_TEST_EXECUTABLE} ${ALL_CLIENT_EXECUTABLE} ${ALL_SERVER_EXECUTABLE}
	echo "${CFLAGS}_${CC}_${LDFLAGS}" > .last_used_cflags;



ensure_cflags_match:
	touch ./.last_used_cflags;
	@if [ "x$$(cat .last_used_cflags)" != "x${CFLAGS}_${CC}_${LDFLAGS}" ]; then \
		${MAKE} clean; \
		[ -d 'xxhash' ] && ${MAKE} -C xxhash clean; \
		echo "${CFLAGS}_${CC}_${LDFLAGS}" > .last_used_cflags; \
	fi


jemalloc:
	[ ! -f jemalloc/.extracted ] && tar -xzf jemalloc.tar.gz && touch jemalloc/.extracted

xxhash:
	[ ! -f xxhash/.extracted ] && tar -xzf xxhash.tar.gz && touch xxhash/.extracted

pthreadpool:
	[ ! -f pthreadpool/.extracted ] && tar -xzf pthreadpool.tar.gz && touch pthreadpool/.extracted

HashMap.o : HashMap.c HashMap.h
	${CC} ${CFLAGS} -c HashMap.c -o HashMap.o

ChainMap.o : ChainMap.c ChainMap.h eagle_hash.h EagleTypes.h
	${CC} ${CFLAGS} -c ChainMap.c -o ChainMap.o

./jemalloc/lib/libjemalloc.a: jemalloc
	${MAKE} -C jemalloc lib/libjemalloc.a

./xxhash/xxhash.o : xxhash
	${MAKE} -C xxhash xxhash.o

./pthreadpool/DataQueue.o: pthreadpool
	${MAKE} -C pthreadpool DataQueue.o

./pthreadpool/ThreadPool.o: pthreadpool
	${MAKE} -C pthreadpool ThreadPool.o

EagleTable.o : EagleTable.c HashMap.c HashMap.h EagleSchema.h ${ALL_HEADERS}
	${CC} ${CFLAGS} -c EagleTable.c -o EagleTable.o

eagle_hash.o : eagle_hash.c eagle_hash.h
	${CC} ${CFLAGS} -c eagle_hash.c -o eagle_hash.o

EagleDB.o : EagleDB.c ${ALL_HEADERS} EagleLike.h
	${CC} ${CFLAGS} -c EagleDB.c -o EagleDB.o

test_hashmap.o: test_hashmap.c ${ALL_HEADERS}
	${CC} ${CFLAGS} -c test_hashmap.c -o test_hashmap.o

test_eagledb.o : test_eagledb.c ${ALL_HEADERS} EagleLimit.h
	${CC} ${CFLAGS} -c test_eagledb.c -o test_eagledb.o

${TEST_EAGLEDB_EXECUTABLE} : test_eagledb.o ${ALL_OBJECTS} ${ALL_HEADERS} ${STATIC_LIBS} ${INCLUDED_FOREIGN_DEPS}
	${CC} ${CFLAGS} ${LDFLAGS} test_eagledb.o ${ALL_OBJECTS} ${STATIC_LIBS} -o ${TEST_EAGLEDB_EXECUTABLE}


eagle_sql_cli.o : eagle_sql_cli.c ${ALL_HEADERS} EagleSQL.h
	${CC} ${CFLAGS} -c eagle_sql_cli.c -Wno-unused-variable -o eagle_sql_cli.o

${SQLCLIENT_EXECUTABLE} : eagle_sql_cli.o EagleFortunes.o EagleSQL.o EagleSQL_common.o ${INCLUDED_FOREIGN_DEPS} ${ALL_OBJECTS} ${ALL_HEADERS} ${STATIC_LIBS}
	${CC} ${CFLAGS} ${LDFLAGS} eagle_sql_cli.o -Wno-unused-variable EagleFortunes.o EagleSQL.o EagleSQL_common.o -l readline ${ALL_OBJECTS} ${STATIC_LIBS} -o ${SQLCLIENT_EXECUTABLE}

psql_multi_cli.o : psql_multi_cli.c ${ALL_OBJECTS} ${ALL_HEADERS} EagleSQL.h
	${CC} ${CFLAGS} -c psql_multi_cli.c -o psql_multi_cli.o

psql_multi_cli : psql_multi_cli.o ${ALL_OBJECTS} ${ALL_HEADERS} ${STATIC_LIBS}
	${CC} ${CFLAGS} ${LDFLAGS} psql_multi_cli.o ${ALL_OBJECTS} ${STATIC_LIBS} -o psql_multi_cli


sqlite3_multi_cli.o : sqlite3_multi_cli.c ${ALL_OBJECTS} ${ALL_HEADERS} ${INCLUDED_FOREIGN_DEPS} EagleSQL.h
	${CC} ${CFLAGS} -c sqlite3_multi_cli.c -o sqlite3_multi_cli.o

sqlite3_multi_cli : sqlite3_multi_cli.o ${ALL_OBJECTS} ${ALL_HEADERS} ${INCLUDED_FOREIGN_DEPS} ${STATIC_LIBS}
	${CC} ${CFLAGS} ${LDFLAGS} sqlite3_multi_cli.o ${ALL_OBJECTS} ${STATIC_LIBS} -o sqlite3_multi_cli


EagleSet.o: EagleSet.c EagleSet.h
	${CC} ${CFLAGS} -c EagleSet.c -o EagleSet.o

EagleFortunes.o: EagleFortunes.c EagleFortunes.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleFortunes.c -o EagleFortunes.o

EagleServer_socket.o : EagleServer.h EagleServer_socket.c EagleServer_common.h
	${CC} ${CFLAGS} -c EagleServer_socket.c -o EagleServer_socket.o

EagleSQL_common.o: EagleSQL_common.c EagleSQL_common.h EagleLimit.h ${ALL_HEADERS}
	${CC} ${CFLAGS} -c EagleSQL_common.c -o EagleSQL_common.o

EagleServer.o : EagleServer.h EagleServer_socket.o EagleSQL_common.o EagleServer.c EagleServer_common.h
	${CC} ${CFLAGS} -c EagleServer.c -o EagleServer.o

EagleSQL.o : EagleSQL.h EagleSQL.c
	${CC} ${CFLAGS} -c EagleSQL.c -o EagleSQL.o

${SQLSERVER_EXECUTABLE} : ${ALL_OBJECTS} ${ALL_HEADERS} ${STATIC_LIBS} ${INCLUDED_FOREIGN_DEPS} EagleServer.o EagleSQL_common.o EagleServer_socket.o EagleSQL.o EagleFortunes.o EagleServer.o
	${CC} ${CFLAGS} ${LDFLAGS} EagleServer.o EagleSQL_common.o EagleServer_socket.o EagleSQL.o ${ALL_OBJECTS} ${STATIC_LIBS} EagleFortunes.o -o ${SQLSERVER_EXECUTABLE}


EagleServer_Client.o: EagleServer_Client.c EagleSQL_common.o EagleSQL.o EagleServer_common.h
	${CC} ${CFLAGS} -c EagleServer_Client.c -o EagleServer_Client.o

${SQLSERVER_CLIENT_EXECUTABLE} : ${ALL_OBJECTS} ${ALL_HEADERS} ${STATIC_LIBS} ${INCLUDED_FOREIGN_DEPS} EagleServer_Client.o
	${CC} ${CFLAGS} ${LDFLAGS} EagleServer_Client.o ${ALL_OBJECTS} ${STATIC_LIBS} EagleFortunes.o -o ${SQLSERVER_CLIENT_EXECUTABLE}

EagleFilter.o: EagleFilter.c EagleFilter.h EagleQueryComponent.h
	${CC} ${CFLAGS} -c EagleFilter.c -o EagleFilter.o

EagleRBTree_signed.o: EagleRBTree_signed.c EagleRBTree_signed.h EagleRBTree.template.c EagleRBTree.template.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleRBTree_signed.c -o EagleRBTree_signed.o

EagleRBTree_unsigned.o: EagleRBTree_unsigned.c EagleRBTree_unsigned.h EagleRBTree.template.c EagleRBTree.template.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleRBTree_unsigned.c -o EagleRBTree_unsigned.o

EagleRBTree_unsigned_with0.o: EagleRBTree_unsigned_with0.c EagleRBTree_unsigned_with0.h EagleRBTree.template.c EagleRBTree.template.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleRBTree_unsigned_with0.c -o EagleRBTree_unsigned_with0.o

EagleRBTree_multi64hash.o: EagleRBTree_multi64hash.c EagleRBTree_multi64hash.h EagleRBTree.template.c EagleRBTree.template.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleRBTree_multi64hash.c -o EagleRBTree_multi64hash.o

EagleRBTree__many_multi64hash.o: EagleRBTree__many_multi64hash.c EagleRBTree__many_multi64hash.h EagleRBTree.template.c EagleRBTree.template.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleRBTree__many_multi64hash.c -o EagleRBTree__many_multi64hash.o

EagleRBTree_float.o: EagleRBTree_float.c EagleRBTree_float.h EagleRBTree.template.c EagleRBTree.template.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleRBTree_float.c -o EagleRBTree_float.o

EagleTypes.o: EagleTypes.c EagleTypes.h
	${CC} ${CFLAGS} -c EagleTypes.c -o EagleTypes.o


EagleQueryComponent.o: EagleQueryComponent.c EagleQueryComponent.h EagleTypes.h eagle_hash.h
	${CC} ${CFLAGS} -c EagleQueryComponent.c -o EagleQueryComponent.o

EagleSort.o: EagleSort.c EagleSort.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleSort.c -o EagleSort.o

EagleJoin.o: EagleJoin.c EagleJoin.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleJoin.c -o EagleJoin.o

EagleSearchResult.o: EagleSearchResult.c EagleSearchResult.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleSearchResult.c -o EagleSearchResult.o

EagleGenerator.o: EagleGenerator.c EagleGenerator.h EagleTypes.h EagleTable.h
	${CC} ${CFLAGS} -c EagleGenerator.c -o EagleGenerator.o

EaglePrint.o: EaglePrint.c EaglePrint.h EagleTypes.h
	${CC} ${CFLAGS} -c EaglePrint.c -o EaglePrint.o

EagleLike.o: EagleLike.c EagleLike.h
	${CC} ${CFLAGS} -c EagleLike.c -o EagleLike.o

EagleDelayedFree.o: EagleDelayedFree.c EagleDelayedFree.h HashMap.h
	${CC} ${CFLAGS} -c EagleDelayedFree.c -o EagleDelayedFree.o

PincerSort.o: PincerSort.c PincerSort.h EagleSort.h EagleSort.o
	${CC} ${CFLAGS} -c PincerSort.c -o PincerSort.o

EagleSchema.o : EagleSchema.c EagleSchema.h EagleTypes.h
	${CC} ${CFLAGS} -c EagleSchema.c -o EagleSchema.o

MultiHashMap.o : MultiHashMap.c MultiHashMap.h eagle_hash.h
	${CC} ${CFLAGS} -c MultiHashMap.c -o MultiHashMap.o

EagleTableFieldMap.o : EagleTableFieldMap.c EagleTableFieldMap.h EagleQueryComponent.h
	${CC} ${CFLAGS} -c EagleTableFieldMap.c -o EagleTableFieldMap.o

EagleFilterJoin.o : EagleFilterJoin.c EagleFilterJoin.h ${ALL_HEADERS}
	${CC} ${CFLAGS} -c EagleFilterJoin.c -o EagleFilterJoin.o

EagleDynamicBuffer.o : EagleDynamicBuffer.c EagleDynamicBuffer.h
	${CC} ${CFLAGS} -c EagleDynamicBuffer.c -o EagleDynamicBuffer.o

EagleDatabaseStore.o : EagleDatabaseStore.c EagleDatabaseStore.h EagleDB.c EagleDB.h EagleTable.h
	${CC} ${CFLAGS} -c EagleDatabaseStore.c -o EagleDatabaseStore.o

EagleKeyedListMap.o : EagleKeyedListMap.c EagleKeyedListMap.h
	${CC} ${CFLAGS} -c EagleKeyedListMap.c -o EagleKeyedListMap.o

EaglePRN.o : EaglePRN.c EaglePRN.h EagleTypes.h
	${CC} ${CFLAGS} -c EaglePRN.c -o EaglePRN.o

EagleGlobal.o : EagleGlobal.c EagleGlobal.h
	${CC} ${CFLAGS} -c EagleGlobal.c -o EagleGlobal.o

#rbtree: EagleRBTree.o ${ALL_OBJECTS}
#	${CC} ${CFLAGS} EagleRBTree.o ${ALL_OBJECTS} ${STATIC_LIBS} -o rbtree

clean:
	rm -f ${ALL_OBJECTS} ${TEST_EAGLEDB_EXECUTABLE} test_eagledb.o eagle_sql_cli.o ${ALL_CLIENT_EXECUTABLE} ${ALL_TEST_EXECUTABLE} ${ALL_SERVER_EXECUTABLE} ${ALL_SERVER_OBJECTS}


.PHONY: cleanall
cleanall:
	${MAKE} clean
	rm -f ${STATIC_LIBS}
	cd xxhash && make clean && cd ..
	cd pthreadpool && rm -f *.o && make clean && cd ..
	cd jemalloc && make clean && cd ..


install: all
	mkdir -p "${DESTDIR}/usr/bin"
	install -m 755 eagle_sql_server "${DESTDIR}/usr/bin"
	install -m 755 eagle_sql_server_client "${DESTDIR}/usr/bin"
	install -m 755 eagle_sql_cli "${DESTDIR}/usr/bin"

.PHONY: remake
remake:
	${MAKE} clean
	${MAKE} all_for_rebuild

.PHONY: fullremake
fullremake:
	${MAKE} cleanall
	${MAKE} all_for_rebuild

allobjects: ${ALL_OBJECTS}

staticlibs: ${STATIC_LIBS}
