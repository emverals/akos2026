CC = gcc
CFLAGS = -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
all: server participant observer
server: server.c common.c common.h
	$(CC) $(CFLAGS) -o $@ server.c common.c
participant: participant.c common.c common.h
	$(CC) $(CFLAGS) -o $@ participant.c common.c
observer: observer.c common.c common.h
	$(CC) $(CFLAGS) -o $@ observer.c common.c
clean:
	rm -f server participant observer
.PHONY: all clean
