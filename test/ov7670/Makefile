CC := $(CROSS_COMPILE)gcc

CFLAGS =
LDFLAGS = -static

all: ov7670_test

ov7670_test: ov7670_test.o
	$(CC) $(LDFLAGS) -o ov7670_test ov7670_test.o

ov7670_test.o: ov7670_test.c
	$(CC) $(LDFLAGS) -o ov7670_test.o -c ov7670_test.c

clean:
	rm ov7670_test.o ov7670_test