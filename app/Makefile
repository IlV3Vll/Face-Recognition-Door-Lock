CC        := aarch64-linux-gnu-gcc
TARGET    := integrated_doorlock

SRC_DIR   := src
INC_DIR   := include
BUILD_DIR := build

ORT_DIR   ?= $(CURDIR)/onnxruntime
ORT_INC   := $(ORT_DIR)/include
ORT_LIB   := $(ORT_DIR)/lib

SRCS      := $(SRC_DIR)/integrated_doorlock.c \
             $(SRC_DIR)/face_system.c \
             $(SRC_DIR)/det_yunet_ort.c \
             $(SRC_DIR)/rec_sface_ort.c \
             $(SRC_DIR)/ort_runner.c \
             $(SRC_DIR)/img_prep.c

OBJS      := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(SRCS))
DEPS      := $(OBJS:.o=.d)

CFLAGS    := -O2 -Wall -Wextra -MMD -MP -I$(INC_DIR) -I$(ORT_INC)
LDFLAGS   := -L$(ORT_LIB) -Wl,-rpath,'$$ORIGIN/onnxruntime/lib'
LDLIBS    := -lonnxruntime -lm -pthread

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR):
	mkdir -p $@

clean:
	rm -rf $(BUILD_DIR) $(TARGET)

-include $(DEPS)