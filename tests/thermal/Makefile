# Host test of src/thermal.c (VMTEMP): its own source on made-up CPUs (test.c).
#   make -C tests/thermal
CC ?= gcc
all: t
	./t
thermal_body.h: ../../src/thermal.c
	sed -e '/#include "kernel.h"/d' -e 's/pushf; pop %0; cli/pushf; pop %0/' $< > $@
t: test.c thermal_body.h
	$(CC) -m32 -g -O1 -Wall -Wno-unused-parameter -fsanitize=undefined -o $@ test.c
clean:
	rm -f t thermal_body.h
.PHONY: all clean
