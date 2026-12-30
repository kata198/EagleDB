#!/bin/bash

if [ $# -lt 1 ];
then
    TEST_SQL_FILE="test1.sql"
else
    TEST_SQL_FILE="$1"
fi

NUM_THREADS=4

sync;
sleep 1;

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
for i in `seq ${NUM_THREADS}`;
do
    cat "output_eagle_${i}" >> output_eagle
done


echo "Rows output: ";
wc -l output_eagle

echo
