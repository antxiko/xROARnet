/** \file
 *
 *  \brief Virtual Hayes-compatible modem with TCP bridge.
 *
 *  \copyright Copyright 2026 XRoar contributors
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
 *  Sits on the host side of an emulated UART (e.g. the Dragon 64 6551 ACIA).
 *  Accepts bytes from the DTE, parses Hayes "AT" commands in command mode,
 *  opens a TCP socket on ATDT/ATD, and shovels bytes both ways while online.
 */

#ifndef XROAR_VMODEM_H_
#define XROAR_VMODEM_H_

#include <stdint.h>

#include "delegate.h"

#define VMODEM_DEFAULT_HOST ""
#define VMODEM_DEFAULT_PORT ""

struct vmodem;

#ifdef WANT_VMODEM

// Construct a virtual modem.  Returns NULL on failure.  Caller must
// install RX byte and DCD delegates before driving it.
struct vmodem *vmodem_open(void);

void vmodem_close(struct vmodem *m);
void vmodem_reset(struct vmodem *m);

// Byte from DTE -> modem (CPU wrote ACIA TX register).
void vmodem_tx_byte(struct vmodem *m, uint8_t b);

// Periodic poll: pump TCP socket -> RX delegate.  Call frequently
// (e.g. from a millisecond-cadence event).  Returns number of bytes
// pushed up.
int vmodem_pump(struct vmodem *m);

// Install callback for delivering byte from modem -> DTE (= push into
// ACIA RX register).
void vmodem_set_rx_delegate(struct vmodem *m, DELEGATE_T1(void, uint8) d);

// Install callback for /DCD line changes (true = carrier present).
void vmodem_set_dcd_delegate(struct vmodem *m, DELEGATE_T1(void, bool) d);

#else  // !WANT_VMODEM - inline no-op stubs

inline struct vmodem *vmodem_open(void) { return NULL; }
inline void vmodem_close(struct vmodem *m) { (void)m; }
inline void vmodem_reset(struct vmodem *m) { (void)m; }
inline void vmodem_tx_byte(struct vmodem *m, uint8_t b) { (void)m; (void)b; }
inline int vmodem_pump(struct vmodem *m) { (void)m; return 0; }
inline void vmodem_set_rx_delegate(struct vmodem *m, DELEGATE_T1(void, uint8) d) {
	(void)m; (void)d;
}
inline void vmodem_set_dcd_delegate(struct vmodem *m, DELEGATE_T1(void, bool) d) {
	(void)m; (void)d;
}

#endif

#endif
