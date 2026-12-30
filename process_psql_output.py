#!/usr/bin/env python

import sys
import re

ROW_LINE = re.compile('^[(][0-9]+ row')
COUNT_LINE = re.compile('^[ ]*count')
ACTION_LINE = re.compile('^(UPDATE|DELETE|INSERT) [0-9]+')

if __name__ == '__main__':

    f = open(sys.argv[1], "rt");

    lines = f.readlines()

    newLines = []

    pipeStripRE = re.compile('[ ]*[|][ ]*')

    i = 2

    maxI = len(lines) - 2

    while i < maxI:

        line = lines[i]

        if ROW_LINE.match(line):
            i += 2
            continue

        elif COUNT_LINE.match(line):
            i += 2
            continue

        elif ACTION_LINE.match(line):
            i += 1
            continue

        if line.startswith('----'):
            newLines.pop(-1)
            i += 1
            continue
        newLines.append(pipeStripRE.sub('|', line).strip() )
        #newLines.append( '|' + pipeStripRE.sub('|', line).strip() + '|')
        i += 1

    if len(newLines) > 0:
        print ( "\n".join(newLines) )
