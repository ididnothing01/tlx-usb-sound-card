# TLX USB sound card — CH32V203C8T6 phone-to-car audio bridge firmware
#   J1 = USBFS (PB6/PB7)  : vendor WCH stack  — phone side: UAC2 async speaker
#                           + feedback EP + HID media keys (j1_usbfs/uac2_sink.c)
#   J3 = USBD  (PA11/PA12): TinyUSB stm32_fsdev dcd — car side: iPod, iAP +
#                           UAC1 ISO IN (05AC:1297)
# Built with xpack riscv-none-elf-gcc 15.2.0, no MounRiver.
#
# Per-group include paths are deliberate:
#   - j1_usbfs has its own usb_desc.h/usb_desc.c; TinyUSB sources compile
#     against tusb/ (config + descriptors) and third_party/tinyusb/src
# TinyUSB @ 93d9eced4 vendored under third_party/tinyusb (pinned; has OPT_MCU_CH32V20X fsdev).
TARGET   := tlx_bridge
BUILD    := build
# SDK headers are vendored (see third_party/wch-sdk); override with SDK=/path/to/ch32v20x/EVT
SDK      ?= third_party/wch-sdk
TOOL     ?= $(WCH_GCC)
# TinyUSB @ 93d9eced4, vendored (src only)
TUSB     ?= third_party/tinyusb
CC       := $(TOOL)/bin/riscv-none-elf-gcc
SIZE     := $(TOOL)/bin/riscv-none-elf-size
OBJCP    := $(TOOL)/bin/riscv-none-elf-objcopy

ARCH     := -march=rv32imac_zicsr_zifencei -mabi=ilp32 -msmall-data-limit=8
# v5 diagnostic: NO SYSCLK define — SetSysClock() compiles empty, CPU runs reset-default
# 8 MHz HSI (same config as the vendor's known-good makefile-project default build)
# TONE_TEST=1 streams a synthetic 1000 Hz sine on J3 instead of ring audio.
# TONE_TEST=1 streams a synthetic 1000 Hz sine on J3 instead of ring audio
# (bring-up aid). Default 0: normal operation, audio flows phone -> ring -> car.
TONE_TEST ?= 0
# RING_SELFTEST=1 (with TONE_TEST=0) feeds the ring from the main loop so the
# ring path is exercised before J1 (M3) exists. See audio_source.c.
RING_SELFTEST ?= 0
# HID_ONLY=1 strips the J1 audio function: the phone sees a single HID
# interface (EP2 IN only) and the main loop forces one Play/Pause report
# every 5 s. Used to test the USBFS HID leg in isolation; J3 is unchanged.
HID_ONLY ?= 0
# NO_FB=1: composite audio build, but the EP1 isochronous feedback IN endpoint
# is never armed (bisect: is EP1 traffic the trigger for the EP2 wedge?).
# FORCE_HID=1: force a Play/Pause report onto EP2 every 5 s even with audio.
NO_FB ?= 0
FORCE_HID ?= 0
# FB_FREEZE=1: freeze the UAC2 feedback value at nominal (skip the bang-bang
# ring-level loop) — A/B test for the periodic ~0.17 s dropouts.
# FB_LOG=1: print ring level + feedback value every 100 ms to the UART.
# EP4_PARK=1: park EP4 (feedback IN) at NAK after each completion and re-arm
# it at the top of the EP3 OUT handler — workaround for the shared INT_ST/
# RX_LEN overwrite by the EP4 IN completion when the USBFS ISR is delayed
# (diag2). Default on since 2026-12-31: verified clean (0 zero runs in the
# 60 s arecord, e4t+dly==e3t, live bang-bang and HID toggle stress).
FB_FREEZE ?= 0
FB_LOG ?= 0
EP4_PARK ?= 1
DEFS     := -DCH32V20x_D6 -DTONE_TEST=$(TONE_TEST) -DRING_SELFTEST=$(RING_SELFTEST) -DHID_ONLY=$(HID_ONLY) -DNO_FB=$(NO_FB) -DFORCE_HID=$(FORCE_HID) -DFB_FREEZE=$(FB_FREEZE) -DFB_LOG=$(FB_LOG) -DEP4_PARK=$(EP4_PARK)
# -std=gnu11: EVT usb_type.h typedefs bool (gotcha #1, NOTES §4) — keep with the flags
COMMON   := $(ARCH) $(DEFS) -std=gnu11 -Wall -Os -fdata-sections -ffunction-sections \
            -MMD -MP   # note: no -MF; GCC derives <target>.d (a broken -MF once ate -Ivendor)

SDKINC   := -I$(SDK)/EXAM/SRC/Peripheral/inc
INC_V    := -Ivendor $(SDKINC)
# j1_usbfs/uac2_sink.c reads the ring and the J3 driver's streaming flag, so it
# needs tusb/ as well.
INC_J1   := -Ij1_usbfs -Itusb -Ivendor $(SDKINC)
# j3_iap/port_link.c hands car buttons to the J1 class layer.
INC_T    := -Itusb -Ij3_iap -Ij1_usbfs -I$(TUSB)/src -Ivendor $(SDKINC)
INC_G    := -Itusb -Ij3_iap -I$(TUSB)/src -Iglue -Ij1_usbfs -Ivendor $(SDKINC)

