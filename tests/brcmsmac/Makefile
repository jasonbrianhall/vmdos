# BRCMSMAC.VMD's code on a pretend BCM43225 (modules/brcmsim), with WIFISIM's
# access points: load, scan, join (open, WPA2, a wrong passphrase), data,
# a minute's watchdog and calibrations, radio off and on. Needs gcc-multilib
# and bcm43xx-0.fw, bcm43xx_hdr-0.fw (linux-firmware):
#   make -C tests/brcmsmac [FW=folder with them]
ROOT := ../..
FW   ?= $(ROOT)/dos/lib/firmware/brcm
B    := $(ROOT)/build/tests
all: $(B)/brcmsmac
	@set -e; for v in "6 5" "6 6" "6 6 epa" "6 7" "6 8" "6 11" "8 5" "8 5 epa" "8 7" "8 8" \
	  "6 6 nofw" "6 6 rfkill" "6 6 corrupt"; do \
	  $(B)/brcmsmac $(FW) $$v > $(B)/brcmsmac.log 2>&1 || { cat $(B)/brcmsmac.log; echo "$$v: FAILED"; exit 1; }; \
	  echo "$$v: `tail -1 $(B)/brcmsmac.log`"; done
$(B)/brcmsmac: test.c $(ROOT)/build/modules/BRCMSIM.VMD
	@mkdir -p $(B)
	objcopy -G vmd_module -G sim_errors -G sim_phyrev -G sim_radiorev -G sim_rfkill -G sim_corrupt -G sim_ipa -G sim_crash -G sim_tx -G sim_rx \
	  $(ROOT)/build/modules/BRCMSIM.VMD $(B)/brcmsim.o
	gcc -m32 -g -no-pie -w -o $@ test.c $(B)/brcmsim.o
$(ROOT)/build/modules/BRCMSIM.VMD: FORCE
	$(MAKE) -C $(ROOT) build/modules/BRCMSIM.VMD
FORCE:
.PHONY: all FORCE
