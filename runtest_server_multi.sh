#!/bin/bash

if [ $# -lt 1 ];
then
    TEST_SQL_FILE="test1.sql"
else
    TEST_SQL_FILE="$1"
fi

NUM_THREADS=4

echo "Sqlite3:"

do_sqlite3() {

    for i in `seq ${NUM_THREADS}`;
    do
        sqlite3 sqdb < ${TEST_SQL_FILE} > "output_sqlite3_${i}" &
    done
    wait
}

time do_sqlite3;

sync;
sleep 2;
sync;
sleep 2;

echo;
echo;
echo "Eagle:"

do_eagle() {
    for i in `seq ${NUM_THREADS}`;
    do
        ./eagle_sql_server_client ${TEST_SQL_FILE} > "output_eagle_${i}" &
    done
    wait

}
 time do_eagle;

rm -f output_eagle;
rm -f output_sqlite3;
for i in `seq ${NUM_THREADS}`;
do
    cat "output_eagle_${i}" >> output_eagle
    cat "output_sqlite3_${i}" >> output_sqlite3
done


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
