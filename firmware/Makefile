# Firmware for the tile and the hub.
#
#   make test         build core/ and sim/ for this PC and run every test
#   make test-tools   test the scripts in tools/ (needs python3; not part of `make`)
#   make boot         build/boot/boot.bin: the bootloader, the first 8 KB of every chip
#   make tile         build/tile/tile_a.img, tile_b.img: the tile's program for either
#                     slot, as tools/update.py sends it through the hub;
#                     build/tile/tile_factory.bin: bootloader and program, for a
#                     chip's first flashing (tools/flash_tile.py)
#   make hub          the same for the hub: build/hub/hub_a.img, hub_b.img,
#                     hub_factory.bin (first flashing: USB DFU)
#   make              test, tile and hub
#
#   make synth-demo        build/synth/*.wav: the instrument in synth/, to listen to
#   make synth-bank BANK=voices.syx   and every voice of a DX7 voice file
#   make play              the keyboard played through it and this PC's sound, as the
#                          keys move: make play ARGS="--patch PIPES --equal 13"
#   make synth-bench       what its sound costs, as a time on this PC
#   make synth-bench-arm   and as instructions of a Cortex-M4F and a Cortex-M7, in QEMU
#
#   make pianotool        build/pianotool/.../pianotool: the PC tools as one program
#                          that needs nothing else, with boot, tile and hub inside it
#                          (needs cargo, and Rust's library for x86_64-unknown-linux-musl)
#   make scales            fetch the Scala scale archive as it is now, and make of it
#                          pianotool/scales.pack again: the scales every pianotool has
#                          inside, to choose from. A build does not need this
#   make test-pianotool    the scripts' scenarios once more, with pianotool for the scripts
#   make test-dfu          its `hub` command, the hub's first program over USB, with an
#                          imitation of the chip's ROM
#   make test-page         pianotool's page in a browser: Firefox, with no window
#   make test-sound        the instrument as a page plays it, beside the one of this PC
#                          (needs clang, Rust's library for wasm32-unknown-unknown, node)
#
# boot, tile and hub need tools/fetch_deps.sh to have run, and python3.
# CROSS is the ARM toolchain's prefix: make tile CROSS=/path/to/bin/arm-none-eabi-

CROSS  ?= arm-none-eabi-
HOSTCC ?= cc
B      := build

.PHONY: all test test-tools boot tile hub clean synth-demo synth-tuning synth-bank synth-bench \
        synth-bench-arm play pianotool scales test-pianotool test-dfu test-page test-sound
all: test tile hub

clean:
	rm -rf $(B)

# ------------------------------------------------------------------ tests ---
# Everything in core/, sim/ and synth/ goes into every test program; a test
# is one file, tests/test_*.c.

