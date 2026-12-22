#!/usr/bin/env python3

# Copyright 2016 The Chromium Authors. All rights reserved.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

import binascii
import optparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def pack_shot_data(data, brotli):
  """Keep the offset TOC searchable; independently compress large entries."""
  if len(data) < 32 or data[8] or data[12:16] != b'CmnD' or data[16] != 1:
    raise ValueError('Expected little-endian ICU offset data')
  base, = struct.unpack_from('<H', data)
  if base < 24 or base + 4 > len(data):
    raise ValueError('Invalid ICU data header')
  count, = struct.unpack_from('<I', data, base)
  toc_end = base + 4 + count * 8
  if not count or toc_end > len(data):
    raise ValueError('Invalid ICU table of contents')
  offsets = [base + struct.unpack_from('<I', data, base + 8 + 8 * i)[0]
             for i in range(count)] + [len(data)]
  entries = list(zip(offsets, offsets[1:]))
  for start, end in entries:
    if not toc_end <= start < end <= len(data) or start % 16:
      raise ValueError('Invalid ICU data offsets')

  # A single invocation for the package keeps process startup off the
  # per-table path. Use short names even in a deeply nested checkout.
  # ICU reports an unknown length for the last entry. Leave it as is.
  with tempfile.TemporaryDirectory() as tmp:
    files = {}
    for i, (start, end) in enumerate(entries[:-1]):
      if end - start >= 4096 and len(files) < 256:
        files[i] = Path(tmp) / str(i)
        files[i].write_bytes(data[start:end])
    if files:
      names = [path.name for path in files.values()]
      subprocess.check_call([brotli, '-n'] + names, cwd=tmp)
      subprocess.check_call([brotli, '-d', '-n', '-f'] +
                            [name + '.br' for name in names], cwd=tmp)
    out = bytearray(data[:offsets[0]])
    slot = 0
    for i, (start, end) in enumerate(entries):
      struct.pack_into('<I', out, base + 8 + 8 * i, len(out) - base)
      raw = data[start:end]
      if i in files:
        if files[i].read_bytes() != raw:
          raise ValueError('Brotli round trip failed for ICU table %d' % i)
        compressed = files[i].with_suffix('.br').read_bytes()
        if len(compressed) + 32 < len(raw):
          # udata.cpp consumes the tag, cache index and two sizes.
          out.extend(struct.pack('<3sBII', b'SB1', slot, len(raw), len(compressed)))
          out.extend(compressed)
          out.extend(b'\xaa' * (-len(out) % 16))
          slot += 1
          continue
      out.extend(raw)
    return bytes(out)


parser = optparse.OptionParser()
parser.add_option("--pack-shot-data", metavar="BROTLI",
                  help="compress tables with the supplied host Brotli tool")
parser.add_option("--mac",
                  help="generate assembly file for Mac/iOS (default: False)",
                  action="store_true", default=False)
parser.add_option("--win32",
                  help="generate assembly file for 32bit Windows (default: False)",
                  action="store_true", default=False)
parser.add_option("--win64",
                  help="generate assembly file for 64bit Windows (default: False)",
                  action="store_true", default=False)
parser.add_option("--wasm",
                  help="generate a C array for WebAssembly, whose assembler "
                       "has no .long directive (default: False)",
                  action="store_true", default=False)
parser.set_usage("""make_data_assembly  icu_data [assembly_file] [--mac] [--win] [--win-on-linux]
    icu_data: ICU data file to generate assembly from.
    assembly_file: Output file converted from icu_data file.""")
(options, args) = parser.parse_args()

if len(args) < 1:
  parser.error("ICU data file is not given.")

input_file = args[0]
n = input_file.find(".dat")
if n == -1:
  sys.exit("%s is not an ICU .dat file." % input_file)

if len(args) < 2:
  output_file = input_file[0:n] + "_dat.S"
else:
  output_file = args[1]

if input_file.find("l.dat") == -1:
  if input_file.find("b.dat") == -1:
    sys.exit("%s has no endianness marker." % input_file)
  else:
    step = 1
else:
  step = -1

input_data = open(input_file, 'rb').read()
if options.pack_shot_data:
  input_data = pack_shot_data(input_data, os.path.abspath(options.pack_shot_data))
n = input_data.find(b'icudt')
if n == -1:
  sys.exit("Cannot find a version number in %s." % input_file)

version_number = input_data[n + 5:n + 7].decode("ascii")

output = open(output_file, 'w')

if options.mac:
  output.write(".globl _icudt%s_dat\n"
               "#ifdef U_HIDE_DATA_SYMBOL\n"
               "\t.private_extern _icudt%s_dat\n"
               "#endif\n"
               "\t.data\n"
               "\t.const\n"
               "\t.align 4\n"
               "_icudt%s_dat:\n" %tuple([version_number] * 3))
elif options.win32:
  output.write(".globl _icudt%s_dat\n"
               "\t.section .rdata\n"
               "\t.balign 16\n"
               "_icudt%s_dat:\n" % tuple([version_number] * 2))
elif options.win64:
  output.write(".globl icudt%s_dat\n"
               "\t.section .rdata\n"
               "\t.balign 16\n"
               "icudt%s_dat:\n" % tuple([version_number] * 2))
elif options.wasm:
  output.write("#include <stdint.h>\n"
               "#ifdef U_HIDE_DATA_SYMBOL\n"
               "__attribute__((visibility(\"hidden\")))\n"
               "#endif\n"
               "__attribute__((aligned(16))) const uint32_t icudt%s_dat[] = {" %
               version_number)
else:
  output.write(".globl icudt%s_dat\n"
               "\t.section .note.GNU-stack,\"\",%%progbits\n"
               "\t.section .rodata\n"
               "\t.balign 16\n"
               "#ifdef U_HIDE_DATA_SYMBOL\n"
               "\t.hidden icudt%s_dat\n"
               "#endif\n"
               "\t.type icudt%s_dat,%%object\n"
               "icudt%s_dat:\n" % tuple([version_number] * 4))

split = [binascii.hexlify(input_data[i:i + 4][::step]).decode('ascii').upper().lstrip('0')
        for i in range(0, len(input_data), 4)]

for i in range(len(split)):
  if (len(split[i]) == 0):
    value = '0'
  elif (len(split[i]) == 1):
    if not any((c in '123456789') for c in split[i]):
      value = '0x0' + split[i]
    else:
      value = split[i]
  elif (len(split[i]) % 2 == 1):
    value = '0x0' + split[i]
  else:
    value = '0x' + split[i]

  if (i % 32 == 0):
    output.write("\n" if options.wasm else "\n.long ")
  elif not options.wasm:
    output.write(",")
  output.write(value)
  if options.wasm:
    output.write(",")

output.write("\n};\n" if options.wasm else "\n")
output.close()
