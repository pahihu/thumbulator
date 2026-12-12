# Use Cosmopolitan when installed. Native builds enable Fenster by default.
ifeq ($(origin CC),default)
ifneq ($(OS),Windows_NT)
ifneq ($(shell command -v cosmocc 2>/dev/null),)
CC = cosmocc
endif
endif
endif

OPTFLAGS ?= -O3 -fomit-frame-pointer
CFLAGS ?= $(OPTFLAGS) -Wall
TARGET := thumbulator
HOST_FLAGS :=
HOST_LIBS :=

ifneq ($(filter cosmocc cosmocc.exe,$(notdir $(firstword $(CC)))),)
GUI ?= 0
else
GUI ?= 1
endif

MACHINE := $(shell $(CC) -dumpmachine 2>/dev/null)
ifneq ($(or $(findstring mingw,$(MACHINE)),$(findstring windows,$(MACHINE))),)
TARGET := thumbulator.exe
HOST_LIBS += -lws2_32
ifeq ($(GUI),1)
HOST_LIBS += -lgdi32 -luser32
endif
else
HOST_FLAGS += -pthread
ifeq ($(GUI),1)
ifeq ($(shell uname -s),Darwin)
HOST_LIBS += -framework AppKit -framework Foundation -framework CoreGraphics -lobjc
else
HOST_LIBS += -lX11
endif
endif
endif

$(TARGET): thumbulator.c $(if $(filter 1,$(GUI)),fenster.h)
	$(CC) $(CPPFLAGS) -DHAVE_FENSTER=$(GUI) $(CFLAGS) $(HOST_FLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS) $(HOST_LIBS)

.PHONY: clean
clean:
	rm -f thumbulator thumbulator.exe thumbulator.o output.vcd