CORE_SRC  := $(wildcard core/*.c)
SIM_SRC   := $(wildcard sim/*.c)
SYNTH_SRC := $(wildcard synth/*.c)
TESTS     := $(patsubst tests/%.c,%,$(wildcard tests/test_*.c))

HOST_CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror \
               -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
               -Icore -Isim -Isynth -Itests -MMD -MP
HOST_OBJ := $(patsubst %.c,$(B)/host/%.o,$(CORE_SRC) $(SIM_SRC) $(SYNTH_SRC))

$(B)/host/%.o: %.c
	@mkdir -p $(dir $@)
	@echo "  CC   $<"
	@$(HOSTCC) $(HOST_CFLAGS) -c $< -o $@

$(B)/host/%: $(B)/host/tests/%.o $(HOST_OBJ)
	@echo "  LINK $@"
	@$(HOSTCC) $(HOST_CFLAGS) $^ -lm -o $@

test: $(TESTS:%=$(B)/host/%)
	@fail=0; for t in $^; do ./$$t || fail=1; done; \
	if [ $$fail = 0 ]; then echo "all tests passed"; else echo "TESTS FAILED"; exit 1; fi

# The scripts are tested against tests/hubsim.c, which is the hub's and the
# tiles' programs behind a pipe, and against an imitation of the hub in
# Python; what they know of an image, against core/fw.c behind another pipe
# (tests/fwcheck.c).
test-tools: $(B)/host/hubsim $(B)/host/fwcheck $(B)/host/synthsim
	@python3 tests/test_mkimage.py
	@python3 tests/test_flash_tile.py
	@python3 tests/test_first_flash.py
	@python3 tests/test_update.py
	@python3 tests/test_monitor.py
	@python3 tests/test_synthsim.py
	@python3 tests/test_play.py
	@python3 tests/test_scales_pack.py

.PRECIOUS: $(B)/host/%.o
-include $(HOST_OBJ:.o=.d) $(TESTS:%=$(B)/host/tests/%.d) \
         $(B)/host/tests/hubsim.d $(B)/host/tests/fwcheck.d $(B)/host/tests/synthsim.d

# --------------------------------------------------------- the instrument ---
# synth/ is tested with everything else above (tests/test_synth.c). This is
# for hearing it and for knowing what it costs; synth/README.md says more.
#
# tests/synthsim.c plays a score into a WAV file; tools/synth_demo.py writes
# eight scores and has them played.
synth-demo: $(B)/host/synthsim
	@python3 tools/synth_demo.py $(B)/host/synthsim $(B)/synth

# Three of the eight are in tunings other than the usual one, with the sound
# fitted to the tuning. This plays the same in any tuning: TUNING is numbers
# of equal steps to the octave and Scala scale files (.scl), one or more.
synth-tuning: $(B)/host/synthsim
	@test -n "$(TUNING)" || { echo 'make synth-tuning TUNING="19 some/scale.scl"'; exit 2; }
	@python3 tools/synth_demo.py $(B)/host/synthsim $(B)/synth $(TUNING)

# The same for the sounds other people made for the DX7, of which there are
# thousands: tools/synth_bank.py plays every voice of a voice file the same
# few notes, into build/synth/<the file's name>/.
synth-bank: $(B)/host/synthsim
	@python3 tools/synth_bank.py $(B)/host/synthsim "$(BANK)" $(B)/synth

# And played from the keyboard: tools/play.py reads the hub's console for
# the keys as they move and tells tests/synthsim.c, which makes the sound
# for a program that plays it. ARGS are the options of tools/play.py.
play: $(B)/host/synthsim
	@python3 tools/play.py $(ARGS)

# tests/synthbench.c makes sound with every voice busy and says what one
# voice's one sample took. On this PC that is a time.
BENCH_SRC    := tests/synthbench.c $(SYNTH_SRC)
BENCH_DEP    := $(BENCH_SRC) $(wildcard synth/*.h)
BENCH_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -Isynth

$(B)/bench/synthbench: $(BENCH_DEP)
	@mkdir -p $(dir $@)
	@echo "  CC   $@"
	@$(HOSTCC) $(BENCH_CFLAGS) $(BENCH_SRC) -lm -o $@

synth-bench: $(B)/bench/synthbench
	@$(B)/bench/synthbench

# For the two kinds of ARM processor a sound module could have, it is a
# count of instructions: the program runs in QEMU, which is a Cortex-M4 or
# a Cortex-M7 in what each instruction does but not in how long it takes.
# For a guess at the time, a Cortex-M4 needs about one and a half cycles of
# its clock for an instruction of this kind, and a Cortex-M7, which does
# two at once when it can, a little under one. Those are rules of thumb;
# only the chip itself can say. Needs CROSS and qemu-system-arm.
BENCH_ARM := -mthumb -mfloat-abi=hard $(BENCH_CFLAGS) \
             -DBENCH_CLOCK=bench_instructions -DBENCH_TICK_NAME='"instructions"' \
             -nostartfiles --specs=rdimon.specs -Wl,--no-warn-rwx-segments -T tests/arm/mps2.ld
BENCH_ARM_DEP := $(BENCH_DEP) tests/arm/start.c tests/arm/mps2.ld
BENCH_QEMU := qemu-system-arm -nographic -semihosting-config enable=on,target=native -icount shift=0

$(B)/bench/synthbench_m4f.elf: $(BENCH_ARM_DEP)
	@mkdir -p $(dir $@)
	@echo "  CC   $@"
	@$(CROSS)gcc -mcpu=cortex-m4 -mfpu=fpv4-sp-d16 $(BENCH_ARM) tests/arm/start.c $(BENCH_SRC) -lm -o $@

$(B)/bench/synthbench_m7.elf: $(BENCH_ARM_DEP)
	@mkdir -p $(dir $@)
	@echo "  CC   $@"
	@$(CROSS)gcc -mcpu=cortex-m7 -mfpu=fpv5-d16 $(BENCH_ARM) tests/arm/start.c $(BENCH_SRC) -lm -o $@

synth-bench-arm: $(B)/bench/synthbench_m4f.elf $(B)/bench/synthbench_m7.elf
	@echo "Cortex-M4F:"
	@$(BENCH_QEMU) -M mps2-an386 -kernel $(B)/bench/synthbench_m4f.elf
	@echo "Cortex-M7:"
	@$(BENCH_QEMU) -M mps2-an500 -kernel $(B)/bench/synthbench_m7.elf

# ------------------------------------------------------------- ARM builds ---
# Our own files are compiled with -Wall -Wextra -Werror. The two libraries
# in deps/ are compiled as they come, by path, with their warnings left
# alone; nothing of theirs is ever run.

A   := deps/artery/libraries
USB := deps/tinyusb/src

ARM_CPU    := -mcpu=cortex-m4 -mthumb -mfloat-abi=soft
ARM_CFLAGS := $(ARM_CPU) -std=c11 -Os -g -ffunction-sections -fdata-sections -fno-common \
              -DAT32F405RCT7 -Icore -Iport/at32f405 \
              -isystem $(A)/cmsis/cm4/core_support -isystem $(A)/cmsis/cm4/device_support \
              -isystem $(A)/drivers/inc -MMD -MP
ARM_WARN   := -Wall -Wextra -Werror
ARM_LDFLAGS := $(ARM_CPU) -L port/at32f405 -nostartfiles \
               --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections
LD := port/at32f405

ARM_STARTUP := $(A)/cmsis/cm4/device_support/startup/gcc/startup_at32f402_405.s
ARTERY_SRC  := $(A)/cmsis/cm4/device_support/system_at32f402_405.c \
               $(patsubst %,$(A)/drivers/src/at32f402_405_%.c,adc crm dma flash gpio misc pwc tmr usart wdt)
PORT_SRC    := port/at32f405/port.c port/at32f405/uart.c port/at32f405/flash.c

# The bootloader: no port.c, one pin (BOOT0), only what it takes to choose a slot.
BOOT_SRC := boot/main.c core/fw.c core/util.c port/at32f405/flash.c \
            $(A)/cmsis/cm4/device_support/system_at32f402_405.c \
            $(patsubst %,$(A)/drivers/src/at32f402_405_%.c,crm flash gpio wdt)

TILE_SRC := $(CORE_SRC) $(PORT_SRC) tile/main.c $(ARTERY_SRC)
HUB_SRC  := $(CORE_SRC) $(PORT_SRC) port/at32f405/i2c.c hub/main.c hub/usb.c $(ARTERY_SRC) \
            $(A)/drivers/src/at32f402_405_i2c.c \
            $(patsubst %,$(USB)/%.c,tusb common/tusb_fifo device/usbd class/cdc/cdc_device \
              class/midi/midi_device portable/synopsys/dwc2/dcd_dwc2 portable/synopsys/dwc2/dwc2_common)

BOOT_OBJ := $(BOOT_SRC:%.c=$(B)/boot/%.o) $(ARM_STARTUP:%.s=$(B)/boot/%.o)
TILE_OBJ := $(TILE_SRC:%.c=$(B)/tile/%.o) $(ARM_STARTUP:%.s=$(B)/tile/%.o)
HUB_OBJ  := $(HUB_SRC:%.c=$(B)/hub/%.o) $(ARM_STARTUP:%.s=$(B)/hub/%.o)

TILE_CFLAGS := -Itile
HUB_CFLAGS  := -Ihub -isystem $(USB) -DCFG_TUSB_MCU=OPT_MCU_AT32F402_405

.PHONY: have-deps
have-deps:
	@test -d $(A) -a -d $(USB) || \
	{ echo "error: firmware/deps is missing; run: bash tools/fetch_deps.sh"; exit 1; }

$(B)/boot/deps/%.o: ARM_WARN :=
$(B)/tile/deps/%.o: ARM_WARN :=
$(B)/hub/deps/%.o: ARM_WARN :=

$(B)/boot/%.o: %.c | have-deps
	@mkdir -p $(dir $@)
	@echo "  CC   $<"
	@$(CROSS)gcc $(ARM_CFLAGS) $(ARM_WARN) -c $< -o $@

$(B)/tile/%.o: %.c | have-deps
	@mkdir -p $(dir $@)
	@echo "  CC   $<"
	@$(CROSS)gcc $(ARM_CFLAGS) $(TILE_CFLAGS) $(ARM_WARN) -c $< -o $@

$(B)/hub/%.o: %.c | have-deps
	@mkdir -p $(dir $@)
	@echo "  CC   $<"
	@$(CROSS)gcc $(ARM_CFLAGS) $(HUB_CFLAGS) $(ARM_WARN) -c $< -o $@

$(B)/boot/%.o: %.s | have-deps
	@mkdir -p $(dir $@)
	@echo "  AS   $<"
	@$(CROSS)gcc $(ARM_CPU) -c $< -o $@

$(B)/tile/%.o: %.s | have-deps
	@mkdir -p $(dir $@)
	@echo "  AS   $<"
	@$(CROSS)gcc $(ARM_CPU) -c $< -o $@

$(B)/hub/%.o: %.s | have-deps
	@mkdir -p $(dir $@)
	@echo "  AS   $<"
	@$(CROSS)gcc $(ARM_CPU) -c $< -o $@

# The bootloader is linked for the start of flash; the link fails if it
# outgrows its 8 KB. A program is compiled once and linked twice, for slot A
# and for slot B (core/fw.h): it runs only at the address it was linked for.
$(B)/boot/boot.elf: $(BOOT_OBJ) $(LD)/boot.ld $(LD)/sections.ld
	@echo "  LINK $@"
	@$(CROSS)gcc $(ARM_LDFLAGS) -T $(LD)/boot.ld -Wl,-Map=$(B)/boot/boot.map $(BOOT_OBJ) -o $@

$(B)/tile/tile_%.elf: $(TILE_OBJ) $(LD)/slot_%.ld $(LD)/sections.ld
	@echo "  LINK $@"
	@$(CROSS)gcc $(ARM_LDFLAGS) -T $(LD)/slot_$*.ld -Wl,-Map=$(B)/tile/tile_$*.map $(TILE_OBJ) -o $@

$(B)/hub/hub_%.elf: $(HUB_OBJ) $(LD)/slot_%.ld $(LD)/sections.ld
	@echo "  LINK $@"
	@$(CROSS)gcc $(ARM_LDFLAGS) -T $(LD)/slot_$*.ld -Wl,-Map=$(B)/hub/hub_$*.map $(HUB_OBJ) -o $@

%.bin: %.elf
	@$(CROSS)objcopy -O binary $< $@

# An image is the program with its length filled in and its checksum behind
# it. A factory file is a whole chip from 0x08000000 up to the settings:
# the bootloader, the image for slot A, and nothing in slot B.
%.img: %.bin tools/mkimage.py
	@echo "  IMG  $@"
	@python3 tools/mkimage.py image $< $@

$(B)/tile/tile_factory.bin: $(B)/boot/boot.bin $(B)/tile/tile_a.img tools/mkimage.py
	@echo "  IMG  $@"
	@python3 tools/mkimage.py factory $(B)/boot/boot.bin $(B)/tile/tile_a.img $@

$(B)/hub/hub_factory.bin: $(B)/boot/boot.bin $(B)/hub/hub_a.img tools/mkimage.py
	@echo "  IMG  $@"
	@python3 tools/mkimage.py factory $(B)/boot/boot.bin $(B)/hub/hub_a.img $@

boot: $(B)/boot/boot.bin
	@$(CROSS)size $(B)/boot/boot.elf

tile: $(B)/tile/tile_a.img $(B)/tile/tile_b.img $(B)/tile/tile_factory.bin
	@$(CROSS)size $(B)/tile/tile_a.elf

hub: $(B)/hub/hub_a.img $(B)/hub/hub_b.img $(B)/hub/hub_factory.bin
	@$(CROSS)size $(B)/hub/hub_a.elf

# -------------------------------------------------------------- pianotool ---
# The PC tools in one file, for a computer that has nothing else of this
# (pianotool/). Rust's musl target links it with no library left to find
# when it starts, and what it flashes is inside it: the files above, as they
# are when it is built. No crate but Rust's own library, so cargo needs no
# network.
PT_TARGET := x86_64-unknown-linux-musl
PIANOTOOL := $(B)/pianotool/$(PT_TARGET)/release/pianotool
PT_INSIDE := $(B)/tile/tile_factory.bin $(B)/tile/tile_a.img $(B)/tile/tile_b.img \
             $(B)/hub/hub_factory.bin $(B)/hub/hub_a.img $(B)/hub/hub_b.img

# The instrument a page of it plays is synth/ again, as WebAssembly: the
# browser runs it where it makes sound (pianotool/sound.js). clang compiles
# the C for that, and rustc links it: it has the linker, and the functions
# of math.h and string.h (pianotool/sound/lib.rs). clang says more of
# patches.c than gcc does: the fields that are left out there are meant.
WASMCC ?= clang
RUSTC  ?= rustc
SOUND  := $(B)/pianotool/sound.wasm
SOUND_OBJ := $(patsubst %.c,$(B)/pianotool/sound/%.o,$(notdir $(SYNTH_SRC)) sound.c)
SOUND_CFLAGS := --target=wasm32-unknown-unknown -ffreestanding -std=c11 -O2 -Wall -Wextra \
                -Werror -Wno-missing-field-initializers -Ipianotool/sound/include -Isynth
SOUND_DEP := $(wildcard synth/*.h pianotool/sound/include/*.h)

define SOUND_CC
	@mkdir -p $(dir $@)
	@echo "  WASM $<"
	@$(WASMCC) $(SOUND_CFLAGS) -c $< -o $@
endef

$(B)/pianotool/sound/%.o: synth/%.c $(SOUND_DEP)
	$(SOUND_CC)

$(B)/pianotool/sound/%.o: pianotool/sound/%.c $(SOUND_DEP)
	$(SOUND_CC)

$(SOUND): $(SOUND_OBJ) pianotool/sound/lib.rs
	@echo "  WASM $@"
	@$(RUSTC) --edition 2021 --target wasm32-unknown-unknown --crate-type cdylib \
	    -C opt-level=s -C panic=abort -C strip=symbols \
	    $(SOUND_OBJ:%=-C link-arg=$(CURDIR)/%) pianotool/sound/lib.rs -o $@

# The names of its patches, as the synth numbers them: pianotool takes a
# patch by its name too (pianotool/src/voice.rs).
PT_PATCHES := $(B)/pianotool/patches.txt

$(PT_PATCHES): $(B)/host/synthsim
	@mkdir -p $(dir $@)
	@$(B)/host/synthsim -l > $@.new && mv $@.new $@

# The scales its page has to choose from: the Scala scale archive's, some
# 5000 files (https://www.huygens-fokker.org/scala/, kept by Manuel Op de
# Coul). They are in this repository as one file, pianotool/scales.pack,
# which says in its second line whose they are, and every pianotool is
# built with that file inside. So a build fetches nothing. --scales names
# a directory of other scales at any time.
#
# `make scales` makes that file again, of the archive as it is now, and
# what changed is then for git to say and for whoever ran it to commit.
# The archive has no number to pin it by: it is a newer one now and then,
# at one address. So it is taken as what it is, text that is not trusted:
# tools/scales_pack.py unpacks it, to no disk, into the one file, and
# pianotool reads every scale as it reads one from anywhere.
SCALES_URL    := https://www.huygens-fokker.org/docs/scales.zip
SCALES_ZIP    := deps/scales.zip
SCALES_CREDIT := Scala scale archive © Manuel Op de Coul, huygens-fokker.org/scala
PT_SCALES     := pianotool/scales.pack

scales:
	@mkdir -p $(dir $(SCALES_ZIP))
	curl -fL --max-filesize 16777216 -o $(SCALES_ZIP).part $(SCALES_URL)
	@python3 -I tools/scales_pack.py - $(SCALES_ZIP).part
	@mv $(SCALES_ZIP).part $(SCALES_ZIP)
	@python3 -I tools/scales_pack.py $(PT_SCALES) $(SCALES_ZIP) '$(SCALES_CREDIT)'

$(PIANOTOOL): $(PT_INSIDE) $(PT_PATCHES) $(PT_SCALES) $(SOUND) tools/monitor.html \
              pianotool/page.html pianotool/sound.js pianotool/Cargo.toml \
              $(wildcard pianotool/src/*)
	@echo "  CARGO $@"
	@cd pianotool && cargo build --quiet --release --offline --target $(PT_TARGET) \
	    --target-dir ../$(B)/pianotool

pianotool: $(PIANOTOOL)
	@ls -l $(PIANOTOOL)

test-pianotool: $(PIANOTOOL) $(B)/host/hubsim
	@python3 tests/test_pianotool.py

test-dfu: $(PIANOTOOL)
	@python3 tests/test_dfu.py

test-page: $(PIANOTOOL) $(B)/host/hubsim
	@python3 tests/test_page.py

test-sound: $(SOUND) $(B)/host/synthsim
	@python3 tests/test_sound.py

# nothing that was built is thrown away for being a step on the way
.SECONDARY:

-include $(BOOT_OBJ:.o=.d) $(TILE_OBJ:.o=.d) $(HUB_OBJ:.o=.d)
