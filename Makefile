CC     ?= cc
CFLAGS ?= -O2 -Wall -Wextra -std=c99

all: ren

ren: main.o regex.o
	$(CC) $(CFLAGS) -o $@ main.o regex.o

retest: test.o regex.o
	$(CC) $(CFLAGS) -o $@ test.o regex.o

main.o regex.o test.o: regex.h

test: retest
	./retest

clean:
	rm -f ren retest *.o

.PHONY: all test clean
