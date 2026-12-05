/* Virtual Hayes-compatible modem with TCP bridge.
 *
 * Copyright 2026 XRoar contributors
 *
 * Based on the xROARnet work by Antxiko.
 *
 * This file is part of XRoar, a Dragon/Tandy CoCo emulator.
 *
 * XRoar is free software; you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * See COPYING.GPL for redistribution conditions.
 */

/* The modem sits on the serial line of an ACIA.  In command mode it parses
 * AT commands.  "ATD host:port" opens a TCP connection and enters online
 * mode, where bytes pass both ways.  "+++" with guard times returns to
 * command mode.
 *
 * Bytes for the computer (responses and network data) wait in a queue.  The
 * machine takes them one at a time with vmodem_rx_byte(), at the pace of the
 * selected baud rate.
 */

#ifndef XROAR_VMODEM_H_
#define XROAR_VMODEM_H_

#include <stdint.h>

#include "delegate.h"

struct vmodem;

struct vmodem *vmodem_new(void);
void vmodem_free(struct vmodem *);
void vmodem_reset(struct vmodem *);

// Byte from computer to modem.
void vmodem_tx_byte(struct vmodem *, uint8_t b);

// Poll the network connection and the escape guard time.  Call often.
void vmodem_poll(struct vmodem *);

// Next byte from modem to computer, or -1 if none is waiting.
int vmodem_rx_byte(struct vmodem *);

// Computer dropped DTR.  &D0 (default): no action.  &D1: online command
// mode.  &D2: hang up.
void vmodem_dtr_drop(struct vmodem *);

// Carrier detect changes (true = DCD on).  With &C0 (default) DCD is always
// on; with &C1 it is on while connected.
void vmodem_set_dcd_delegate(struct vmodem *, DELEGATE_T1(void, bool));
bool vmodem_dcd(struct vmodem *);

#endif
