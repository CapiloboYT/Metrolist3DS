ifeq ($(strip $(DEVKITARM)),)
$(error Define DEVKITARM y DEVKITPRO para compilar)
endif

TOPDIR ?= $(CURDIR)
TARGET := MetroList-3DS
APP_TITLE := MetroList 3DS
APP_DESCRIPTION := Reproductor WAV local y HTTPS
APP_AUTHOR := MetroList 3DS
include $(DEVKITARM)/3ds_rules

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
PORTLIBS := $(DEVKITPRO)/portlibs/3ds
CFLAGS := -O2 -Wall -Wextra -std=gnu11 -mword-relocations -ffunction-sections $(ARCH) \
          -D__3DS__ -I$(CTRULIB)/include -I$(PORTLIBS)/include
LDFLAGS := -specs=3dsx.specs $(ARCH) -Wl,--gc-sections \
           -L$(CTRULIB)/lib -L$(PORTLIBS)/lib
LIBS := -lcitro2d -lcitro3d -lmpg123 -lvorbisidec -logg -lturbojpeg -ljansson \
        -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lctru -lm
CXITOOL ?= cxitool
MAKEROM ?= makerom
TITLE_ID ?= 000400000F4D4C00

ifeq ($(CURDIR),$(TOPDIR))
export TOPDIR
export OUTPUT := $(CURDIR)/$(TARGET)
export VPATH := $(CURDIR)/source
export DEPSDIR := $(CURDIR)/build
export LD := $(CC)

.PHONY: all clean cia
all:
	@mkdir -p build
	@$(MAKE) --no-print-directory -C build -f $(TOPDIR)/Makefile

cia: all
	$(CXITOOL) -t $(TITLE_ID) -n MList3DS -s $(TARGET).smdh $(TARGET).3dsx build/$(TARGET).cxi
	$(MAKEROM) -f cia -o $(TARGET).cia -target t -i build/$(TARGET).cxi:0:0 -ignoresign

clean:
	rm -rf build $(TARGET).elf $(TARGET).3dsx $(TARGET).smdh $(TARGET).cia
else
OFILES := main.o wav.o
APP_ICON := $(CTRULIB)/default_icon.png
_3DSXFLAGS += --smdh=$(OUTPUT).smdh

$(OUTPUT).3dsx: $(OUTPUT).elf $(OUTPUT).smdh
$(OUTPUT).elf: $(OFILES)

-include $(OFILES:.o=.d)
endif
