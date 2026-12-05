/** \file
 *
 *  \brief Dragon 64 support.
 *
 *  \copyright Copyright 2003-2025 Ciaran Anscomb
 *
 *  \licenseblock This file is part of XRoar, a Dragon/Tandy CoCo emulator.
 *
 *  XRoar is free software; you can redistribute it and/or modify it under the
 *  terms of the GNU General Public License as published by the Free Software
 *  Foundation, either version 3 of the License, or (at your option) any later
 *  version.
 *
 *  See COPYING.GPL for redistribution conditions.
 *
 *  \endlicenseblock
 *
 *  This file is included into dragon.c and provides the code specific to the
 *  Dragon 64.
 *
 *  This machine is basically the same as the Dragon 32, but includes 64K RAM
 *  by default, an extra BASIC ROM and an ACIA for serial comms.
 *
 *  The ACIA has a minimal emulation.  If XRoar is built with the virtual
 *  modem, the ACIA serial line connects to it: "ATD host:port" opens a TCP
 *  connection.  The ACIA IRQ output connects to the CPU IRQ line.
 */

#include "events.h"
#include "mos6551.h"
#include "vmodem.h"

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

struct machine_dragon64 {
	struct machine_dragon_common machine_dragon;

	struct rombank *ROM0;
	struct rombank *ROM1;

	// Points to either ROM0 (32K BASIC) or ROM1 (64K BASIC)
	struct rombank *rom;

	struct MOS6551 *ACIA;

#ifdef WANT_VMODEM
	// Virtual modem on the ACIA serial line
	struct vmodem *vmodem;
	struct event vmodem_event;
	_Bool vmodem_dtr;
#endif
};

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static void dragon64_config_complete(struct machine_config *);

static void dragon64_reset(struct machine *, _Bool hard);

static _Bool dragon64_read_byte(struct machine_dragon_common *, unsigned A);
static _Bool dragon64_write_byte(struct machine_dragon_common *, unsigned A);

static void dragon64_pia1b_data_postwrite(void *);

static void dragon64_acia_irq(void *, _Bool);
#ifdef WANT_VMODEM
static void dragon64_acia_tx(void *, uint8_t);
static void dragon64_vmodem_dcd(void *, _Bool);
static void dragon64_vmodem_event(void *);
#endif

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static struct part *dragon64_allocate(void);
static void dragon64_initialise(struct part *, void *options);
static _Bool dragon64_finish(struct part *);
static void dragon64_free(struct part *);

static const struct partdb_entry_funcs dragon64_funcs = {
	.allocate = dragon64_allocate,
	.initialise = dragon64_initialise,
	.finish = dragon64_finish,
	.free = dragon64_free,

	// Dragon 64 needs to be kept in Dragon common data for compatibility
	// with old snapshots.  That's fine: there's no extra state not covered
	// by sub-parts.
	.ser_struct_data = &dragon_ser_struct_data,

	.is_a = machine_is_a,
};

const struct machine_partdb_entry dragon64_part = { .partdb_entry = { .name = "dragon64", .description = "Dragon Data | Dragon 64", .funcs = &dragon64_funcs }, .config_complete = dragon64_config_complete, .is_working_config = dragon_is_working_config, .cart_arch = "dragon-cart" };

static struct part *dragon64_allocate(void) {
	struct machine_dragon64 *mdp = part_new(sizeof(*mdp));
	struct machine_dragon_common *md = &mdp->machine_dragon;
	struct machine *m = &md->public;
	struct part *p = &m->part;

	*mdp = (struct machine_dragon64){0};

	dragon_allocate_common(md);

	m->reset = dragon64_reset;

	md->read_byte = dragon64_read_byte;
	md->write_byte = dragon64_write_byte;

	return p;
}

static void dragon64_initialise(struct part *p, void *options) {
	assert(p != NULL);
	assert(options != NULL);
	struct machine_dragon64 *mdp = (struct machine_dragon64 *)p;
	struct machine_dragon_common *md = &mdp->machine_dragon;
	struct machine_config *mc = options;

	dragon64_config_complete(mc);

	md->is_dragon = 1;
	dragon_initialise_common(md, mc);

	// ACIA
	part_add_component(p, part_create("MOS6551", NULL), "ACIA");
}

