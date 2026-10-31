#!/usr/bin/env python3
"""Pull top-level function definitions out of a zone/exp.cpp text.

usage: extract.py <exp.cpp> <name,name,...>   (stdout: the definitions, text unchanged)
A definition starts at a column-0 line that mentions one of the names before its first '('
and ends at the next column-0 '}' line. Every requested name must be found exactly once.
"""
import re, sys

src = open(sys.argv[1]).read().split("\n")
names = sys.argv[2].split(",")
found = {n: 0 for n in names}
out, i = [], 0
while i < len(src):
    line = src[i]
    head = line.split("(")[0]
    hit = [n for n in names if re.search(r"(^|[:\s*&])" + re.escape(n) + r"$", head.strip())]
    if line and not line[0].isspace() and line[0] not in "}#/" and "(" in line and hit:
        for n in hit:
            found[n] += 1
        j = i
        while src[j] != "}":
            j += 1
        out.extend(src[i:j + 1] + [""])
        i = j + 1
    else:
        i += 1
bad = {n: c for n, c in found.items() if c != 1}
if bad:
    sys.exit("extract.py: expected each function exactly once in %s, got %s" % (sys.argv[1], bad))
print("\n".join(out))
