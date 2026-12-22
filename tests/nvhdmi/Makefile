# Host test of modules/nvhdmi: the module's own source on a fake card
# (registers, VBIOS, monitors on DDC, bit by bit). make -C tests/nvhdmi
CC ?= gcc
t: test.c ../../modules/nvhdmi/nvhdmi.c ../../modules/modes.h ../../modules/vmdlib.h ../../src/vmd.h
	$(CC) -m32 -O1 -g -Wall -Wno-unused-function -fno-builtin -fsanitize=undefined -fno-sanitize=shift -fno-sanitize-recover=all -DNVHDMI_TEST -I../../modules -o $@ test.c
	./$@ > test.log; tail -1 test.log; ! grep FAIL test.log
clean:
	rm -f t test.log
.PHONY: clean
