# Host test of modules/radhdmi: the module's own source on a fake card
# (registers, monitors on DDC, bit by bit). make -C tests/radhdmi
CC ?= gcc
t: test.c refs.h refs_dce.h ../../modules/radhdmi/radhdmi.c ../../modules/vmdlib.h ../../src/vmd.h
	$(CC) -m32 -O1 -g -Wall -Wno-unused-function -fno-builtin -fsanitize=undefined -fno-sanitize=shift -fno-sanitize-recover=all -DRADHDMI_TEST -I../../modules -o $@ test.c
	./$@ > test.log; tail -1 test.log; ! grep FAIL test.log
clean:
	rm -f t test.log
.PHONY: clean
