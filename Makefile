# Built inside the official devkitPPC image (see build.sh).
ifeq ($(strip $(DEVKITPPC)),)
$(error "Set DEVKITPPC (use ./build.sh, which runs the devkitpro/devkitppc Docker image)")
endif
include $(DEVKITPPC)/wii_rules

TARGET   := boot
BUILD    := build
SOURCES  := source

CFLAGS   = -O2 -Wall $(MACHDEP) $(INCLUDE)
# Redirect the Bluetooth search from LIAC to GIAC (see source/main.c).
LDFLAGS  = $(MACHDEP) -Wl,-Map,$(notdir $@).map -Wl,--wrap=hci_inquiry
LIBS     := -lwiiuse -lbte -logc -lm
LIBDIRS  := $(PORTLIBS) $(LIBOGC_LIB)/..

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT   := $(CURDIR)/$(TARGET)
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)
CFILES          := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
export LD       := $(CC)
export OFILES   := $(CFILES:.c=.o)
export INCLUDE  := -I$(LIBOGC_INC) $(foreach dir,$(PORTLIBS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS := -L$(LIBOGC_LIB) $(foreach dir,$(PORTLIBS),-L$(dir)/lib)

.PHONY: $(BUILD) clean
$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@rm -rf $(BUILD) $(OUTPUT).elf $(OUTPUT).dol
else
DEPENDS := $(OFILES:.o=.d)
$(OUTPUT).dol: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)
-include $(DEPENDS)
endif
