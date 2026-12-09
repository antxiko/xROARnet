/** \file
 *
 *  \brief MOS 6551 Asynchronous Communication Interface Adapter.
 *
 *  \copyright Copyright 2024 Ciaran Anscomb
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
 */

// Minimal functional ACIA.  See mos6551.h.

#include "top-config.h"

#include <stdlib.h>
#include <string.h>

#include "array.h"
#include "delegate.h"

#include "logging.h"
#include "mos6551.h"
#include "part.h"
#include "serialise.h"

static const struct ser_struct ser_struct_mos6551[] = {
	SER_ID_STRUCT_ELEM(1, struct MOS6551, status_reg),
	SER_ID_STRUCT_ELEM(2, struct MOS6551, command_reg),
	SER_ID_STRUCT_ELEM(3, struct MOS6551, control_reg),
	SER_ID_STRUCT_ELEM(4, struct MOS6551, rx_data),
	SER_ID_STRUCT_ELEM(5, struct MOS6551, IRQ),
};

static const struct ser_struct_data mos6551_ser_struct_data = {
	.elems = ser_struct_mos6551,
	.num_elems = ARRAY_N_ELEMENTS(ser_struct_mos6551),
};

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// MOS6551 ACIA part creation

static struct part *mos6551_allocate(void);
static bool mos6551_finish(struct part *p);

static const struct partdb_entry_funcs mos6551_funcs = {
	.allocate = mos6551_allocate,
	.finish = mos6551_finish,

	.ser_struct_data = &mos6551_ser_struct_data,
};

const struct partdb_entry mos6551_part = { .name = "MOS6551", .description = "MOS Technology | 6551 ACIA", .funcs = &mos6551_funcs };

static struct part *mos6551_allocate(void) {
	struct MOS6551 *acia = part_new(sizeof(*acia));
	struct part *p = &acia->part;

	*acia = (struct MOS6551){0};

	acia->status_reg = MOS6551_ST_TDRE;
	acia->signal_tx = DELEGATE_DEFAULT1(void, uint8);
	acia->signal_irq = DELEGATE_DEFAULT1(void, bool);

	return p;
}

