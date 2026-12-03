# fnv.py: print size + FNV-1a 32 of the embedded radio ELFs (compare with the payload log line "fnv1a32 ..." / the release notes)
# usage: python3 fnv.py file.elf ...            (raw ELF files)
#        python3 fnv.py --header file.h ...      (xxd -i headers: vi_radio_elf.h, radiocustom_elf.h)
import re, sys
args = sys.argv[1:]
hdr = bool(args) and args[0] == '--header'
if hdr: args = args[1:]
for p in args:
    if hdr: b = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', open(p).read()))
    else: b = open(p, 'rb').read()
    h = 2166136261
    for c in b: h = ((h ^ c) * 16777619) & 0xffffffff
    print('embedded %s: %d bytes, fnv1a32 %08x' % (p, len(b), h))