OBJECTS := \
	$(BUILD)/startup.o \
	$(BUILD)/main.o \
	$(BUILD)/system_ch32v20x.o \
	$(BUILD)/core_riscv.o \
	$(BUILD)/debug.o \
	$(BUILD)/ch32v20x_rcc.o \
	$(BUILD)/ch32v20x_gpio.o \
	$(BUILD)/ch32v20x_exti.o \
	$(BUILD)/ch32v20x_misc.o \
	$(BUILD)/ch32v20x_usart.o \
	$(BUILD)/usbfs_device.o \
	$(BUILD)/usb_desc_j1.o \
	$(BUILD)/uac2_sink.o \
	$(BUILD)/tusb.o \
	$(BUILD)/tusb_fifo.o \
	$(BUILD)/usbd.o \
	$(BUILD)/hid_device.o \
	$(BUILD)/dcd_stm32_fsdev.o \
	$(BUILD)/fsdev_common.o \
	$(BUILD)/descriptors.o \
	$(BUILD)/ch32_irq.o \
	$(BUILD)/audio_stream.o \
	$(BUILD)/audio_source.o \
	$(BUILD)/ring.o \
	$(BUILD)/hid_transport.o \
	$(BUILD)/iap_hid_frame.o \
	$(BUILD)/iap_dispatch.o \
	$(BUILD)/iap_lingo.o \
	$(BUILD)/iap_packet.o \
	$(BUILD)/lingo_audio.o \
	$(BUILD)/lingo_dispremote.o \
	$(BUILD)/lingo_extremote.o \
	$(BUILD)/lingo_general.o \
	$(BUILD)/playback_state.o \
	$(BUILD)/port_link.o

# --- assembly ---
$(BUILD)/startup.o: startup/startup_ch32v20x_D6.S Makefile | $(BUILD)
	$(CC) -x assembler-with-cpp -c $(ARCH) $(INC_V) $< -o $@

# --- glue ---
$(BUILD)/main.o: glue/main.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_G) $< -o $@

# --- vendor library ---
$(BUILD)/system_ch32v20x.o: vendor/system_ch32v20x.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@
$(BUILD)/core_riscv.o: vendor/core_riscv.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@
$(BUILD)/debug.o: vendor/debug.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@
$(BUILD)/ch32v20x_rcc.o: vendor/ch32v20x_rcc.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@
$(BUILD)/ch32v20x_gpio.o: vendor/ch32v20x_gpio.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@
$(BUILD)/ch32v20x_exti.o: vendor/ch32v20x_exti.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@
$(BUILD)/ch32v20x_misc.o: vendor/ch32v20x_misc.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@
$(BUILD)/ch32v20x_usart.o: vendor/ch32v20x_usart.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_V) $< -o $@

# --- J1: WCH USBFS device stack + UAC2/HID class layer (phone side) ---
$(BUILD)/usbfs_device.o: j1_usbfs/ch32v20x_usbfs_device.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_J1) $< -o $@
$(BUILD)/usb_desc_j1.o: j1_usbfs/usb_desc.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_J1) $< -o $@
$(BUILD)/uac2_sink.o: j1_usbfs/uac2_sink.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_J1) $< -o $@

# --- J3: TinyUSB (stm32_fsdev dcd, CH32V20X glue) ---
$(BUILD)/tusb.o: $(TUSB)/src/tusb.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/tusb_fifo.o: $(TUSB)/src/common/tusb_fifo.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/usbd.o: $(TUSB)/src/device/usbd.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/hid_device.o: $(TUSB)/src/class/hid/hid_device.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/dcd_stm32_fsdev.o: $(TUSB)/src/portable/st/stm32_fsdev/dcd_stm32_fsdev.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/fsdev_common.o: $(TUSB)/src/portable/st/stm32_fsdev/fsdev_common.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@

# --- J3 glue: descriptors + IRQ wiring + iAP transport ---
$(BUILD)/descriptors.o: tusb/descriptors.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/ch32_irq.o: tusb/ch32_irq.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/audio_stream.o: tusb/audio_stream.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/audio_source.o: tusb/audio_source.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/ring.o: tusb/ring.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/hid_transport.o: tusb/hid_transport.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@

# --- J3: iAP protocol stack (ported verbatim from board B) ---
$(BUILD)/iap_hid_frame.o: j3_iap/hid_frame.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/iap_dispatch.o: j3_iap/iap_dispatch.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/iap_lingo.o: j3_iap/iap_lingo.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/iap_packet.o: j3_iap/iap_packet.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/lingo_audio.o: j3_iap/lingo_audio.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/lingo_dispremote.o: j3_iap/lingo_dispremote.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/lingo_extremote.o: j3_iap/lingo_extremote.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/lingo_general.o: j3_iap/lingo_general.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/playback_state.o: j3_iap/playback_state.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@
$(BUILD)/port_link.o: j3_iap/port_link.c Makefile | $(BUILD)
	$(CC) -c $(COMMON) $(INC_T) $< -o $@

LDFLAGS := $(ARCH) -nostartfiles -Tld/ch32v203c8.ld \
           -Xlinker --gc-sections -Wl,-Map,$(BUILD)/$(TARGET).map \
           --specs=nano.specs -lc -lm -lnosys

all: $(BUILD)/$(TARGET).bin
	$(SIZE) $(BUILD)/$(TARGET).elf

$(BUILD)/$(TARGET).elf: $(OBJECTS) Makefile | $(BUILD)
	$(CC) $(OBJECTS) $(LDFLAGS) -o $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCP) -O binary -S $< $@

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

-include $(wildcard $(BUILD)/*.d)

.PHONY: all clean
