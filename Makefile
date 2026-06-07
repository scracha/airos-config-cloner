# Makefile for AirOS Config Cloner (MinGW-w64 / MSYS2)
#
# Prerequisites (MSYS2):
#   pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-libssh2 mingw-w64-x86_64-curl
#
# Build:
#   make
#   make clean

CC = gcc
CFLAGS = -O2 -Wall -Wextra -mwindows -DUNICODE_NOT_USED
LDFLAGS = -lssh2 -lcurl -lws2_32 -liphlpapi -lcrypt32 -lcomctl32

TARGET = airos_cloner.exe

SRCS = main.c gui.c ssh_ops.c credentials.c aircontrol2.c ping_check.c clone_logic.c
OBJS = $(SRCS:.c=.o)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c common.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	del /q *.o $(TARGET) 2>nul || rm -f *.o $(TARGET)

.PHONY: all clean
