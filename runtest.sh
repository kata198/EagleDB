#!/bin/bash

if [ $# -lt 1 ];
then
    TEST_SQL_FILE="test1.sql"
else
    TEST_SQL_FILE="$1"
fi

echo "Sqlite3:"
warmtime sqlite3 sqdb < ${TEST_SQL_FILE} > output_sqlite3;

sync;
sleep 2;
sync;
sleep 2;

echo;
echo;
echo "Eagle:"

 warmtime ./eagle_sql_cli -q --nosave loaded_eagledb.db -f ${TEST_SQL_FILE} > output_eagle

echo "Rows output: ";
wc -l output_eagle
wc -l output_sqlite3

echo "Comparing Rows...: "

sort output_eagle > sorted_eagle
sort output_sqlite3 > sorted_sqlite3

DIFF_OUTPUT="$(diff -u sorted_eagle sorted_sqlite3)"

if [ -z "${DIFF_OUTPUT}" ];
then
    echo "Validated output is THE SAME";
else
    echo "Mismatched output."
    read x;
    echo "${DIFF_OUTPUT}";
    echo;
    wc -l output_eagle
    wc -l output_sqlite3
fi

echo
