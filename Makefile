CC = gcc
CFLAGS = -Wall -D_FILE_OFFSET_BITS=64 $(shell pkg-config --cflags fuse)
LIBS = $(shell pkg-config --libs fuse)

all: mini_unionfs

mini_unionfs: mini_unionfs.c
	$(CC) $(CFLAGS) -o mini_unionfs mini_unionfs.c $(LIBS)

clean:
	rm -f mini_unionfs
