# expr-link top-level Makefile
#
#   make test       host unit tests, differential fuzzing, lossy-link tests
#   make firmware   build both AVR images (needs avr-gcc + avr-libc)
#   make pico       build both Pico 2 W images (needs PICO_SDK_PATH and arm-none-eabi-gcc)
#   make hwtest     test two real boards that are plugged in and flashed
#   make capture    record the link with a logic analyser and decode it
#   make sim        build the two-board simavr harness (needs libsimavr)
#   make e2e        run the real firmware in simavr: clean and noisy links
#   make demo       interactive two-board session in the simulator
#   make demo-noisy the same over a lossy link
#   make soak       1M requests over a harsh simulated link (~5 s)
#   make all        host tests, AVR images and the simulator

BUILD    := build
CORE_SRC := core/expr.c core/numfmt.c core/crc16.c core/cobs.c core/proto.c core/link.c

HOST_CC     ?= cc
HOST_CFLAGS := -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
               -Wno-sign-conversion -Werror -O1 -g -ffp-contract=off -Icore -Itest
SANITIZE    ?= -fsanitize=address,undefined -fno-sanitize-recover=all
HOST_LIBS   := -lm

.PHONY: all test soak firmware pico hwtest capture sim e2e demo demo-noisy clean size

all: test firmware sim e2e

$(BUILD):
	mkdir -p $(BUILD)

# ---------------------------------------------------------------- host tests
HOST_BINS := $(BUILD)/test_expr $(BUILD)/test_proto $(BUILD)/test_link \
             $(BUILD)/test_screen $(BUILD)/fuzz_diff $(BUILD)/exprcli

$(BUILD)/test_expr: test/test_expr.c $(CORE_SRC) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) $(SANITIZE) -o $@ $^ $(HOST_LIBS)

$(BUILD)/test_proto: test/test_proto.c $(CORE_SRC) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) $(SANITIZE) -o $@ $^ $(HOST_LIBS)

$(BUILD)/test_link: test/test_link.c $(CORE_SRC) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) $(SANITIZE) -o $@ $^ $(HOST_LIBS)

$(BUILD)/test_screen: test/test_screen.c firmware/screen.c firmware/screen.h firmware/font5x7.h $(CORE_SRC) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) $(SANITIZE) -Ifirmware -o $@ test/test_screen.c firmware/screen.c $(CORE_SRC) $(HOST_LIBS)

$(BUILD)/fuzz_diff: test/fuzz_diff.c test/ref_eval.c $(CORE_SRC) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) $(SANITIZE) -o $@ $^ $(HOST_LIBS)

$(BUILD)/exprcli: tools/exprcli.c $(CORE_SRC) | $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $^ $(HOST_LIBS)

test: $(HOST_BINS)
	$(BUILD)/test_expr
	$(BUILD)/test_proto
	$(BUILD)/test_link
	$(BUILD)/test_screen
	$(BUILD)/fuzz_diff 200000
	python3 test/oracle.py $(BUILD)/exprcli 20000
	python3 test/test_linkcap.py $(BUILD)/exprcli

# 1,000,000 requests over a harsh simulated link, counting wrong answers
soak: | $(BUILD)
	$(HOST_CC) -std=c11 -D_DEFAULT_SOURCE -O2 -ffp-contract=off -Icore -Itest \
	    -o $(BUILD)/test_link_fast test/test_link.c $(CORE_SRC) $(HOST_LIBS)
	$(BUILD)/test_link_fast --soak 1000000

# ---------------------------------------------------------------- firmware
firmware:
	$(MAKE) -C firmware

size: firmware
	$(MAKE) -C firmware size

# ---------------------------------------------------------------- Pico 2 W
pico:
	cmake -S firmware/pico -B $(BUILD)/pico -DCMAKE_BUILD_TYPE=Release
	cmake --build $(BUILD)/pico -j4

hwtest: $(BUILD)/exprcli
	python3 tools/hwtest.py --cli $(BUILD)/exprcli --log $(BUILD)/hwtest.log

# make capture EXPR="1/3" for another expression
EXPR ?= -sqrt(2+4.25*8)
capture: | $(BUILD)
	python3 tools/linkcap.py --expr="$(EXPR)" --out $(BUILD)/link.sr

# ---------------------------------------------------------------- simulator
SIM_CFLAGS := -std=gnu11 -Wall -Wextra -Werror -O2 $(shell pkg-config --cflags simavr 2>/dev/null)
SIM_LIBS   := $(shell pkg-config --libs simavr 2>/dev/null || echo -lsimavr) -lelf -lm

$(BUILD)/twin_sim: sim/twin_sim.c | $(BUILD)
	$(HOST_CC) $(SIM_CFLAGS) -o $@ $< $(SIM_LIBS)

sim: $(BUILD)/twin_sim

e2e: firmware sim $(BUILD)/exprcli
	python3 sim/e2e.py --sim $(BUILD)/twin_sim --fw firmware/build --cli $(BUILD)/exprcli

demo: firmware sim
	$(BUILD)/twin_sim --a firmware/build/commander.elf --b firmware/build/evaluator.elf --realtime

# same, with a link that flips ~1 bit in 1000 and loses 0.5% of bytes
demo-noisy: firmware sim
	$(BUILD)/twin_sim --a firmware/build/commander.elf --b firmware/build/evaluator.elf --realtime \
	    --ber 1e-3 --drop 0.005

clean:
	rm -rf $(BUILD)
	$(MAKE) -C firmware clean
