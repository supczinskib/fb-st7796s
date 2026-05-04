obj-m := fb_st7796s.o

CFLAGS_fb_st7796s.o += -O2
CFLAGS_fb_st7796s.o += -fomit-frame-pointer

KDIR ?= /root/luckfox-pico/sysdrv/source/kernel
O ?= /root/luckfox-pico/sysdrv/source/objs_kernel
PWD := $(shell pwd)

all:
	$(MAKE) -C $(KDIR) O=$(O) M=$(PWD) ARCH=arm CROSS_COMPILE=arm-rockchip830-linux-uclibcgnueabihf- modules

clean:
	$(MAKE) -C $(KDIR) O=$(O) M=$(PWD) clean

strip:
	arm-rockchip830-linux-uclibcgnueabihf-strip --strip-debug fb_st7796s.ko
