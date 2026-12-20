# The CDJ-2000 main board image (SH7763, SH-4A, little-endian).  The compiler
# comes from a Docker image (tools/Dockerfile), so the host needs only Docker:
#   make            build build/main.bin
#   make emu        run it on cdj-nxs2-qemu's emulated CDJ-2000 (console on stdout)
#   make test       boot it on the emulator and check the panel end to end
# Shared with the ESP32 decks, compiled as they are (never edited from here):
#   ../src/deck_event.{h,cpp}            the deck events
#   ../p4/deck/main/prolink.{h,cpp}      Pro DJ Link (on shim/: ESP-IDF headers over our stack)
#   ../p4/deck/main/rekordbox.{h,cpp}    the stick's rekordbox analysis (stdio/dirent on main/files.cpp)
#   ../p4/deck/main/stream.{h,cpp}       the track stream: WAV, MP3 (minimp3) into a window round the playhead
#   ../src/wsola.{h,cpp}                 time stretching for MASTER TEMPO
IMG     ?= freedj-sh4-gcc
DOCKER  := docker run --rm -u $(shell id -u):$(shell id -g) -v $(abspath $(CURDIR)/..):/w -w /w/cdj2000 $(IMG)
CROSS   := sh4-linux-gnu-
ARCH    := -m4a -ml -O2 -fno-builtin -nostdlib -fno-pic -fno-stack-protector \
           -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -Wall -Wextra -Imain -Ishim -Icommon -I../src -I../p4/deck/main
CFLAGS  := $(ARCH) -ffreestanding -std=c11
# C++ is compiled hosted (libstdc++'s headers refuse -ffreestanding) but links
# nothing from the system: main/runtime.cpp gives it a heap and its error
# hooks, and instantiates std::string here instead of taking it from libstdc++.
CXXFLAGS := $(ARCH) -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit
# BOARD=cdj2000 (the default, into build/) or xdj1000mk2 (build-xdj1000mk2/):
# main/board.h holds what differs.
BOARD   ?= cdj2000
# SQ=1 builds the deck's software blitter to use SH-4 store queues (8x faster
# fills, ~58 fps; see docs/performance.md).  Off by default: the store-queue
# write path is validated on real hardware, not in QEMU (whose SQ model does
# not order writeback against the overlay stores drawn on top), so the emulator
# tests run the plain pixel path.  The deployable XDJ image is built with SQ=1.
SQ      ?= 0
ifeq ($(SQ),1)
SQFLAG  := -DDD_SQ
endif
ifeq ($(BOARD),cdj2000)
B       := build
BOARD_OBJS := $(B)/dsp.o $(B)/dsp_blob.o $(B)/screen.o
LINK_ORG := 0xA4000000
LINK_ENT := 0xA4000800
LINK_LEN := 64M
EXTRA   := build/gui.flash
else ifeq ($(BOARD),xdj1000mk2)
B       := build-xdj1000mk2
ARCH    += -DBOARD_XDJ1000MK2 -DBOARD_SH7724
CFLAGS  += -DBOARD_XDJ1000MK2 -DBOARD_SH7724
CXXFLAGS += -DBOARD_XDJ1000MK2 -DBOARD_SH7724
BOARD_OBJS := $(B)/dsp_c6747.o $(B)/dsp_blob.o $(B)/screen_lcdc.o $(B)/deck_draw.o $(B)/hidshell.o
# Linked at the cached P1 alias: start.S is entered at P2 (0xA8000800, by
# the takeover or the emulator), turns the instruction cache on and jumps up.
LINK_ORG := 0x88000000
LINK_ENT := 0x88000800
LINK_LEN := 256M
EXTRA   :=
else ifeq ($(BOARD),xdj700)
# Same SoC as the XDJ-1000MK2 (SH7724): shares the SH7724 family code
# (BOARD_SH7724).  It differs in its USB: the two blocks swap roles (the
# stick host is USB0, the HID shell USB1: main/board.h), so the stick is read
# by the CPU, not by the MK2's USB1 DMA (usb.cpp).
B       := build-xdj700
ARCH    += -DBOARD_XDJ700 -DBOARD_SH7724
CFLAGS  += -DBOARD_XDJ700 -DBOARD_SH7724
CXXFLAGS += -DBOARD_XDJ700 -DBOARD_SH7724
BOARD_OBJS := $(B)/dsp_c6747.o $(B)/dsp_blob.o $(B)/screen_lcdc.o $(B)/deck_draw.o $(B)/hidshell.o
LINK_ORG := 0x88000000
LINK_ENT := 0x88000800
LINK_LEN := 256M
EXTRA   :=
else
$(error BOARD is cdj2000, xdj1000mk2 or xdj700)
endif
OBJS    := $(B)/start.o $(B)/main.o $(B)/scif.o $(B)/tmu.o $(B)/libc.o $(B)/printf.o $(B)/panel.o $(B)/hid.o \
           $(B)/coop.o $(B)/coop_switch.o $(B)/netstack.o $(B)/usb.o $(B)/stick.o $(B)/fat.o $(B)/files.o $(B)/runtime.o \
           $(BOARD_OBJS) $(B)/engine.o \
           $(B)/stream.o $(B)/wsola.o $(B)/mp3.o $(B)/mpeg_pow43.o \
           $(B)/stems.o $(B)/stemstream.o $(B)/lossless_flac.o \
           $(B)/deck_event.o $(B)/prolink.o $(B)/rekordbox.o $(B)/pdb.o $(B)/nfsd.o $(B)/nfsc.o $(B)/dbserver.o $(B)/aes67.o

