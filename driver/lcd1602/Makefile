CC = $(CROSS_COMPILE)gcc
LD = $(CROSS_COMPILE)ld
KDIR = /home/jyw/linux
PWD = $(CURDIR)

obj-m = lcd1602.o

all:
	make -C $(KDIR) M=$(PWD) modules

clean: 
	make -C $(KDIR) M=$(PWD) clean