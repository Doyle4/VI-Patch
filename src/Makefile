# VI-Patch payload. Needs the PS5 payload SDK (PS5_PAYLOAD_SDK). Build radio/vi-radio.elf and
# radio/custom/radiocustom.elf first; they are embedded into vi-patch.elf.
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
CFLAGS := -Wall -Wextra -O2
all:
	cd radio && xxd -i vi-radio.elf > ../vi_radio_elf.h
	cd radio/custom && xxd -i radiocustom.elf > ../../radiocustom_elf.h
	$(CC) $(CFLAGS) -o vi-patch.elf vipatch.c
