#!/usr/bin/env python3
"""Pull top-level function definitions out of a zone/exp.cpp text.

usage: extract.py <exp.cpp> <name,name,...>   (stdout: the definitions, text unchanged)
A definition starts at a column-0 line that mentions one of the names before its first '('
and ends at the next column-0 '}' line.
"""
import re, sys

src = open(sys.argv[1]).read().split("\n")
names = sys.argv[2].split(",")
out, i = [], 0
while i < len(src):
    line = src[i]
    head = line.split("(")[0]
    if line and not line[0].isspace() and line[0] not in "}#/" and "(" in line and \
       any(re.search(r"(^|[:\s*&])" + re.escape(n) + r"$", head.strip()) for n in names):
        j = i
        while src[j] != "}":
            j += 1
        out.extend(src[i:j + 1] + [""])
        i = j + 1
    else:
        i += 1
print("\n".join(out))
