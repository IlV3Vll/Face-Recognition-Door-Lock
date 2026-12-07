ARCH := arm64
CROSS_COMPILE := aarch64-linux-gnu-
KDIR := /home/gyu/linux
PWD := $(CURDIR)

obj-m := button_matrix.o

all:
	make -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

clean:
	make -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean