CROSS_COMPILE ?= aarch64-linux-gnu-
CC := $(CROSS_COMPILE)gcc

CFLAGS = -Wall
LDFLAGS = -static

TARGET = test_button_matrix

all: $(TARGET)

$(TARGET): $(TARGET).o
	$(CC) $(LDFLAGS) -o $(TARGET) $(TARGET).o

$(TARGET).o: $(TARGET).c
	$(CC) $(CFLAGS) -o $(TARGET).o -c $(TARGET).c

clean:
	rm -f $(TARGET).o $(TARGET)