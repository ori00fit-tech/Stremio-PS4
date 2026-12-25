#!/usr/bin/env python3
"""Usage: check-oelf.py <file.oelf>

The console refuses to start an application (CE-41839-5) whose segments do not start
on a page, overlap, or that has more than one writable segment.
"""
import struct
import sys

PAGE = 0x4000
LOAD, RELRO = 1, 0x61000010

data = open(sys.argv[1], "rb").read()
offset, = struct.unpack_from("<Q", data, 32)
count, = struct.unpack_from("<H", data, 56)
segments = []
for i in range(count):
    kind, flags, at, address, _, _, size, _ = struct.unpack_from("<IIQQQQQQ", data, offset + 56 * i)
    if kind in (LOAD, RELRO):
        segments.append((address, size, at, flags))
segments.sort()

errors = []
if sum(1 for s in segments if s[3] & 2) != 1:
    errors.append("not exactly one writable segment")
end = 0
for address, size, at, _ in segments:
    if address % PAGE or at % PAGE:
        errors.append(f"segment {address:#x} (file {at:#x}) does not start on a page")
    if address < end:
        errors.append(f"segment {address:#x} starts before the end of the last, {end:#x}")
    end = address + size
if errors:
    sys.exit("the console would refuse this file: " + "; ".join(errors))
