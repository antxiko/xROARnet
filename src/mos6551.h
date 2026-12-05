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
 *
 *  Minimal functional ACIA.  The CPU side keeps the status, command and
 *  control registers, a one-byte receive register and the IRQ output.  The
 *  serial line side is exposed through delegates and functions, so that an
 *  external device (e.g., the virtual modem) can drive it.  Bit timing is not
 *  simulated here: the device that feeds the receiver sets the pace.
 */

#ifndef XROAR_MOS6551_H_
#define XROAR_MOS6551_H_

#include <stdint.h>

#include "delegate.h"
#include "part.h"

// Status register bits
#define MOS6551_ST_PE   (0x01)  // parity error
#define MOS6551_ST_FE   (0x02)  // framing error
#define MOS6551_ST_OVR  (0x04)  // overrun
#define MOS6551_ST_RDRF (0x08)  // receive data register full
#define MOS6551_ST_TDRE (0x10)  // transmit data register empty
#define MOS6551_ST_DCD  (0x20)  // /DCD input high (no carrier)
#define MOS6551_ST_DSR  (0x40)  // /DSR input high (not ready)
#define MOS6551_ST_IRQ  (0x80)  // interrupt has occurred

// Command register bits
#define MOS6551_CMD_DTR  (0x01)  // 1 = /DTR low, receiver and IRQs enabled
#define MOS6551_CMD_IRD  (0x02)  // 1 = receiver IRQ disabled
#define MOS6551_CMD_TIC  (0x0c)  // transmitter control

struct MOS6551 {
	struct part part;

	bool IRQ;

	uint8_t status_reg;
	uint8_t command_reg;
	uint8_t control_reg;
	uint8_t rx_data;

	// Byte written to the transmit data register (transmitter enabled).
	DELEGATE_T1(void, uint8) signal_tx;

	// IRQ output changed (true = asserted).
	DELEGATE_T1(void, bool) signal_irq;
};

// True if /DTR is asserted (receiver enabled).
#define MOS6551_DTR(a) (((a)->command_reg & MOS6551_CMD_DTR) != 0)

// True if the receive data register holds an unread byte.
#define MOS6551_RDRF(a) (((a)->status_reg & MOS6551_ST_RDRF) != 0)

// Approximate number of host-visible bits per second selected by the control
// register (external clock is treated as 19200).
unsigned mos6551_baud(struct MOS6551 *);

// Hardware reset
void mos6551_reset(struct MOS6551 *);

// CPU interface
void mos6551_access(void *, bool RnW, unsigned A, uint8_t *D);

// Serial line interface

// Put a received byte into the receive data register.  Sets OVR if the
// previous byte was not read.
void mos6551_receive_byte(struct MOS6551 *, uint8_t b);

// Set the /DCD and /DSR inputs (true = carrier present / data set ready).
void mos6551_set_dcd(struct MOS6551 *, bool carrier);
void mos6551_set_dsr(struct MOS6551 *, bool ready);

#endif
