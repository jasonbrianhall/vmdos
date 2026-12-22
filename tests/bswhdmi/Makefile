# Host test of modules/bswhdmi: the module's own source on a fake register
# file, sideband, OpRegion/VBT and monitor (test.c), and against what Linux's own
# functions write (refs.h). make -C tests/bswhdmi
CC ?= gcc
t: test.c refs.h ../../modules/bswhdmi/bswhdmi.c ../../modules/vmdlib.h ../../src/vmd.h
	$(CC) -m32 -O1 -Wall -Wno-unused-function -fno-builtin -DBSWHDMI_TEST -I../../modules -o $@ test.c
	./$@ > test.log && tail -1 test.log
clean:
	rm -f t test.log
.PHONY: clean
