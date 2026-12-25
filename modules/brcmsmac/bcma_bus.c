// SPDX-License-Identifier: GPL-2.0
/* Linux's bcma bus (drivers/bcma/main.c, "Licensed under the GNU/GPL"),
   without the kernel's device model: the cores found, the ones bcma itself
   drives started (ChipCommon, PCIe), and the wireless core handed to its
   driver. One bus. */
#include "bcma_private.h"

static struct bcma_driver *the_driver;
static struct bcma_bus *the_bus;

struct bcma_bus *lx_bus(void) { return the_bus; }

struct bcma_device *bcma_find_core_unit(struct bcma_bus *bus, u16 coreid, u8 unit)
{
	struct bcma_device *core;

	list_for_each_entry(core, &bus->cores, list) {
		if (core->id.id == coreid && core->core_unit == unit)
			return core;
	}
	return NULL;
}

bool bcma_wait_value(struct bcma_device *core, u16 reg, u32 mask, u32 value, int timeout)
{
	unsigned long deadline = jiffies + timeout;
	u32 val;

	do {
		val = bcma_read32(core, reg);
		if ((val & mask) == value)
			return true;
		cpu_relax();
		udelay(10);
	} while (!time_after_eq(jiffies, deadline));

	bcma_warn(core->bus, "Timeout waiting for register 0x%04X!\n", reg);
	return false;
}

void bcma_prepare_core(struct bcma_bus *bus, struct bcma_device *core)
{
	core->dev.parent = bus->dev;
	core->dma_dev = bus->dev;
	core->irq = bus->host_pci->irq;
}

void bcma_init_bus(struct bcma_bus *bus)
{
	bus->num = 0;
	INIT_LIST_HEAD(&bus->cores);
	bus->nr_cores = 0;
	bcma_detect_chip(bus);
}

void bcma_unregister_cores(struct bcma_bus *bus)
{
	struct bcma_device *core, *tmp;

	list_for_each_entry_safe(core, tmp, &bus->cores, list) {
		list_del(&core->list);
		kfree(core);
	}
}

/* (bcma_bus_register, the parts for a PCIe card) */
int bcma_bus_register(struct bcma_bus *bus)
{
	int err;
	struct bcma_device *core;

	err = bcma_bus_scan(bus);
	if (err) {
		bcma_err(bus, "Failed to scan: %d\n", err);
		return err;
	}

	core = bcma_find_core(bus, BCMA_CORE_CHIPCOMMON);
	if (!core) {
		bcma_err(bus, "no ChipCommon core\n");
		return -ENODEV;
	}
	bus->drv_cc.core = core;
	bcma_core_chipcommon_early_init(&bus->drv_cc);

	core = bcma_find_core(bus, BCMA_CORE_PCIE);
	if (core) {
		bus->drv_pci[0].core = core;
		bcma_core_pci_early_init(&bus->drv_pci[0]);
	}

	err = bcma_sprom_get(bus);
	if (err)
		bcma_err(bus, "Failed to get SPROM: %d\n", err);

	bcma_core_chipcommon_init(&bus->drv_cc);
	if (bus->drv_pci[0].core)
		bcma_core_pci_init(&bus->drv_pci[0]);

	the_bus = bus;
	return 0;
}

void bcma_bus_unregister(struct bcma_bus *bus)
{
	bcma_unregister_cores(bus);
	the_bus = NULL;
}

/* (the PCIe Gen 2 cores' part: none of the cards brcmsmac drives) */
void bcma_core_pcie2_init(struct bcma_drv_pcie2 *pcie2) {}
void bcma_core_pcie2_up(struct bcma_drv_pcie2 *pcie2) {}

/* bcma_bus_match and probe: the first core the driver takes */
int __bcma_driver_register(struct bcma_driver *drv, struct module *owner)
{
	const struct bcma_device_id *did;
	struct bcma_device *core;

	if (!the_bus)
		return -ENODEV;
	list_for_each_entry(core, &the_bus->cores, list) {
		const struct bcma_device_id *cid = &core->id;

		for (did = drv->id_table; did->manuf || did->id || did->rev; did++) {
			if ((did->manuf == cid->manuf || did->manuf == BCMA_ANY_MANUF) &&
			    (did->id == cid->id || did->id == BCMA_ANY_ID) &&
			    (did->rev == cid->rev || did->rev == BCMA_ANY_REV) &&
			    (did->class == cid->class || did->class == BCMA_ANY_CLASS)) {
				int err = drv->probe(core);

				if (!err)
					the_driver = drv;
				return err;
			}
		}
	}
	bcma_err(the_bus, "no wireless core this driver knows\n");
	return -ENODEV;
}

void bcma_driver_unregister(struct bcma_driver *drv)
{
	struct bcma_device *core;

	if (the_driver != drv || !the_bus)
		return;
	list_for_each_entry(core, &the_bus->cores, list) {
		if (core->id.id == BCMA_CORE_80211 && bcma_get_drvdata(core))
			drv->remove(core);
	}
	the_driver = NULL;
}
