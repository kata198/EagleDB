#!/usr/bin/env python

import sys
import re

if __name__ == '__main__':

    f = open(sys.argv[1], "rt");

    lines = f.readlines()

    newLines = []

    pipeStripRE = re.compile('[ ]*[|][ ]*')

    i = 2

    maxI = len(lines) - 2

    while i < maxI:

        line = lines[i]

        if line.startswith('----'):
            newLines.pop(-1)
            newLines.pop(-1)
            newLines.pop(-1)
            i += 1
            continue
        newLines.append(pipeStripRE.sub('|', line).strip() )
        #newLines.append( '|' + pipeStripRE.sub('|', line).strip() + '|')
        i += 1

    if len(newLines) > 0:
        print ( "\n".join(newLines) )
