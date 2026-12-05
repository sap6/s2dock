# Builds the s2dock system module with devkitA64 and libnx, and lays it out
# as it goes on the SD card:
#
#   out/atmosphere/contents/4200005332444F43/{exefs.nsp,toolbox.json,flags/boot2.flag}
#
# Run it through tools/build-sysmodule.sh, which uses the devkitpro/devkita64
# container, or directly where DEVKITPRO is set.
# APP_JSON has to be set before the include: its %.npdm rule reads it.
APP_JSON := s2dock.json
include $(DEVKITPRO)/libnx/switch_rules

TID      := 4200005332444F43
ARCH     := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CFLAGS   := -std=gnu11 -O2 -fvect-cost-model=cheap -fno-asynchronous-unwind-tables -fno-unwind-tables \
            -frandom-seed=s2dock -g -Wall -Wextra -Wshadow -Wundef -Werror -ffunction-sections -fdata-sections -flto \
            $(ARCH) -D__SWITCH__ -I../resolver -isystem $(LIBNX)/include
LDFLAGS  := -specs=$(LIBNX)/switch.specs -O2 -fvect-cost-model=cheap -fno-asynchronous-unwind-tables -fno-unwind-tables \
            -frandom-seed=s2dock -flto -g $(ARCH) -Wl,--gc-sections
SOURCES  := main.c ../resolver/resolve.c
CONTENTS := out/atmosphere/contents/$(TID)

all: build/s2dock.nsp toolbox.json
	@rm -rf out
	@mkdir -p $(CONTENTS)/flags
	@touch $(CONTENTS)/flags/boot2.flag
	@cp toolbox.json $(CONTENTS)/
	@cp build/s2dock.nsp $(CONTENTS)/exefs.nsp
	@echo built ... $(CONTENTS)

build:
	@mkdir -p build

# switch_rules' %.npdm rule writes into build/ too, so both wait for it.
build/s2dock.elf build/s2dock.npdm: | build

build/s2dock.elf: $(SOURCES) ../resolver/resolve.h
	$(CC) $(CFLAGS) $(LDFLAGS) $(SOURCES) -L$(LIBNX)/lib -lnx -o $@

# switch_rules' %.nsp packs a folder named exefs in the working directory.
build/s2dock.nsp: build/s2dock.nso build/s2dock.npdm
	@rm -rf build/exefs && mkdir -p build/exefs
	@cp build/s2dock.nso build/exefs/main
	@cp build/s2dock.npdm build/exefs/main.npdm
	@build_pfs0 build/exefs $@

clean:
	@rm -rf build out

.PHONY: all clean
