CC ?= gcc
CFLAGS ?= -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -pthread -Ilibs

.PHONY: all clean

all: server client

server: source/server.c source/markdown.c libs/markdown.h libs/document.h
	$(CC) $(CFLAGS) source/server.c source/markdown.c -o $@

client: source/client.c source/markdown.c libs/markdown.h libs/document.h
	$(CC) $(CFLAGS) source/client.c source/markdown.c -o $@

clean:
	rm -f server client *.o doc.md FIFO_C2S_* FIFO_S2C_*
