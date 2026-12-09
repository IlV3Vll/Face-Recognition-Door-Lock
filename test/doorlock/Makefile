CC := $(CROSS_COMPILE)gcc

CFLAGS  = -Wall -Wextra -O2 -pthread
LDFLAGS = -pthread
# 크로스 컴파일 후 보드에 라이브러리가 없을 때만 주석 해제
# LDFLAGS += -static

TARGET = doorlock

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(TARGET).o
	$(CC) $(LDFLAGS) -o $@ $<

$(TARGET).o: $(TARGET).c
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(TARGET).o $(TARGET)