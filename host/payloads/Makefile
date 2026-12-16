# On-deck payloads for the USB bootstrap (docs/usb-bootstrap-handoff.md),
# built with the port's toolchain image. screen_full links at STAGING, which
# host/xdj_bigscreen.py picks on the deck (scan.bin) and passes in.
#   make -C host/payloads screen_full.bin STAGING=0x0A900000
#   make -C host/payloads scan.bin checksum.bin
#   make -C host/payloads screen_emu.bin     # emulator harness (no SQ), tools: test_payload_screen.py
ROOT    := $(abspath $(CURDIR)/../..)
IMG     ?= freedj-sh4-gcc
DOCKER  := docker run --rm -u $(shell id -u):$(shell id -g) -v $(ROOT):/w -w /w/host/payloads $(IMG)
CC      := $(DOCKER) sh4-linux-gnu-gcc
OBJCOPY := $(DOCKER) sh4-linux-gnu-objcopy
DD      := ../../cdj2000/common/deck_draw.c
FONT    := ../../cdj2000/build-xdj1000mk2/font.h
STAGING ?= 0x0A900000
CACHED  ?= 0
# CACHED=1: link at the P1 (cacheable) alias and run with the caches on.
SEG     := $(if $(filter 1,$(CACHED)),0x80000000,0xA0000000)
P2      := $(shell python3 -c 'print(hex(int("$(STAGING)", 0) | $(SEG)))')
XFLAGS  := $(if $(filter 1,$(CACHED)),-DCACHED,)
CFLAGS  := -m4a -ml -O2 -ffreestanding -fno-builtin -nostdlib -fno-pic -fno-stack-protector -std=c11 -Wall
DDFLAGS := -DDD_RGB565 -DDD_PROF -I../../cdj2000/common -I../../cdj2000/build-xdj1000mk2
LDFLAGS := -Wl,-N -Wl,--build-id=none

.PHONY: FORCE all
all: scan.bin checksum.bin screen_full.bin
FORCE:

# STAGING is a make variable, not a file: relink every time.
screen_full.elf: screen_full.c $(DD) $(FONT) FORCE
	$(CC) $(CFLAGS) $(DDFLAGS) $(XFLAGS) -DDD_SQ $(LDFLAGS) -Wl,-Ttext=$(P2) -Wl,-e,_start \
	  screen_full.c $(DD) -lgcc -o $@

screen_emu.elf: emu_stub.S screen_full.c $(DD) $(FONT)
	$(CC) $(CFLAGS) $(DDFLAGS) $(LDFLAGS) -Wl,-Ttext=0xA8000000 -Wl,-e,_stub \
	  emu_stub.S screen_full.c $(DD) -lgcc -o $@

scan.elf checksum.elf regs.elf ethregs.elf usbprobe.elf fastload.elf scif2.elf: %.elf: %.c
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-Ttext=0xA8080B00 -Wl,-e,_start $< -o $@

# The XDJ-700's fast loader: the same source at its stock 1.15 scratch gap
# (0x73A00 above the MK2's), on the USB1 controller (fastload.c).
fastload_xdj700.elf: fastload.c
	$(CC) $(CFLAGS) $(LDFLAGS) -DFL_PARAMS=0xA80F4400u -DFL_MBOX=0xA80F4900u -DFL_USB=0xA4D90000u \
		-Wl,-Ttext=0xA80F4500 -Wl,-e,_start $< -o $@

# The DSP's registers through the host port, at the XDJ-700's gap (installer ?dsp).
dspregs_xdj700.elf peek_xdj700.elf: %_xdj700.elf: %.c
	$(CC) $(CFLAGS) $(LDFLAGS) -DDR_BASE=0xA80F4400u -Wl,-Ttext=0xA80F4500 -Wl,-e,_start $< -o $@

# The takeover runs outside the image it copies to DRAM base: link it up at 0x14900000.
takeover.elf: takeover.c
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-Ttext=0xB4900000 -Wl,-e,_start $< -o $@

%.bin: %.elf
	$(OBJCOPY) -O binary -R .bss -R .comment $< $@

$(FONT):
	$(MAKE) -C ../../cdj2000 BOARD=xdj1000mk2 build-xdj1000mk2/font.h
