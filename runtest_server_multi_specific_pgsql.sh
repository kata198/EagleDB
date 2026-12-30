#!/bin/bash

if [ $# -lt 1 ];
then
    TEST_SQL_FILE="test1.sql"
else
    TEST_SQL_FILE="$1"
fi

POSTGRES_DBNAME="$2"

NUM_THREADS=6

cpuwarm() {
    # ~40 ms of tight busy-work; enough to kick most cores into performance mode
    python3 -c '
import time
end = time.perf_counter() + 0.04
while time.perf_counter() < end:
    pass
'
}


echo "Pgsql:"

do_pgsql() {

    for i in `seq ${NUM_THREADS}`;
    do
        psql "${POSTGRES_DBNAME}" < ${TEST_SQL_FILE} > "output_pgsql_${i}" &
    done
    wait
}

cpuwarm;
time do_pgsql;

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

cpuwarm;
time do_eagle;

rm -f output_eagle;
rm -f output_pgsql;
for i in `seq ${NUM_THREADS}`;
do
    cat "output_eagle_${i}" >> output_eagle
    cat "output_pgsql_${i}" | grep -v '^INSERT' >> output_pgsql
done

echo "Processing postgres output..."
./process_psql_output.py output_pgsql > processed_pgsql

echo;
NUM_ROWS_EAGLE=$(wc -l output_eagle | awk {'print $1'})
NUM_ROWS_PSQL=$(wc -l processed_pgsql | awk {'print $1'})

echo "Eagle rows:    ${NUM_ROWS_EAGLE}"
echo "Psql  rows:    ${NUM_ROWS_PSQL}"

sort output_eagle > sorted_eagle
sort processed_pgsql > sorted_pgsql

DIFF_OUTPUT="$(diff -u sorted_eagle sorted_pgsql)"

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

echo
