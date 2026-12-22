# Host test of modules/snbhdmi: the module's own source on a fake register
# file (test.c). make -C tests/snbhdmi
CC ?= gcc
t: test.c ../../modules/snbhdmi/snbhdmi.c ../../modules/modes.h ../../modules/vmdlib.h ../../src/vmd.h
	$(CC) -m32 -O1 -Wall -Wno-unused-function -fno-builtin -DSNBHDMI_TEST -I../../modules -o $@ test.c
	./$@ > test.log && tail -1 test.log
clean:
	rm -f t test.log
.PHONY: clean
