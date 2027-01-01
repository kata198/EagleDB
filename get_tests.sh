#!/bin/bash

set -e;

if [ -d "tests" ] && [ -d "tests/.git" ];
then
    cd tests;
    git pull;
else
    mkdir -p tests;
    rm -Rf EagleDB_tests;
    git clone https://github.com/kata198/EagleDB_tests tests
fi
