# Builds the runtime into build/NAME/NAME.nro. The program it starts is named in args.txt on the SD card.
#
#   make NAME=hello
#
#   ROOT      folder on the SD card that is "/" for the guest (sdmc:/NAME)
#   APP       C files of your own with lx_app_init() and lx_app_env[], see src/lx.h
#   DEFINES, EXTRA_LDFLAGS, TITLE, AUTHOR, VERSION, ICON

#   ROMFS     folder with files to bring along: they appear over those on the card, and nx/args.txt is read first
#   NVK       folder with libvulkan.a (Mesa NVK): adds src/vk, Vulkan for the guest

.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error Set DEVKITPRO, for example: export DEVKITPRO=/opt/devkitpro)
endif
include $(DEVKITPRO)/libnx/switch_rules

NAME        ?= app
ROOT        ?= sdmc:/$(NAME)
ICON        ?= $(LIBNX)/default_icon.jpg
APP_TITLE   := $(or $(TITLE),$(NAME))
APP_AUTHOR  := $(or $(AUTHOR),lxnx)
APP_VERSION := $(or $(VERSION),1.0.0)
O           := build/$(NAME)

SRC   := $(wildcard src/*.c) src/lx_svc.S $(APP) $(if $(NVK),$(wildcard src/vk/*.c))
OBJ   := $(addprefix $(O)/,$(addsuffix .o,$(basename $(notdir $(SRC)))))
VPATH := $(sort $(dir $(SRC)))

# -mtp=soft: tpidr_el0 belongs to the guest's libc, libnx keeps its own thread pointer elsewhere
ARCH    := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CFLAGS  := -g -O2 -Wall -Wno-unused-function -ffunction-sections -fno-strict-aliasing $(ARCH) -D__SWITCH__ -DLX_ROOT='"$(ROOT)"' \
           -Isrc -I$(PORTLIBS)/include -I$(LIBNX)/include $(DEFINES)
LDFLAGS := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,--wrap=fatalThrow,--wrap=diagAbortWithResult \
           -Wl,-Map,$(O)/$(NAME).map $(EXTRA_LDFLAGS)
ifneq ($(NVK),)
CFLAGS  += -I../ref/mesa-switch/include
WRAP    := nvAddressSpaceCreate nvAddressSpaceAllocFixed nvAddressSpaceFree nvioctlChannel_SubmitGpfifo nvioctlChannel_KickoffPb nvFenceWait nwindowQueueBuffer
LDFLAGS += -L$(NVK) $(WRAP:%=-Wl,--wrap=%)
LIBS    := -lvulkan $(if $(wildcard $(NVK)/libexpat.a),-lexpat -lzstd) -lz
endif
LIBS    += -lnx -lm

.PHONY: all clean
all: $(O)/$(NAME).nro

$(O)/$(NAME).nro: $(O)/$(NAME).elf $(O)/$(NAME).nacp
	elf2nro $< $@ --icon=$(ICON) --nacp=$(O)/$(NAME).nacp $(if $(ROMFS),--romfsdir=$(ROMFS))
	@echo built $@

$(O)/$(NAME).elf: $(OBJ)
	$(CXX) $(LDFLAGS) $^ -L$(PORTLIBS)/lib -L$(LIBNX)/lib $(LIBS) -o $@

$(OBJ): Makefile src/lx.h src/lx_names.h src/lx_thread.h src/lx_tarfs.h | $(O)
$(O)/%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@
$(O)/%.o: %.S
	$(CC) -g $(ARCH) -c $< -o $@
$(O):
	mkdir -p $@

clean:
	rm -rf $(O)
