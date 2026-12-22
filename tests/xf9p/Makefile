# Host test of src/xf9p.c (exFAT): random work on an image checked against a
# model, by fsck.exfat (exfatprogs) and by The Sleuth Kit's reader.
# make -C tests/xf9p
.PHONY: test
test: t
	sh run.sh
t: test.c ../../src/xf9p.c
	grep -v "include .kernel.h" ../../src/xf9p.c > xf9p_body.h
	gcc -m32 -O1 -g -Wall -Wno-unused-function -Wno-misleading-indentation -Wno-unused-result -fsanitize=undefined,address -fno-sanitize=alignment -fno-sanitize-recover=undefined -o $@ test.c
clean:
	rm -f t xf9p_body.h *.img *.out
.PHONY: clean
