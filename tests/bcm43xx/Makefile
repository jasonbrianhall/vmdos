# Host test of modules/bcm43xx: the driver's own source on the pretend chip
# of modules/bcm43sim (test.c). make -C tests/bcm43xx
# (the module is linked by itself first: its C library's names stay its own)
CC   ?= gcc
SRC  := $(addprefix ../../modules/bcm43xx/,bcm_chip.c bcm_msgbuf.c bcm_wifi.c bcm_wpa.c bcm_ident.c) \
        ../../modules/bcm43sim/bcm43sim.c ../../modules/vmdlib.c
KEEP := vmd_module vmd_firmware sim_proto sim_dma_idx sim_errors sim_ssb sim_mute sim_own_rsn sim_keys_pair sim_keys_group \
        sim_echoed sim_rekey sim_kick sha1 hmac_sha1 prf_sha1 wpa_pmk aes_encrypt aes_decrypt aes_unwrap bcm_nvram bcm_identify vmdlib_init sim_chip_reset
t: test.c $(SRC) ../../modules/bcm43xx/bcm.h ../../src/vmd.h Makefile
	for f in $(SRC); do $(CC) -m32 -O1 -g -Wall -Wextra -Wno-unused-parameter -ffreestanding -fno-builtin -fno-pic -fno-stack-protector \
	  -DBCM_SIM -c $$f -o m_$$(basename $$f .c).o || exit 1; done
	ld -m elf_i386 -r -o mod.o m_*.o $$($(CC) -m32 -print-libgcc-file-name)
	objcopy $(addprefix -G ,$(KEEP)) mod.o
	$(CC) -m32 -no-pie -O1 -g -Wall -o $@ test.c mod.o
	r=0; : > test.log; for v in "5 0" "5 2" "6 2" "6 4" "7 2"; do timeout 60 ./$@ $$v $(FW) >> test.log || r=1; tail -1 test.log; done; exit $$r
# FW=a real brcmfmac4350-pcie.bin (else a made-up one is loaded)
clean:
	rm -f t *.o test.log
.PHONY: clean