static _Bool dragon64_finish(struct part *p) {
	assert(p != NULL);
	struct machine_dragon64 *mdp = (struct machine_dragon64 *)p;
	struct machine_dragon_common *md = &mdp->machine_dragon;
	struct machine *m = &md->public;
	struct machine_config *mc = m->config;
	assert(mc != NULL);

	// Find attached parts
	mdp->ACIA = (struct MOS6551 *)part_component_by_id_is_a(p, "ACIA", "MOS6551");

	// Check all required parts are attached
	if (!mdp->ACIA) {
		return 0;
	}

	md->is_dragon = 1;
	if (!dragon_finish_common(md))
		return 0;

	// ROMs
	mdp->ROM0 = rombank_new(8, 16384, 1);
	mdp->ROM1 = rombank_new(8, 16384, 1);

	// 32K mode Extended BASIC
	if (mc->extbas_rom) {
		sds tmp = romlist_find(mc->extbas_rom);
		if (tmp) {
			rombank_load_image(mdp->ROM0, 0, tmp, 0);
			sdsfree(tmp);
		}
	}

	// 64K mode Extended BASIC
	if (mc->altbas_rom) {
		sds tmp = romlist_find(mc->altbas_rom);
		if (tmp) {
			rombank_load_image(mdp->ROM1, 0, tmp, 0);
			sdsfree(tmp);
		}
	}

	// Report and check CRC (32K BASIC)
	rombank_report(mdp->ROM0, "dragon64", "32K BASIC");
	md->crc_combined = 0x84f68bf9;  // Dragon 64 32K mode BASIC
	md->has_combined = rombank_verify_crc(mdp->ROM0, "32K BASIC", -1, "@d64_1", xroar.cfg.force_crc_match, &md->crc_combined);

	// Report and check CRC (64K BASIC)
	rombank_report(mdp->ROM1, "dragon64", "64K BASIC");
	md->crc_altbas = 0x17893a42;  // Dragon 64 64K mode BASIC
	md->has_altbas = rombank_verify_crc(mdp->ROM1, "64K BASIC", -1, "@d64_2", xroar.cfg.force_crc_match, &md->crc_altbas);

	// Override PIA1 PB2 as ROMSEL
	md->PIA1->b.in_source |= (1<<2);  // pull-up
	md->PIA1->b.data_postwrite = DELEGATE_AS0(void, dragon64_pia1b_data_postwrite, mdp);

	// ROM selection from PIA
	mdp->rom = (PIA_VALUE_B(md->PIA1) & 0x04) ? mdp->ROM0 : mdp->ROM1;

	// VDG
	md->VDG->is_dragon64 = 1;
	md->VDG->is_dragon32 = 0;
	md->VDG->is_coco = 0;

	// ACIA IRQ output to CPU IRQ
	mdp->ACIA->signal_irq = DELEGATE_AS1(void, bool, dragon64_acia_irq, mdp);
	md->aux_irq = mdp->ACIA->IRQ;

#ifdef WANT_VMODEM
	// Virtual modem on the ACIA serial line.  The modem is always ready
	// (/DSR); /DCD follows the modem DCD output (see vmodem.c).
	mdp->vmodem = vmodem_new();
	vmodem_set_dcd_delegate(mdp->vmodem, DELEGATE_AS1(void, bool, dragon64_vmodem_dcd, mdp));
	mdp->ACIA->signal_tx = DELEGATE_AS1(void, uint8, dragon64_acia_tx, mdp);
	mdp->ACIA->status_reg &= ~(MOS6551_ST_DSR | MOS6551_ST_DCD);
	if (!vmodem_dcd(mdp->vmodem))
		mdp->ACIA->status_reg |= MOS6551_ST_DCD;
	mdp->vmodem_dtr = MOS6551_DTR(mdp->ACIA);
	event_init(&mdp->vmodem_event, MACHINE_EVENT_LIST, DELEGATE_AS0(void, dragon64_vmodem_event, mdp));
	event_queue_dt(&mdp->vmodem_event, EVENT_MS(1));
#endif

	return 1;
}

