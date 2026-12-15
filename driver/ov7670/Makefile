cc = $(CROSS_COMPILE)gcc
LD = $(CROSS_COMPILE)ld
KDIR := $(HOME)/linux
PWD := $(CURDIR)

obj-m := ov7670.o

all:
	make -C $(KDIR) M=$(PWD) modules

clean:
	make -C $(KDIR) M=$(PWD) clean