static bool mos6551_finish(struct part *p) {
	struct MOS6551 *acia = (struct MOS6551 *)p;

	// No-op
	(void)acia;

	return 1;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// Interrupt sources:
//
// - Receiver and /DCD, /DSR changes latch the IRQ status bit.  A read of the
//   status register clears the latch.
// - The transmitter interrupt is a level: it is active while the transmit data
//   register is empty and the transmit IRQ is enabled.  Drivers turn the
//   transmit IRQ off when they have no more data to send.
//
// All interrupts need /DTR asserted (command register bit 0).

static bool tx_irq_enabled(struct MOS6551 *acia);

static bool tx_irq_level(struct MOS6551 *acia) {
	return tx_irq_enabled(acia) && (acia->status_reg & MOS6551_ST_TDRE);
}

static void update_irq(struct MOS6551 *acia) {
	bool irq = MOS6551_DTR(acia) && ((acia->status_reg & MOS6551_ST_IRQ) || tx_irq_level(acia));
	if (irq != acia->IRQ) {
		acia->IRQ = irq;
		DELEGATE_CALL(acia->signal_irq, irq);
	}
}

static void raise_irq(struct MOS6551 *acia) {
	acia->status_reg |= MOS6551_ST_IRQ;
	update_irq(acia);
}

static bool rx_irq_enabled(struct MOS6551 *acia) {
	return MOS6551_DTR(acia) && !(acia->command_reg & MOS6551_CMD_IRD);
}

static bool tx_irq_enabled(struct MOS6551 *acia) {
	return (acia->command_reg & MOS6551_CMD_TIC) == 0x04;
}

static bool tx_enabled(struct MOS6551 *acia) {
	return (acia->command_reg & MOS6551_CMD_TIC) != 0;
}

unsigned mos6551_baud(struct MOS6551 *acia) {
	static const unsigned rates[16] = {
		19200, 50, 75, 110, 135, 150, 300, 600,
		1200, 1800, 2400, 3600, 4800, 7200, 9600, 19200
	};
	return rates[acia->control_reg & 0x0f];
}

void mos6551_reset(struct MOS6551 *acia) {
	// W65C51N datasheet says bit 4 of the status register (Transmitter
	// Data Register Empty) is always set.  Not sure if that's common
	// across variants, but I think this bit is also something the Dragon
	// 64 ROM checks for.
	//
	// /DCD and /DSR follow external inputs, so keep them.
	acia->status_reg = (acia->status_reg & (MOS6551_ST_DCD | MOS6551_ST_DSR)) | MOS6551_ST_TDRE;
	acia->command_reg = 0;
	acia->control_reg = 0;
	update_irq(acia);
}

static void mos6551_read(struct MOS6551 *acia, unsigned A, uint8_t *D) {
	switch (A & 3) {
	default:
	case 0:
		// Receive data
		*D = acia->rx_data;
		acia->status_reg &= ~(MOS6551_ST_RDRF | MOS6551_ST_OVR | MOS6551_ST_FE | MOS6551_ST_PE);
		break;
	case 1:
		// Status register
		*D = acia->status_reg;
		if (MOS6551_DTR(acia) && tx_irq_level(acia))
			*D |= MOS6551_ST_IRQ;
		acia->status_reg &= ~MOS6551_ST_IRQ;
		update_irq(acia);
		break;
	case 2:
		// Command register
		*D = acia->command_reg;
		break;
	case 3:
		// Control register
		*D = acia->control_reg;
		break;
	}
}

static void mos6551_write(struct MOS6551 *acia, unsigned A, uint8_t *D) {
	switch (A & 3) {
	default:
	case 0:
		// Transmit data.  Transmission is instantaneous: TDRE stays set.
		if (tx_enabled(acia)) {
			DELEGATE_CALL(acia->signal_tx, *D);
			update_irq(acia);
		}
		break;
	case 1:
		// Programmed reset
		acia->command_reg &= ~0x1f;
		// NOTE: the W65C51N datasheet claims their part clears
		// this bit on programmed reset (i.e. _enables_ IRQ).
		acia->command_reg |= 0x02;
		acia->status_reg &= ~MOS6551_ST_OVR;
		update_irq(acia);
		break;
	case 2:
		// Command register
		acia->command_reg = *D;
		update_irq(acia);
		break;
	case 3:
		// Control register
		acia->control_reg = *D;
		break;
	}
}

void mos6551_access(void *sptr, bool RnW, unsigned A, uint8_t *D) {
	struct MOS6551 *acia = sptr;

	if (RnW) {
		mos6551_read(acia, A, D);
	} else {
		mos6551_write(acia, A, D);
	}
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// Serial line interface

void mos6551_receive_byte(struct MOS6551 *acia, uint8_t b) {
	if (!MOS6551_DTR(acia)) {
		// Receiver disabled
		return;
	}
	if (acia->status_reg & MOS6551_ST_RDRF) {
		// Previous byte not read: overrun.  New byte is lost.
		acia->status_reg |= MOS6551_ST_OVR;
		return;
	}
	acia->rx_data = b;
	acia->status_reg |= MOS6551_ST_RDRF;
	if (rx_irq_enabled(acia)) {
		raise_irq(acia);
	}
}

static void set_modem_input(struct MOS6551 *acia, uint8_t mask, bool active) {
	uint8_t old = acia->status_reg & mask;
	// Status bits reflect the active-low input: set means inactive.
	if (active) {
		acia->status_reg &= ~mask;
	} else {
		acia->status_reg |= mask;
	}
	if ((acia->status_reg & mask) != old && rx_irq_enabled(acia)) {
		raise_irq(acia);
	}
}

void mos6551_set_dcd(struct MOS6551 *acia, bool carrier) {
	set_modem_input(acia, MOS6551_ST_DCD, carrier);
}

void mos6551_set_dsr(struct MOS6551 *acia, bool ready) {
	set_modem_input(acia, MOS6551_ST_DSR, ready);
}
