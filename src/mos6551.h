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
 *
 *  Functional ACIA: maintains TDRE/RDRF/DCD/DSR status, generates IRQ on RX
 *  full, and exposes delegates so external devices (e.g. a virtual modem)
 *  can drive the serial line.
 */

#ifndef XROAR_MOS6551_H_
#define XROAR_MOS6551_H_

#include <stdint.h>

#include "delegate.h"
#include "part.h"

// Status register bits (W65C51N compatible)
#define MOS6551_ST_PE   0x01  // Parity error
#define MOS6551_ST_FE   0x02  // Framing error
#define MOS6551_ST_OVR  0x04  // Receiver overrun
#define MOS6551_ST_RDRF 0x08  // Receive data register full
#define MOS6551_ST_TDRE 0x10  // Transmit data register empty
#define MOS6551_ST_DCD  0x20  // /DCD high (no carrier)
#define MOS6551_ST_DSR  0x40  // /DSR high (modem not ready)
#define MOS6551_ST_IRQ  0x80  // Interrupt occurred

struct MOS6551 {
	struct part part;

	uint8_t status_reg;
	uint8_t command_reg;
	uint8_t control_reg;

	uint8_t rx_data;          // last received byte
	_Bool   rx_full;           // RDRF latched

	// Outgoing byte (CPU -> external) delivery callback.
	DELEGATE_T1(void, uint8) signal_tx;

	// Outgoing IRQ line callback (true = asserted/low on real chip).
	DELEGATE_T1(void, bool) signal_irq;
};

// Hardware reset
void mos6551_reset(struct MOS6551 *);

// CPU bus interface
void mos6551_access(void *, _Bool RnW, unsigned A, uint8_t *D);

// External device pushes a received byte into RX register.
// Sets RDRF, raises IRQ if enabled.  If RDRF was already set, sets OVR.
void mos6551_receive_byte(struct MOS6551 *, uint8_t b);

// External device updates carrier-detect.  carrier=1 means carrier
// present (/DCD low).  Triggers IRQ on transition if enabled.
void mos6551_set_dcd(struct MOS6551 *, _Bool carrier);

// External device updates data-set-ready.
void mos6551_set_dsr(struct MOS6551 *, _Bool ready);

#endif
