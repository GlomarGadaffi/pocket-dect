#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turn a dect_scan `export` (saved from the serial console) into a .iq file for host/tools/dect_decode.

    py -3 tools/iq_plot.py log.txt                 writes log.iq
    py -3 tools/iq_plot.py log.txt -o out.iq --plot
    py -3 tools/iq_plot.py - -o out.iq             reads standard input

The input may hold other console lines; the last export in it is used. The CRC of the export is checked, so a
dropped or damaged line gives an error and no file. A .iq file is the raw capture words, little-endian
(components/dect_common/include/dect_common.h). --plot draws the power of each 10 us block as text.

The export format is described in firmware/dect_scan/main/dect_export.h. Standard library only.
"""
import argparse
import array
import os
import re
import sys
import zlib

RATE = 16000000
LO_HZ = 1924128000
COUNT_MAX = 0x01000000
BLOCK = 160

HEADER = re.compile(r"DECTIQ1 rate=(\d+) lo_hz=(\d+) count=(\d+)$")
DATA = re.compile(r"D (\d+)((?: [0-9a-f]{8}){1,16})$")
END = re.compile(r"END crc32=([0-9a-f]{8})$")


class ExportError(Exception):
    pass


def parse(lines):
    """Return (samples, number of exports seen) from the last export in the lines."""
    seen = 0
    start = None
    for number, line in enumerate(lines):
        if HEADER.search(line.rstrip()):
            seen += 1
            start = number
    if start is None:
        raise ExportError("no DECTIQ1 header found")

    rate, lo_hz, count = (int(v) for v in HEADER.search(lines[start].rstrip()).groups())
    if rate != RATE or lo_hz != LO_HZ:
        raise ExportError("unexpected rate %d or lo_hz %d" % (rate, lo_hz))
    if not 0 < count <= COUNT_MAX:
        raise ExportError("count %d out of range" % count)

    words = array.array("I", bytes(4 * count))
    filled = bytearray(count)
    for line in lines[start + 1:]:
        line = line.strip()
        end = END.match(line)
        if end:
            raw = words.tobytes() if sys.byteorder == "little" else byteswapped(words).tobytes()
            if zlib.crc32(raw) != int(end.group(1), 16):
                raise ExportError("CRC mismatch: the export is damaged or incomplete")
            return words, seen
        data = DATA.match(line)
        if not data:
            continue  # other console output; if it was a damaged data line the CRC will say so
        first = int(data.group(1))
        values = [int(v, 16) for v in data.group(2).split()]
        if first + len(values) > count or any(filled[first:first + len(values)]):
            raise ExportError("data line at sample %d is out of range or repeated" % first)
        for offset, value in enumerate(values):
            words[first + offset] = value
            filled[first + offset] = 1
    raise ExportError("no END line: the export is cut off")


def byteswapped(words):
    copy = array.array("I", words)
    copy.byteswap()
    return copy


def signed10(value):
    return value - 0x400 if value & 0x200 else value


def block_powers(words):
    """Mean I^2+Q^2 per 10 us block."""
    out = []
    for at in range(0, len(words), BLOCK):
        block = words[at:at + BLOCK]
        total = sum(signed10((w >> 10) & 0x3FF) ** 2 + signed10(w & 0x3FF) ** 2 for w in block)
        out.append(total // len(block))
    return out


def plot(powers, out):
    peak = max(powers) or 1
    out.write("power per 10 us block, peak %d LSB^2 (masked blocks read 0)\n" % peak)
    for number, power in enumerate(powers):
        if power:
            out.write("%8.2f ms %8d %s\n" % (number * BLOCK * 1000.0 / RATE, power,
                                             "#" * max(1, round(50 * power / peak))))


def main(argv=None):
    parser = argparse.ArgumentParser(description="Convert a dect_scan export to a .iq file.")
    parser.add_argument("input", help="saved console log, or - for standard input")
    parser.add_argument("-o", "--output", help="the .iq file (default: the input name with .iq)")
    parser.add_argument("--plot", action="store_true", help="print the block powers")
    args = parser.parse_args(argv)

    output = args.output
    if output is None:
        if args.input == "-":
            parser.error("-o is needed when reading standard input")
        output = os.path.splitext(args.input)[0] + ".iq"
    if args.input != "-" and os.path.abspath(output) == os.path.abspath(args.input):
        parser.error("the output would overwrite the input")

    try:
        if args.input == "-":
            text = sys.stdin.read()
        else:
            with open(args.input, "r", encoding="utf-8", errors="replace") as handle:
                text = handle.read()
        words, seen = parse(text.splitlines())
        with open(output, "wb") as handle:
            handle.write((words if sys.byteorder == "little" else byteswapped(words)).tobytes())
    except (OSError, ExportError) as error:
        print("iq_plot: %s" % error, file=sys.stderr)
        return 1

    if seen > 1:
        print("iq_plot: %d exports found, used the last one" % seen, file=sys.stderr)
    print("wrote %s: %d samples" % (output, len(words)))
    if args.plot:
        plot(block_powers(words), sys.stdout)
    return 0


if __name__ == "__main__":
    sys.exit(main())
