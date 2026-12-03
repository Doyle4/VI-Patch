# Build radiocustom.elf (needs the PS5 payload SDK and nasm). Set PS5_PAYLOAD_SDK first.
cd "$(dirname "$0")" || exit 1
nasm -f bin -o offcave.bin offcave.asm && printf '#define OFF_CAVE "%s"\n' "$(xxd -p offcave.bin | tr -d '\n')" > offcave.h || exit 1
nasm -f bin -o skipcave.bin skipcave.asm && printf '#define SKIP_CAVE "%s"\n' "$(xxd -p skipcave.bin | tr -d '\n')" > skipcave.h || exit 1
$PS5_PAYLOAD_SDK/bin/prospero-clang -Wall -Wextra -O2 -o radiocustom.elf radiocustom.c
