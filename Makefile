# WC3 HotJoin DLL - Makefile for MinGW GCC
# Usage: make         (build hotjoin.dll + hotjoin.mix)
#        make clean   (remove build artifacts)

CC = gcc
CFLAGS = -m32 -O2 -Wall -Wextra -std=c11 -DWIN32_LEAN_AND_MEAN -D_CRT_SECURE_NO_WARNINGS
LDFLAGS = -m32 -shared -static-libgcc -lws2_32 -ladvapi32
SRCDIR = src
BUILDDIR = build

SOURCES = $(SRCDIR)/dllmain.c $(SRCDIR)/hotjoin.c $(SRCDIR)/natives.c $(SRCDIR)/network.c $(SRCDIR)/storm.c $(SRCDIR)/packets.c $(SRCDIR)/inject.c $(SRCDIR)/broadcast.c $(SRCDIR)/lobby_sim.c $(SRCDIR)/native_hook.c $(SRCDIR)/udp_inject.c $(SRCDIR)/udp_sniff.c $(SRCDIR)/storm_hook.c $(SRCDIR)/tcp_sniff.c $(SRCDIR)/game_net.c $(SRCDIR)/diagnostics.c
OBJECTS = $(BUILDDIR)/dllmain.o $(BUILDDIR)/hotjoin.o $(BUILDDIR)/natives.o $(BUILDDIR)/network.o $(BUILDDIR)/storm.o $(BUILDDIR)/packets.o $(BUILDDIR)/inject.o $(BUILDDIR)/broadcast.o $(BUILDDIR)/lobby_sim.o $(BUILDDIR)/native_hook.o $(BUILDDIR)/udp_inject.o $(BUILDDIR)/udp_sniff.o $(BUILDDIR)/storm_hook.o $(BUILDDIR)/tcp_sniff.o $(BUILDDIR)/game_net.o $(BUILDDIR)/diagnostics.o
TARGET = $(BUILDDIR)/hotjoin.dll
MIX_TARGET = $(BUILDDIR)/hotjoin.mix

all: $(BUILDDIR) $(TARGET) $(MIX_TARGET)

$(BUILDDIR):
	mkdir -p $(BUILDDIR)

$(BUILDDIR)/%.o: $(SRCDIR)/%.c
	$(CC) $(CFLAGS) -I$(SRCDIR) -c $< -o $@

$(TARGET): $(OBJECTS)
	$(CC) $(OBJECTS) $(LDFLAGS) -o $(TARGET) -Wl,--out-implib,$(BUILDDIR)/libhotjoin.a

$(MIX_TARGET): $(TARGET)
	cp $(TARGET) $(MIX_TARGET)

clean:
	rm -rf $(BUILDDIR)

.PHONY: all clean
