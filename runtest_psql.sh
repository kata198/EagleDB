#!/bin/bash

if [ $# -lt 1 ];
then
    TEST_SQL_FILE="test1.sql"
else
    TEST_SQL_FILE="$1"
fi

echo "postgres:"
#time psql testdb < ${TEST_SQL_FILE} > output_psql;
time psql testdb < ${TEST_SQL_FILE} > output_psql

sync;
sleep 2;
sync;
sleep 2;

echo;
echo;
echo "Eagle:"

 #time ./eagle_sql_cli loaded_eagledb.db ${TEST_SQL_FILE} > output_eagle
 time ./eagle_sql_cli loaded_eagledb.db -f ${TEST_SQL_FILE} > output_eagle

echo;
wc -l output_eagle
wc -l output_psql

echo 'Cannot yet validate results row-by-row for postgres. Use sqlite3! '

#sort output_eagle > sorted_eagle
#sort output_sqlite3 > sorted_sqlite3

#diff -u sorted_eagle sorted_sqlite3

#echo;
#wc -l output_eagle
#wc -l output_sqlite3
#
#echo
