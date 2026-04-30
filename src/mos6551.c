/** \file
 *
 *  \brief MOS 6551 Asynchronous Communication Interface Adapter.
 *
 *  \copyright Copyright 2024-2026 Ciaran Anscomb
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
};

static const struct ser_struct_data mos6551_ser_struct_data = {
	.elems = ser_struct_mos6551,
	.num_elems = ARRAY_N_ELEMENTS(ser_struct_mos6551),
};

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static struct part *mos6551_allocate(void);
static _Bool mos6551_finish(struct part *p);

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

	acia->status_reg = MOS6551_ST_TDRE | MOS6551_ST_DCD | MOS6551_ST_DSR;
	acia->signal_tx  = DELEGATE_DEFAULT1(void, uint8);
	acia->signal_irq = DELEGATE_DEFAULT1(void, bool);

	return p;
}

static _Bool mos6551_finish(struct part *p) {
	(void)p;
	return 1;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// Recompute IRQ output line based on status & command register enables.
// On real chip, /IRQ is asserted (low) when an interrupting condition is
// pending and not masked.  We expose it as active-high to the host machine.
static void update_irq(struct MOS6551 *acia) {
	_Bool rx_irq_en = !(acia->command_reg & 0x02);   // bit 1 = /IRD
	uint8_t tx_ic   = (acia->command_reg >> 2) & 0x03; // bits 3:2 = TIC
	_Bool tx_irq_en = (tx_ic == 0x01);                 // 01 = TX IRQ enabled

	_Bool pending = 0;
	if (rx_irq_en && (acia->status_reg & MOS6551_ST_RDRF)) pending = 1;
	if (tx_irq_en && (acia->status_reg & MOS6551_ST_TDRE)) pending = 1;
	// Modem-status interrupt always enabled when changes latch IRQ bit.
	if (acia->status_reg & MOS6551_ST_IRQ) pending = 1;

	if (pending) {
		acia->status_reg |= MOS6551_ST_IRQ;
	}
	DELEGATE_SAFE_CALL(acia->signal_irq, pending);
}

void mos6551_reset(struct MOS6551 *acia) {
	// Programmed reset clears everything except DCD/DSR latches.
	acia->status_reg = (acia->status_reg & (MOS6551_ST_DCD | MOS6551_ST_DSR))
	                   | MOS6551_ST_TDRE;
	// Hardware reset: command register cleared, control register cleared.
	acia->command_reg = 0;
	acia->control_reg = 0;
	acia->rx_full = 0;
	acia->rx_data = 0;
	DELEGATE_SAFE_CALL(acia->signal_irq, 0);
}

static void mos6551_read(struct MOS6551 *acia, unsigned A, uint8_t *D) {
	switch (A & 3) {
	default:
	case 0:
		// Receive data register
		*D = acia->rx_data;
		acia->status_reg &= ~(MOS6551_ST_RDRF | MOS6551_ST_OVR
		                      | MOS6551_ST_FE | MOS6551_ST_PE);
		acia->rx_full = 0;
		// Reading data does NOT by itself clear IRQ on a 6551 -
		// reading status does.  But we re-evaluate so the line drops
		// once the latched cause is gone.
		update_irq(acia);
		break;
	case 1:
		// Status register: read clears the IRQ latch (bit 7).
		*D = acia->status_reg;
		acia->status_reg &= ~MOS6551_ST_IRQ;
		DELEGATE_SAFE_CALL(acia->signal_irq, 0);
		break;
	case 2:
		*D = acia->command_reg;
		break;
	case 3:
		*D = acia->control_reg;
		break;
	}
}

static void mos6551_write(struct MOS6551 *acia, unsigned A, uint8_t *D) {
	switch (A & 3) {
	default:
	case 0:
		// Transmit data register: ship it and immediately mark TDRE.
		// We're emulating an infinitely-fast UART; pacing happens in
		// the consumer if it cares.
		acia->status_reg |= MOS6551_ST_TDRE;
		DELEGATE_SAFE_CALL(acia->signal_tx, *D);
		update_irq(acia);
		break;
	case 1:
		// Programmed reset: clear bits 4..0 of command register.
		// (Per WDC datasheet bit 2 stays as-is; we follow the simple rule.)
		mos6551_reset(acia);
		break;
	case 2:
		acia->command_reg = *D;
		update_irq(acia);
		break;
	case 3:
		acia->control_reg = *D;
		// Programmed reset triggered by writing control? No - that's
		// the dummy write to status.  Here we just store it.
		break;
	}
}

void mos6551_access(void *sptr, _Bool RnW, unsigned A, uint8_t *D) {
	struct MOS6551 *acia = sptr;

	if (RnW) {
		mos6551_read(acia, A, D);
	} else {
		mos6551_write(acia, A, D);
	}
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

void mos6551_receive_byte(struct MOS6551 *acia, uint8_t b) {
	if (acia->rx_full) {
		acia->status_reg |= MOS6551_ST_OVR;
	}
	acia->rx_data = b;
	acia->rx_full = 1;
	acia->status_reg |= MOS6551_ST_RDRF;
	update_irq(acia);
}

static void update_modem_status_change(struct MOS6551 *acia, uint8_t mask, _Bool new_state) {
	uint8_t old = acia->status_reg & mask;
	if (new_state) {
		acia->status_reg |= mask;
	} else {
		acia->status_reg &= ~mask;
	}
	if ((acia->status_reg & mask) != old) {
		// Transition: latch IRQ bit (always reported on modem status
		// change per W65C51N).
		acia->status_reg |= MOS6551_ST_IRQ;
		update_irq(acia);
	}
}

void mos6551_set_dcd(struct MOS6551 *acia, _Bool carrier) {
	// In status reg, MOS6551_ST_DCD set means /DCD HIGH = no carrier.
	// So invert.
	update_modem_status_change(acia, MOS6551_ST_DCD, !carrier);
}

void mos6551_set_dsr(struct MOS6551 *acia, _Bool ready) {
	update_modem_status_change(acia, MOS6551_ST_DSR, !ready);
}
