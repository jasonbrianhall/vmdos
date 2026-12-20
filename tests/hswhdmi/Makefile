# Host test of modules/hswhdmi: the module's own source on a fake register
# file, OpRegion/VBT and monitor (test.c). make -C tests/hswhdmi
CC ?= gcc
t: test.c ../../modules/hswhdmi/hswhdmi.c ../../modules/vmdlib.h ../../src/vmd.h
	$(CC) -m32 -O1 -Wall -Wno-unused-function -fno-builtin -DHSWHDMI_TEST -I../../modules -o $@ test.c
	./$@ > test.log && tail -1 test.log
clean:
	rm -f t test.log
.PHONY: clean
