# Firmware for two ATmega2560 boards (Arduino Mega 2560).
#
#   make                      build build/commander.{elf,hex} and build/evaluator.{elf,hex}
#   make size                 flash / RAM usage per image
#   make flash-a PORT=/dev/ttyACM0    program board A (commander) via its bootloader
#   make flash-b PORT=/dev/ttyACM1    program board B (evaluator)

MCU     ?= atmega2560
F_CPU   ?= 16000000UL
PORT    ?= /dev/ttyACM0

CC      := avr-gcc
OBJCOPY := avr-objcopy
SIZE    := avr-size

BUILD   := build
CORE    := ../core
CFLAGS  := -mmcu=$(MCU) -DF_CPU=$(F_CPU) -Os -g -std=gnu11 \
           -Wall -Wextra -Wshadow -Werror \
           -ffunction-sections -fdata-sections -fshort-enums \
           -I$(CORE) -I.
LDFLAGS := -mmcu=$(MCU) -Wl,--gc-sections

COMMON  := board.c uart.c clock.c console.c link_port.c \
           $(CORE)/expr.c $(CORE)/numfmt.c $(CORE)/crc16.c $(CORE)/cobs.c \
           $(CORE)/proto.c $(CORE)/link.c
HEADERS := $(wildcard *.h) $(wildcard $(CORE)/*.h)

.PHONY: all size flash-a flash-b clean

all: $(BUILD)/commander.elf $(BUILD)/evaluator.elf $(BUILD)/commander.hex $(BUILD)/evaluator.hex

.SECONDARY:

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.elf: %_main.c $(COMMON) $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-Map=$(BUILD)/$*.map -o $@ $< $(COMMON) -lm

$(BUILD)/%.hex: $(BUILD)/%.elf
	$(OBJCOPY) -O ihex -R .eeprom $< $@

size: all
	@for f in commander evaluator; do echo "== $$f"; $(SIZE) -C --mcu=$(MCU) $(BUILD)/$$f.elf | grep -E "Program|Data"; done

flash-a: $(BUILD)/commander.hex
	avrdude -p m2560 -c wiring -P $(PORT) -b 115200 -D -U flash:w:$<:i

flash-b: $(BUILD)/evaluator.hex
	avrdude -p m2560 -c wiring -P $(PORT) -b 115200 -D -U flash:w:$<:i

clean:
	rm -rf $(BUILD)
