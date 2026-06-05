obj-m += so2_location.o

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean