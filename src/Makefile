include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
CFLAGS := -Wall -Wextra -O2
# Custom radio wheel icon: the one 128x128 RGBA file (swap it here and rebuild)
ICON ?= icon/custom-icon-flat.rgba

# make          -> vi-patch.elf (works from a fresh clone: the radio ELFs are committed as vi_radio_elf.h / radiocustom_elf.h)
# make radio    -> regenerate those two headers from your own vi-radio.elf / radiocustom.elf (see radio/BUILD.md)
# make private  -> vi-patch-private.elf (only for maintainers who have patches_private.h; skipped otherwise)
all: ri_icon.h
	python3 fnv.py --header vi_radio_elf.h radiocustom_elf.h
	$(CC) $(CFLAGS) -o vi-patch.elf vipatch.c

ri_icon.h: $(ICON)
	python3 mk_icon_h.py $(ICON) ri_icon.h

radio:
	xxd -i -n vi_radio_elf radio/vi-radio.elf > vi_radio_elf.h
	xxd -i -n radiocustom_elf radio/custom/radiocustom.elf > radiocustom_elf.h
	python3 fnv.py --header vi_radio_elf.h radiocustom_elf.h

private: ri_icon.h
	@if [ -f patches_private.h ]; then $(CC) $(CFLAGS) -DPRIVATE -o vi-patch-private.elf vipatch.c; \
	 else echo "patches_private.h not found: private build skipped (maintainers only)"; fi

clean:
	rm -f vi-patch.elf vi-patch-private.elf

.PHONY: all radio private clean