static void dragon64_free(struct part *p) {
	struct machine_dragon64 *mdp = (struct machine_dragon64 *)p;
#ifdef WANT_VMODEM
	if (mdp->vmodem) {
		event_dequeue(&mdp->vmodem_event);
		vmodem_free(mdp->vmodem);
		mdp->vmodem = NULL;
	}
#endif
	dragon_free_common(p);
	rombank_free(mdp->ROM1);
	rombank_free(mdp->ROM0);
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static void dragon64_config_complete(struct machine_config *mc) {
	// Default ROMs
	set_default_rom(mc->extbas_dfn, &mc->extbas_rom, "@dragon64");
	set_default_rom(mc->altbas_dfn, &mc->altbas_rom, "@dragon64_alt");

	// Validate requested total RAM
	if ((mc->ram < 16 || mc->ram > 64) && mc->ram != 512) {
		mc->ram = 64;
	} else if (mc->ram < 32) {
		mc->ram = 16;
	} else if (mc->ram < 64) {
		mc->ram = 32;
	} else if (mc->ram < 512) {
		mc->ram = 64;
	} else {
		mc->ram = 512;
	}

	// Pick RAM org based on requested total RAM if not specified
	if (mc->ram_org == ANY_AUTO) {
		if (mc->ram < 32) {
			mc->ram_org = RAM_ORG_16Kx1;
		} else if (mc->ram < 64) {
			mc->ram_org = RAM_ORG_32Kx1;
		} else if (mc->ram < 512) {
			mc->ram_org = RAM_ORG_64Kx1;
		} else {
			mc->ram_org = RAM_ORG(19, 19, 0);
		}
	}

	dragon_config_complete_common(mc);
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static void dragon64_reset(struct machine *m, _Bool hard) {
	struct machine_dragon64 *mdp = (struct machine_dragon64 *)m;
	dragon_reset(m, hard);
	mos6551_reset(mdp->ACIA);
#ifdef WANT_VMODEM
	if (hard) {
		vmodem_reset(mdp->vmodem);
	}
	mdp->vmodem_dtr = MOS6551_DTR(mdp->ACIA);
#endif
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static _Bool dragon64_read_byte(struct machine_dragon_common *md, unsigned A) {
	struct machine_dragon64 *mdp = (struct machine_dragon64 *)md;

	switch (md->SAM->S) {
	case 1:
	case 2:
		rombank_d8(mdp->rom, A, &md->CPU->D);
		return 1;

	case 4:
		if ((A & 4) != 0) {
			mos6551_access(mdp->ACIA, 1, A, &md->CPU->D);
			return 1;
		}
		break;

	default:
		break;
	}
	return 0;
}

static _Bool dragon64_write_byte(struct machine_dragon_common *md, unsigned A) {
	struct machine_dragon64 *mdp = (struct machine_dragon64 *)md;

	if (md->SAM->S & 4) switch (md->SAM->S) {
	case 1:
	case 2:
		rombank_d8(mdp->rom, A, &md->CPU->D);
		return 1;

	case 4:
		if ((A & 4) != 0) {
			mos6551_access(mdp->ACIA, 0, A, &md->CPU->D);
			return 1;
		}
		break;

	default:
		break;
	}
	return 0;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static void dragon64_pia1b_data_postwrite(void *sptr) {
	struct machine_dragon64 *mdp = sptr;
	struct machine_dragon_common *md = &mdp->machine_dragon;

	_Bool is_32k = PIA_VALUE_B(md->PIA1) & 0x04;
	if (is_32k) {
		mdp->rom = mdp->ROM0;
		keyboard_set_chord_mode(md->keyboard.interface, keyboard_chord_mode_dragon_32k_basic);
	} else {
		mdp->rom = mdp->ROM1;
		keyboard_set_chord_mode(md->keyboard.interface, keyboard_chord_mode_dragon_64k_basic);
	}
	pia1b_data_postwrite(sptr);
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// ACIA and virtual modem glue

static void dragon64_acia_irq(void *sptr, _Bool level) {
	struct machine_dragon64 *mdp = sptr;
	mdp->machine_dragon.aux_irq = level;
}

#ifdef WANT_VMODEM

static void dragon64_acia_tx(void *sptr, uint8_t b) {
	struct machine_dragon64 *mdp = sptr;
	vmodem_tx_byte(mdp->vmodem, b);
}

static void dragon64_vmodem_dcd(void *sptr, _Bool carrier) {
	struct machine_dragon64 *mdp = sptr;
	mos6551_set_dcd(mdp->ACIA, carrier);
}

// Runs once per character time at the selected baud rate.  Polls the network
// and moves one byte to the ACIA receiver, but only when the previous byte
// was read: this acts as flow control, so no data is lost.

static void dragon64_vmodem_event(void *sptr) {
	struct machine_dragon64 *mdp = sptr;
	struct MOS6551 *acia = mdp->ACIA;

	// Keep CPU IRQ input in step with the ACIA (e.g., after snapshot load)
	mdp->machine_dragon.aux_irq = acia->IRQ;

	_Bool dtr = MOS6551_DTR(acia);
	if (mdp->vmodem_dtr && !dtr) {
		vmodem_dtr_drop(mdp->vmodem);
	}
	mdp->vmodem_dtr = dtr;

	vmodem_poll(mdp->vmodem);

	if (dtr && !MOS6551_RDRF(acia)) {
		int b = vmodem_rx_byte(mdp->vmodem);
		if (b >= 0) {
			mos6551_receive_byte(acia, (uint8_t)b);
		}
	}

	// About 10 bits per character
	unsigned baud = mos6551_baud(acia);
	event_queue_dt(&mdp->vmodem_event, EVENT_TICK_RATE * 10 / baud);
}

#endif