all: $(B)/main.bin $(EXTRA)

$(B)/%.o: main/%.c main/*.h | $(B)
	$(DOCKER) $(CROSS)gcc $(CFLAGS) -c $< -o $@
$(B)/%.o: main/%.cpp main/*.h common/*.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -c $< -o $@
# glibc's headers mark FILE* and DIR* arguments nonnull; ours check anyway.
$(B)/files.o: CXXFLAGS += -Wno-nonnull-compare
$(B)/%.o: main/%.S | $(B)
	$(DOCKER) $(CROSS)gcc $(CFLAGS) -c $< -o $@
# The DSP's program: GNU binutils for the C6000, from their own image (tools/Dockerfile.c6x).
C6X_IMG ?= freedj-c6x-as
C6X     := docker run --rm -u $(shell id -u):$(shell id -g) -v $(CURDIR):/w -w /w $(C6X_IMG)
build/dsp.bin: dsp/audio.s | build
	$(C6X) sh -c "tic6x-elf-as -mlittle-endian -march=c67x+ dsp/audio.s -o build/dsp_audio.o && \
	  tic6x-elf-ld -EL -Ttext 0x10002000 -e _start build/dsp_audio.o -o build/dsp.elf && \
	  tic6x-elf-objcopy -O binary build/dsp.elf build/dsp.bin && \
	  tic6x-elf-nm build/dsp.elf | awk '\$$3 == \"loop\" { print \"0x\" \$$1 }' > build/dsp.idle"
# The XDJ-1000MK2's C6747 program (dsp/stems: audio out and the stems'
# FLAC), in C: GCC for the C6000 (tools/Dockerfile.c6x-gcc), at 0xC0100000.
C6XGCC_IMG ?= freedj-c6x-gcc
C6XGCC  := docker run --rm -u $(shell id -u):$(shell id -g) -v $(abspath ..):/w -w /w/cdj2000 $(C6XGCC_IMG)
C6XCF   := -march=c674x -mlittle-endian -O3 -std=c11 -ffreestanding -msdata=none -I../p4/deck/main/third_party/lossless-decoders/include -Idsp/stems
build/dsp_stems_xdj700.bin: STEMS_DEF := -DDSPX_SDRAM_32MB
build/dsp_stems_xdj700.bin: STEMS_IDLE := build/dsp_c6747_xdj700.idle
build/dsp_stems.bin: STEMS_IDLE := build/dsp_c6747.idle
build/dsp_stems.bin build/dsp_stems_xdj700.bin: dsp/stems/main.c dsp/stems/render.c dsp/stems/wsola.c dsp/stems/wsola_glue.h dsp/stems/track.c \
                     ../p4/deck/main/third_party/mpeg-decoders/src/mp3.c ../p4/deck/main/third_party/mpeg-decoders/src/mpeg_pow43.c \
                     dsp/stems/start.s dsp/stems/shared.h dsp/stems/link.ld ../p4/deck/main/third_party/lossless-decoders/src/lossless_flac.c | build
	$(C6XGCC) sh -c "tic6x-elf-gcc $(C6XCF) $(STEMS_DEF) -fno-builtin -c dsp/stems/main.c -o $(@:.bin=)_main.o && \
	  tic6x-elf-gcc $(C6XCF) $(STEMS_DEF) -fno-builtin -c dsp/stems/render.c -o $(@:.bin=)_render.o && \
	  tic6x-elf-gcc $(C6XCF) $(STEMS_DEF) -fno-builtin -c dsp/stems/wsola.c -o $(@:.bin=)_wsola.o && \
	  tic6x-elf-gcc $(C6XCF) $(STEMS_DEF) -Idsp/stems/libc -I../p4/deck/main/third_party/mpeg-decoders/include -fno-builtin -c dsp/stems/track.c -o $(@:.bin=)_track.o && \
	  tic6x-elf-gcc $(C6XCF) $(STEMS_DEF) -Idsp/stems/libc -I../p4/deck/main/third_party/mpeg-decoders/include -c ../p4/deck/main/third_party/mpeg-decoders/src/mp3.c -o $(@:.bin=)_mp3.o && \
	  tic6x-elf-gcc $(C6XCF) $(STEMS_DEF) -Idsp/stems/libc -I../p4/deck/main/third_party/mpeg-decoders/include -c ../p4/deck/main/third_party/mpeg-decoders/src/mpeg_pow43.c -o $(@:.bin=)_pow43.o && \
	  tic6x-elf-gcc $(C6XCF) $(STEMS_DEF) -c ../p4/deck/main/third_party/lossless-decoders/src/lossless_flac.c -o $(@:.bin=)_flac.o && \
	  tic6x-elf-as -mlittle-endian -march=c674x dsp/stems/start.s -o $(@:.bin=)_start.o && \
	  tic6x-elf-gcc -march=c674x -mlittle-endian -nostdlib -Wl,--no-warn-rwx-segments -T dsp/stems/link.ld $(@:.bin=)_start.o \
	    $(@:.bin=)_main.o $(@:.bin=)_render.o $(@:.bin=)_wsola.o $(@:.bin=)_track.o $(@:.bin=)_mp3.o $(@:.bin=)_pow43.o $(@:.bin=)_flac.o \
	    -lgcc -o $(@:.bin=.elf) && \
	  tic6x-elf-objcopy -O binary $(@:.bin=.elf) $@"
	$(C6XGCC) sh -c "tic6x-elf-nm $(@:.bin=.elf)" | awk '$$3 == "loop" { print "0x" $$1 }' > $(STEMS_IDLE)
# The monitor, linked where it is loaded: 0x11818000 (the XDJ-1000MK2), or
# 0x11833000 on the XDJ-700, whose stock 1.15 uses L2 at 0x11818000.
build/dsp_monitor.bin: MON_BASE := 0x11818000
build/dsp_monitor_xdj700.bin: MON_BASE := 0x11833000
build/dsp_monitor_xdj700.bin: MON_SYMS := --defsym MON_KEEP_SDRAM=1
build/dsp_monitor.bin build/dsp_monitor_xdj700.bin: dsp/monitor_c6747.s | build
	$(C6X) sh -c "tic6x-elf-as -mlittle-endian -march=c674x --defsym MON_BASE=$(MON_BASE) $(MON_SYMS) dsp/monitor_c6747.s -o $(@:.bin=.o) && \
	  tic6x-elf-ld -EL -Ttext $(MON_BASE) -e _start $(@:.bin=.o) -o $(@:.bin=.elf) && \
	  tic6x-elf-objcopy -O binary $(@:.bin=.elf) $@"
ifeq ($(BOARD),cdj2000)
DSP_BIN := build/dsp.bin
else
DSP_BIN := build/dsp_stems$(if $(filter xdj700,$(BOARD)),_xdj700).bin
DSP_MON := build/dsp_monitor$(if $(filter xdj700,$(BOARD)),_xdj700).bin
endif
$(B)/dsp_blob.o: main/dsp_blob.S $(DSP_BIN) $(DSP_MON) | $(B)
	$(DOCKER) $(CROSS)gcc $(CFLAGS) -DDSP_BIN='"$(DSP_BIN)"' $(if $(DSP_MON),-DDSP_MON_FILE='"$(DSP_MON)"') -c $< -o $@
# The display processor's program (gui/, GNU GCC for the Blackfin, from
# tools/Dockerfile.bfin) and its flash: an LDR stream and the boot splash.
BFIN_IMG ?= freedj-bfin-gcc
BFIN    := docker run --rm -u $(shell id -u):$(shell id -g) -v $(CURDIR):/w -w /w $(BFIN_IMG)
build/font.h: tools/font.py | build
	python3 tools/font.py build/font.h
build/gui.elf: gui/gui.c common/deck_draw.c common/deck_draw.h gui/crt0.S gui/link.ld common/screen_link.h build/font.h | build
	$(BFIN) sh -c "bfin-elf-gcc -mcpu=bf531 -O2 -ffreestanding -nostdlib -Wall -Icommon -Ibuild -c gui/gui.c -o build/gui.o && \
	  bfin-elf-gcc -mcpu=bf531 -c gui/crt0.S -o build/gui_crt0.o && \
	  bfin-elf-gcc -mcpu=bf531 -nostdlib -T gui/link.ld build/gui_crt0.o build/gui.o -lgcc -o build/gui.elf"
build/splash.rgb555: tools/splash.py | build
	python3 tools/splash.py build/splash.rgb555 build/splash.png
# The XDJ-1000MK2 draws the same screen on its main board, at 800x480 RGB565,
# with the fonts baked 1.7 times the size.
# (Only there: for the CDJ-2000, $(B) is build/, and this would replace the
# rule above for its own build/font.h.)
ifneq ($(B),build)
$(B)/font.h: tools/font.py Makefile | $(B)
	python3 tools/font.py $@ 1.7 xdj
endif
.PHONY: test-dsp-layout test-hid test-stick test-skin test-draw test-stream FORCE
FORCE:
# Rebuild deck_draw.o whenever SQ flips (the two variants share one object path).
$(B)/sq.stamp: FORCE | $(B)
	@printf '%s' '$(SQ)' | cmp -s - $@ 2>/dev/null || printf '%s' '$(SQ)' > $@
$(B)/deck_draw.o: common/deck_draw.c common/deck_draw.h common/screen_link.h $(B)/font.h $(B)/sq.stamp | $(B)
	$(DOCKER) $(CROSS)gcc $(CFLAGS) -DDD_RGB565 $(SQFLAG) -I$(B) -c $< -o $@
build/gui.flash: build/gui.elf build/splash.rgb555 tools/mkflash.py
	python3 tools/mkflash.py build/gui.elf build/splash.rgb555 build/gui.flash
$(B)/deck_event.o: ../src/deck_event.cpp ../src/deck_event.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -c $< -o $@
# The P4 deck's track stream (WAV, and MP3 through backspin-dj/mpeg-decoders,
# vendored in third_party/mpeg-decoders) and the shared WSOLA.
MP3DIR  := ../p4/deck/main/third_party/mpeg-decoders
MP3DEFS := -I$(MP3DIR)/include
# Tracks: WAV, MP3 (mpeg-decoders) and FLAC (lossless-decoders, as the stems).
$(B)/stream.o: ../p4/deck/main/stream.cpp ../p4/deck/main/stream.h ../p4/deck/main/third_party/lossless-decoders/include/lossless_flac.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) $(MP3DEFS) -I$(LDDIR)/include -c $< -o $@
# OverCue-prepared stems (CDJMODS/), FLAC pages through
# backspin-dj/lossless-decoders (vendored in third_party/lossless-decoders).
LDDIR := ../p4/deck/main/third_party/lossless-decoders
$(B)/stems.o: ../p4/deck/main/stems.cpp ../p4/deck/main/stems.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -I$(LDDIR)/include -c $< -o $@
$(B)/stemstream.o: ../p4/deck/main/stemstream.cpp ../p4/deck/main/stemstream.h ../p4/deck/main/stems.h ../p4/deck/main/stream.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -c $< -o $@
$(B)/lossless_flac.o: $(LDDIR)/src/lossless_flac.c $(LDDIR)/include/lossless_flac.h | $(B)
	$(DOCKER) $(CROSS)gcc $(CFLAGS) -std=c11 -I$(LDDIR)/include -c $< -o $@
$(B)/mp3.o: $(MP3DIR)/src/mp3.c $(MP3DIR)/include/*.h | $(B)
	$(DOCKER) $(CROSS)gcc $(CFLAGS) -std=c11 -ffp-contract=off $(MP3DEFS) -c $< -o $@
$(B)/mpeg_pow43.o: $(MP3DIR)/src/mpeg_pow43.c $(MP3DIR)/include/*.h | $(B)
	$(DOCKER) $(CROSS)gcc $(CFLAGS) -std=c11 -ffp-contract=off $(MP3DEFS) -c $< -o $@
$(B)/wsola.o: ../src/wsola.cpp ../src/wsola.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -DWSOLA_NATIVE -c $< -o $@
$(B)/engine.o: main/engine.cpp main/*.h ../p4/deck/main/*.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -DWSOLA_NATIVE $(MP3DEFS) -c $< -o $@
$(B)/rekordbox.o: ../p4/deck/main/rekordbox.cpp ../p4/deck/main/rekordbox.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -c $< -o $@
$(B)/prolink.o: ../p4/deck/main/prolink.cpp ../p4/deck/main/prolink.h shim/*.h shim/*/*.h main/*.h | $(B)
	$(DOCKER) $(CROSS)g++ $(CXXFLAGS) -Wno-unused-parameter -c $< -o $@
# The link script at this board's DRAM base (link.ld is the CDJ-2000's).
$(B)/link.ld: link.ld Makefile | $(B)
	sed -e 's/0xA4000800/$(LINK_ENT)/' -e 's/0xA4000000/$(LINK_ORG)/g' -e 's/LENGTH = 64M/LENGTH = $(LINK_LEN)/' $< > $@
$(B)/main.elf: $(OBJS) $(B)/link.ld
	$(DOCKER) $(CROSS)gcc $(ARCH) -T $(B)/link.ld -Wl,--build-id=none -Wl,--no-warn-rwx-segments $(OBJS) -lgcc -o $@
$(B)/main.bin: $(B)/main.elf
	$(DOCKER) $(CROSS)objcopy -O binary $< $@
$(B):
	mkdir -p $(B)
ifneq ($(B),build)
build:
	mkdir -p build
endif

image:
	docker build -t $(IMG) tools
	docker build -t $(C6X_IMG) -f tools/Dockerfile.c6x tools
	docker build -t $(BFIN_IMG) -f tools/Dockerfile.bfin tools

# The shared control layer (main/hid.cpp) on the host, both boards' maps.
# The OverCue stems reader on the host, against a prepared stick in a folder.
STEMS_STICK ?= $(HOME)/.local/share/opendeck-test/oc-source
test-stems:
	mkdir -p build && gcc -std=c11 -O2 -c -I$(LDDIR)/include $(LDDIR)/src/lossless_flac.c -o build/lossless_flac_host.o && \
	g++ -std=c++17 -O2 -Wall -Wextra -I../p4/deck/main -I$(LDDIR)/include tools/test_stems.cpp ../p4/deck/main/stems.cpp \
	    build/lossless_flac_host.o -o build/test_stems && build/test_stems $(STEMS_STICK)

# Stems played through the deck's own TrackStream, on the host.
test-stemstream:
	mkdir -p build && gcc -std=c11 -O2 -c -I$(LDDIR)/include $(LDDIR)/src/lossless_flac.c -o build/lossless_flac_host.o && \
	gcc -std=c11 -O2 -ffp-contract=off -c -I$(MP3DIR)/include $(MP3DIR)/src/mp3.c -o build/mp3_host.o && \
	gcc -std=c11 -O2 -ffp-contract=off -c -I$(MP3DIR)/include $(MP3DIR)/src/mpeg_pow43.c -o build/mpeg_pow43_host.o && \
	g++ -std=c++17 -O2 -Wall -Wextra -Itools/hostshim -Ishim -I../p4/deck/main -I$(LDDIR)/include -I$(MP3DIR)/include \
	    tools/test_stemstream.cpp ../p4/deck/main/stemstream.cpp ../p4/deck/main/stems.cpp ../p4/deck/main/stream.cpp \
	    build/lossless_flac_host.o build/mp3_host.o build/mpeg_pow43_host.o -o build/test_stemstream && build/test_stemstream $(STEMS_STICK)

# The deck's TrackStream played backwards, on the host.
test-stream:
	mkdir -p build && gcc -std=c11 -O2 -c -I$(LDDIR)/include $(LDDIR)/src/lossless_flac.c -o build/ts_flac.o && \
	gcc -std=c11 -O2 -ffp-contract=off -c -I$(MP3DIR)/include $(MP3DIR)/src/mp3.c -o build/ts_mp3.o && \
	gcc -std=c11 -O2 -ffp-contract=off -c -I$(MP3DIR)/include $(MP3DIR)/src/mpeg_pow43.c -o build/ts_pow43.o && \
	g++ -std=c++17 -O2 -Wall -Wextra -Itools/hostshim -Ishim -I../p4/deck/main -I$(LDDIR)/include -I$(MP3DIR)/include \
	    tools/test_stream_back.cpp ../p4/deck/main/stream.cpp build/ts_flac.o build/ts_mp3.o build/ts_pow43.o -o build/test_stream_back && build/test_stream_back

# The C6747's SDRAM map against each XDJ's real SDRAM (the XDJ-700 has 32 MB,
# the MK2 64 MB; the emulator gives both 64), and each image's DSP program.
test-dsp-layout:
	$(MAKE) BOARD=xdj1000mk2 SQ=$(SQ) && $(MAKE) BOARD=xdj700 SQ=$(SQ) && python3 tools/test_dsp_layout.py

test-hid:
	mkdir -p build && g++ -std=c++17 -O1 -Wall -Wextra -Imain -I../src tools/test_hid.cpp main/hid.cpp ../src/deck_event.cpp -o build/test_hid && build/test_hid

# The XDJs' touch layout (common/xdj_skin.h), as built for each.
test-skin:
	mkdir -p build && for b in XDJ1000MK2 XDJ700; do echo "$$b"; \
	  gcc -std=c11 -O1 -Wall -Wextra -Wno-unused-const-variable -DBOARD_$$b -Icommon tools/test_xdj_skin.c -o build/test_skin_$$b && build/test_skin_$$b || exit 1; done

# The XDJ-700's PERFORM screen as common/deck_draw.c draws it, on the host: the
# stem column needs a prepared stick in the emulator, not here.
test-draw:
	$(MAKE) BOARD=xdj700 build-xdj700/font.h && mkdir -p build && gcc -std=gnu11 -O1 -Wall -Wextra -Wno-unused-function -DBOARD_XDJ700 -DDD_RGB565 \
	  -Ibuild-xdj700 -Icommon tools/test_perform_draw.c -o build/test_perform_draw && build/test_perform_draw

# main/stick.cpp's hot-plug state machine, on the host against a fake port.
test-stick:
	mkdir -p build && g++ -std=c++17 -O1 -Wall -Wextra -Imain -I../src -I../p4/deck/main tools/test_stick.cpp main/stick.cpp -o build/test_stick && build/test_stick

emu: $(B)/main.bin build/gui.flash
	tools/run_emu.sh $(B)/main.bin

# The CDJ-2000 runs every test; the XDJ-1000MK2 all but the Blackfin's splash
# (it has no display processor: the main board draws its screen).  The XDJs
# also play a long track (test_longplay: the XDJ-700 froze 6 s in when its
# track ring ran past its 32 MB, issue #6) and stall their DSP on purpose
# (test_dsp_watchdog); both need a cdj-nxs2-qemu that gives the xdj700 machine
# its own 32 MB and has CDJ_C6747_STALL_MS.
ifeq ($(BOARD),cdj2000)
test: $(B)/main.bin build/gui.flash test-hid test-stick
	$(MAKE) test-emu
# The emulator tests alone, on the images as they are built (SQ=0).
test-emu:
	python3 tools/test_splash.py $(B)/main.bin
	python3 tools/test_panel.py $(B)/main.bin
	python3 tools/test_link.py $(B)/main.bin
	python3 tools/test_usb.py $(B)/main.bin
	python3 tools/test_hotplug.py $(B)/main.bin
	python3 tools/test_audio.py $(B)/main.bin
	python3 tools/test_deck_link.py $(B)/main.bin
	python3 tools/test_sync.py $(B)/main.bin
	python3 tools/test_perform.py $(B)/main.bin
	python3 tools/test_color.py $(B)/main.bin
	python3 tools/test_touch.py $(B)/main.bin
	python3 tools/test_browse.py $(B)/main.bin
	python3 tools/test_taglist.py $(B)/main.bin
	python3 tools/test_perform_keys.py $(B)/main.bin
	python3 tools/test_playlist.py $(B)/main.bin
	python3 tools/test_menu.py $(B)/main.bin
	python3 tools/test_screen.py $(B)/main.bin
	python3 tools/test_nfs.py $(B)/main.bin
	python3 tools/test_nfs_freedj.py $(B)/main.bin
	python3 tools/test_dbserver.py $(B)/main.bin
else
test: $(B)/main.bin test-hid test-stick test-skin test-draw test-stream test-dsp-layout
	$(MAKE) test-emu
test-emu:
	BOARD=$(BOARD) python3 tools/test_panel.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_audio.py $(B)/main.bin
	BOARD=$(BOARD) TRACK_FORMAT=flac16 python3 tools/test_audio.py $(B)/main.bin
	BOARD=$(BOARD) TRACK_FORMAT=flac24 python3 tools/test_audio.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_longplay.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_dsp_watchdog.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_link.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_aes67.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_usb.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_hotplug.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_deck_link.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_sync.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_perform.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_color.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_touch.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_browse.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_taglist.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_perform_keys.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_playlist.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_menu.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_nfs.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_nfs_freedj.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_dbserver.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_link_share.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_link_sync.py $(B)/main.bin
	BOARD=$(BOARD) python3 tools/test_screen.py $(B)/main.bin
endif

clean:
	rm -rf build
.PHONY: all image emu test test-emu emu-image test-emu-docker clean
# The same with the emulator from a Docker image (tools/Dockerfile.emu), for
# CI and for hosts without a build of cdj-nxs2-qemu:
#   make emu-image; make BOARD=xdj700 && make BOARD=xdj700 test-emu-docker
EMU_IMG ?= freedj-emu
emu-image:
	docker build -t $(EMU_IMG) -f tools/Dockerfile.emu tools
# Every test runs, whatever the ones before it did; the failed ones are listed last.
# The emulator interprets the DSP, about 90 million of its cycles a second on
# a CI runner: at the C6747's own 300 MHz the DSP program's decoding ahead
# takes the deck below real time, and the tests that time its beats fail.
# EMU_DSP_MHZ clocks the emulated DSP slower (75 MHz still decodes and renders
# in time; 50 does not). EMU_DSP_MHZ=300 is the chip as it is.
# EMU_JIT=1 turns on the DSP's run-time JIT instead, warmed first
# (tools/emu_warm.py, modules in $(B)/jit): it compiled none of our DSP
# program's decoding when tried, so it is off.
EMU_DSP_MHZ ?= 75
# Tests that run and report, but do not fail the run, while they do not pass
# on the emulator in CI (by script name: every run of that script).
EMU_OPTIONAL ?=
EMU_JIT ?= 0
test-emu-docker:
	docker run --rm --init -u $(shell id -u):$(shell id -g) -e HOME=/tmp -e BOARD=$(BOARD) -e CDJ_C6747_MHZ=$(EMU_DSP_MHZ) $(if $(CI),-e CI=$(CI)) \
	  $(if $(filter 1,$(EMU_JIT)),-e C66X_JIT_AUTO=/w/cdj2000/$(B)/jit) \
	  -v $(abspath $(CURDIR)/..):/w -w /w/cdj2000 $(EMU_IMG) sh -c '\
	  python3 tools/emu_warm.py; \
	  make -s -n BOARD=$(BOARD) test-emu > /tmp/tests; bad=""; opt=""; skip=""; \
	  while read -r t; do echo; echo "=== $$t"; n=$${t##*tools/}; n=$${n%%.py*}; \
	    sh -c "$$t" </dev/null > /tmp/out 2>&1; rc=$$?; cat /tmp/out; \
	    k=$$(grep -c "^skip " /tmp/out); [ "$$k" -gt 0 ] && skip="$$skip\n  $$t: $$k (the emulator was not at real time)"; \
	    if [ $$rc -eq 0 ]; then :; else case " $(EMU_OPTIONAL) " in *" $$n "*) opt="$$opt\n  $$t";; *) bad="$$bad\n  $$t";; esac; fi; \
	  done < /tmp/tests; echo; \
	  if [ -n "$$skip" ]; then printf "real-time checks skipped (deck_time.py):$$skip\n"; fi; \
	  if [ -n "$$opt" ]; then printf "FAILED, but optional (EMU_OPTIONAL):$$opt\n"; fi; \
	  if [ -n "$$bad" ]; then printf "FAILED:$$bad\n"; exit 1; fi; echo "every required emulator test passed"'
