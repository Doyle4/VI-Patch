include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
CFLAGS := -Wall -Wextra -O2
all:
	cd ../radio && xxd -i vi-radio.elf > ../payload/vi_radio_elf.h
	cd ../radio/custom && xxd -i radiocustom.elf > ../../payload/radiocustom_elf.h
	python3 fnv.py ../radio/vi-radio.elf ../radio/custom/radiocustom.elf
	$(CC) $(CFLAGS) -o vi-patch.elf vipatch.c
	$(CC) $(CFLAGS) -DPRIVATE -o vi-patch-private.elf vipatch.c
