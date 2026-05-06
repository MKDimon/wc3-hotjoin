# WC3 HotJoin DLL - Makefile for MinGW GCC
# Usage: make         (build hotjoin.dll + hotjoin.mix)
#        make clean   (remove build artifacts)

CC = gcc
CFLAGS = -m32 -O2 -Wall -Wextra -std=c11 -DWIN32_LEAN_AND_MEAN -D_CRT_SECURE_NO_WARNINGS
LDFLAGS = -m32 -shared -static-libgcc -lws2_32
SRCDIR = src
BUILDDIR = build

SOURCES = $(SRCDIR)/dllmain.c $(SRCDIR)/hotjoin.c $(SRCDIR)/natives.c $(SRCDIR)/network.c
OBJECTS = $(BUILDDIR)/dllmain.o $(BUILDDIR)/hotjoin.o $(BUILDDIR)/natives.o $(BUILDDIR)/network.o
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
