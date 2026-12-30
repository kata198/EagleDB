#!/bin/bash

if [ $# -lt 1 ];
then
    TEST_SQL_FILE="test1.sql"
else
    TEST_SQL_FILE="$1"
fi

echo "postgres:"
#time psql testdb < ${TEST_SQL_FILE} > output_psql;
time psql testdb < ${TEST_SQL_FILE} > output_psql;

sync;
sleep 2;
sync;
sleep 2;

echo;
echo;
echo "Eagle:"

 #time ./eagle_sql_cli loaded_eagledb.db ${TEST_SQL_FILE} > output_eagle
 time ./eagle_sql_server_client ${TEST_SQL_FILE} > output_eagle


echo "Processing postgres output..."
./process_psql_output.py output_psql > processed_psql

echo;
NUM_ROWS_EAGLE=$(wc -l output_eagle | awk {'print $1'})
NUM_ROWS_PSQL=$(wc -l processed_psql | awk {'print $1'})

echo "Eagle rows:    ${NUM_ROWS_EAGLE}"
echo "Psql  rows:    ${NUM_ROWS_PSQL}"

sort output_eagle > sorted_eagle
sort processed_psql > sorted_psql

DIFF_OUTPUT="$(diff -u sorted_eagle sorted_psql)"

if [ -z "${DIFF_OUTPUT}" ];
then
    echo "Validated output is THE SAME";
else
    echo "Mismatched output. Press any key..."
    read x;
    echo "${DIFF_OUTPUT}";
    echo;
    echo "Eagle rows:    ${NUM_ROWS_EAGLE}"
    echo "Psql  rows:    ${NUM_ROWS_PSQL}"
fi


#echo;
#wc -l output_eagle
#wc -l output_sqlite3
#
#echo
