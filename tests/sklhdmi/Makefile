# Host test of modules/sklhdmi: the module's own source on a fake register
# file (test.c). make -C tests/sklhdmi
CC ?= gcc
t: test.c ../../modules/sklhdmi/sklhdmi.c ../../modules/modes.h ../../modules/vmdlib.h ../../src/vmd.h
	$(CC) -m32 -O1 -Wall -Wno-unused-function -fno-builtin -DSKLHDMI_TEST -I../../modules -o $@ test.c
	./$@ > test.log && tail -1 test.log
clean:
	rm -f t test.log
.PHONY: clean
