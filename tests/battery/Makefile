# Host test of src/battery.c (VMPOWER): its own source and uACPI on a made-up
# laptop (laptop.dsl, needs iasl) with a pretend embedded controller (test.c).
#   make -C tests/battery
CC  ?= gcc
U   := ../../third_party/uacpi
F   := -m32 -g -O1 -fsanitize=undefined -fno-sanitize=alignment -DUACPI_REDUCED_HARDWARE -DUACPI_SIZED_FREES -I$(U)/include
all: t laptop0.aml laptop1.aml
	@r=0; for a in "laptop0.aml" "laptop1.aml" "laptop0.aml off" "laptop0.aml none" "laptop0.aml noec"; do \
	  echo "== $$a"; ./t $$a || { echo "== FAILED"; r=1; }; done; [ $$r = 0 ] && echo "all passed"; exit $$r
# its interrupt flag is the build PC's: left alone
battery_body.h: ../../src/battery.c
	sed -e '/#include "kernel.h"/d' -e 's/pushf; pop %0; cli/pushf; pop %0/' $< > $@
t: test.c battery_body.h $(wildcard $(U)/source/*.c)
	$(CC) $(F) -Wall -Wno-unused-parameter -Wno-unused-result -o $@ test.c $(wildcard $(U)/source/*.c)
laptop0.aml laptop1.aml: laptop%.aml: laptop.dsl
	sed 's/GLKV/$*/' $< > laptop$*.gen.dsl && iasl -p laptop$* laptop$*.gen.dsl > iasl.log || { cat iasl.log; exit 1; }
clean:
	rm -f t *.aml *.gen.dsl iasl.log battery_body.h
.PHONY: all clean
