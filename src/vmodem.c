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
 */

#include "top-config.h"

#define _POSIX_C_SOURCE 200112L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#ifndef WINDOWS32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#else
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#endif

#include "delegate.h"
#include "xalloc.h"

#include "logging.h"
#include "vmodem.h"
#include "xroar.h"

#ifdef WANT_VMODEM

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define VMODEM_CMD_BUF   128
#define VMODEM_RX_BUF    1024

enum vmodem_state {
	VM_COMMAND,        // not connected; AT parser
	VM_ONLINE,         // connected; bytes flow through
	VM_ONLINE_COMMAND, // connected but +++ escape; AT parser
};

// Telnet protocol bytes
#define TN_IAC  255
#define TN_DONT 254
#define TN_DO   253
#define TN_WONT 252
#define TN_WILL 251
#define TN_SB   250
#define TN_SE   240

enum tn_state {
	TN_NORMAL,
	TN_IAC_SEEN,
	TN_OPT,    // last byte was DO/DONT/WILL/WONT, expect option
	TN_SB_DATA // inside subnegotiation, swallow until IAC SE
};

struct vmodem {
	int sockfd;
	enum vmodem_state state;

	// AT parser
	char cmd_buf[VMODEM_CMD_BUF];
	int  cmd_len;

	// Modem registers
	_Bool echo;        // E0/E1
	_Bool quiet;       // Q0/Q1
	_Bool verbose;     // V0/V1
	_Bool telnet_mode; // negotiate IAC

	// +++ escape sequence tracking
	int   plus_count;
	time_t last_tx_time;

	// Telnet receive state machine
	enum tn_state tn_st;
	uint8_t tn_last_verb; // last DO/DONT/WILL/WONT byte

	// Outgoing delegates (modem -> DTE)
	DELEGATE_T1(void, uint8) signal_rx;
	DELEGATE_T1(void, bool)  signal_dcd;

	// Pending response queue (so we can stage multi-byte CONNECT etc.)
	uint8_t resp_buf[256];
	int resp_head, resp_tail;
};

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static void emit_byte(struct vmodem *m, uint8_t b) {
	int next = (m->resp_tail + 1) & 0xff;
	if (next == m->resp_head) {
		// Drop on overflow - shouldn't happen with reasonable flows.
		return;
	}
	m->resp_buf[m->resp_tail] = b;
	m->resp_tail = next;
}

static void emit_str(struct vmodem *m, const char *s) {
	while (*s) emit_byte(m, (uint8_t)*s++);
}

static void emit_result(struct vmodem *m, int numeric, const char *verbose) {
	if (m->quiet) return;
	if (m->verbose) {
		emit_str(m, "\r\n");
		emit_str(m, verbose);
		emit_str(m, "\r\n");
	} else {
		char tmp[8];
		snprintf(tmp, sizeof(tmp), "%d\r", numeric);
		emit_str(m, tmp);
	}
}

static void close_socket(struct vmodem *m) {
	if (m->sockfd >= 0) {
#ifndef WINDOWS32
		close(m->sockfd);
#else
		closesocket(m->sockfd);
#endif
		m->sockfd = -1;
	}
	m->tn_st = TN_NORMAL;
}

static void hangup(struct vmodem *m) {
	if (m->sockfd >= 0) {
		close_socket(m);
		DELEGATE_SAFE_CALL(m->signal_dcd, 0);
	}
	m->state = VM_COMMAND;
}

// Parse "host:port" or "host" (default port 23) from the dial string.
// Writes host into hostbuf (size hbsz) and port into portbuf (size pbsz).
static _Bool parse_dial(const char *s, char *hostbuf, size_t hbsz,
                        char *portbuf, size_t pbsz) {
	while (*s == ' ' || *s == '\t') s++;
	const char *colon = strrchr(s, ':');
	if (colon) {
		size_t hlen = (size_t)(colon - s);
		if (hlen == 0 || hlen >= hbsz) return 0;
		memcpy(hostbuf, s, hlen);
		hostbuf[hlen] = '\0';
		snprintf(portbuf, pbsz, "%s", colon + 1);
	} else {
		snprintf(hostbuf, hbsz, "%s", s);
		snprintf(portbuf, pbsz, "23");
	}
	if (!hostbuf[0] || !portbuf[0]) return 0;
	return 1;
}

static int dial(struct vmodem *m, const char *target) {
	char host[128], port[16];
	if (!parse_dial(target, host, sizeof(host), port, sizeof(port))) {
		return -1;
	}

	struct addrinfo hints, *info = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_family = AF_UNSPEC;

	if (getaddrinfo(host, port, &hints, &info) != 0 || !info) {
		LOG_MOD_WARN("vmodem", "lookup %s:%s failed\n", host, port);
		return -1;
	}

	int s = socket(info->ai_family, info->ai_socktype, info->ai_protocol);
	if (s < 0) {
		freeaddrinfo(info);
		return -1;
	}

	int flag = 1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (void const *)&flag, sizeof(flag));

	if (connect(s, info->ai_addr, info->ai_addrlen) < 0) {
		LOG_MOD_WARN("vmodem", "connect %s:%s failed\n", host, port);
#ifndef WINDOWS32
		close(s);
#else
		closesocket(s);
#endif
		freeaddrinfo(info);
		return -1;
	}

	freeaddrinfo(info);

#ifndef WINDOWS32
	int fl = fcntl(s, F_GETFL, 0);
	fcntl(s, F_SETFL, fl | O_NONBLOCK);
#else
	u_long iMode = 1;
	ioctlsocket(s, FIONBIO, &iMode);
#endif

	m->sockfd = s;
	m->tn_st = TN_NORMAL;
	// Auto-enable telnet protocol for port 23.
	m->telnet_mode = (strcmp(port, "23") == 0);

	LOG_MOD_DEBUG(1, "vmodem", "connected to %s:%s\n", host, port);
	return 0;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// AT command parser.  Receives one logical line (without CR) and dispatches.

static void run_at_command(struct vmodem *m, const char *line) {
	// All AT commands begin with "AT" (case insensitive).  Accept "at" too.
	if (strncasecmp(line, "AT", 2) != 0) {
		// Empty line or non-AT: silently OK so the user can A/ retry,
		// matching Hayes behaviour for blank lines.
		if (line[0] == '\0') {
			emit_result(m, 0, "OK");
		} else {
			emit_result(m, 4, "ERROR");
		}
		return;
	}

	const char *p = line + 2;

	// Walk tokens until end-of-line.  Multiple commands per line allowed.
	while (*p) {
		// Skip whitespace
		while (*p == ' ' || *p == '\t') p++;
		if (!*p) break;

		char c = *p++;
		switch (c) {
		case 'D': case 'd': {
			// ATD[T|P|...] target
			// Skip dial modifier letters (T, P, W, comma, etc.) up to first non-mod char
			while (*p == 'T' || *p == 't' || *p == 'P' || *p == 'p'
			       || *p == 'W' || *p == 'w' || *p == ',' || *p == ' ') p++;
			// Whatever's left until end of line is the target.
			if (dial(m, p) == 0) {
				DELEGATE_SAFE_CALL(m->signal_dcd, 1);
				m->state = VM_ONLINE;
				emit_result(m, 5, "CONNECT");  // 5 = CONNECT (1200), close enough
				return;
			} else {
				emit_result(m, 3, "NO CARRIER");
				return;
			}
		}
		case 'H': case 'h':
			// ATH or ATH0 = hang up; ATH1 = off-hook (we treat as hang up too)
			if (*p == '0' || *p == '1') p++;
			hangup(m);
			emit_result(m, 0, "OK");
			return;
		case 'O': case 'o':
			// Return to online from online-command mode
			if (m->sockfd >= 0) {
				m->state = VM_ONLINE;
				emit_result(m, 5, "CONNECT");
			} else {
				emit_result(m, 3, "NO CARRIER");
			}
			return;
		case 'Z': case 'z':
			// Reset
			if (*p >= '0' && *p <= '9') p++;
			hangup(m);
			m->echo = 1;
			m->quiet = 0;
			m->verbose = 1;
			emit_result(m, 0, "OK");
			return;
		case 'E': case 'e':
			if (*p == '0') { m->echo = 0; p++; }
			else if (*p == '1') { m->echo = 1; p++; }
			break;
		case 'Q': case 'q':
			if (*p == '0') { m->quiet = 0; p++; }
			else if (*p == '1') { m->quiet = 1; p++; }
			break;
		case 'V': case 'v':
			if (*p == '0') { m->verbose = 0; p++; }
			else if (*p == '1') { m->verbose = 1; p++; }
			break;
		case 'I': case 'i':
			// ATI[n] - product info
			if (*p >= '0' && *p <= '9') p++;
			emit_str(m, "\r\nXRoar virtual modem\r\n");
			break;
		case 'S': case 's':
			// ATSr=v / ATSr? - swallow but ack.
			while (*p && *p != ' ' && *p != ';') p++;
			break;
		case '&':
			// AT&x stuff (e.g. &F factory reset, &K flow control).  Eat one letter + optional digits.
			if (*p) p++;
			while (*p >= '0' && *p <= '9') p++;
			break;
		case ';':
			// Command separator
			break;
		default:
			// Unknown single-letter command - eat following digits and continue.
			while (*p >= '0' && *p <= '9') p++;
			break;
		}
	}

	emit_result(m, 0, "OK");
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static void cmd_handle_byte(struct vmodem *m, uint8_t b) {
	if (m->echo && b != '\n') emit_byte(m, b);

	if (b == '\r' || b == '\n') {
		m->cmd_buf[m->cmd_len] = '\0';
		// Strip trailing whitespace
		while (m->cmd_len > 0 &&
		       (m->cmd_buf[m->cmd_len-1] == ' ' || m->cmd_buf[m->cmd_len-1] == '\t')) {
			m->cmd_buf[--m->cmd_len] = '\0';
		}
		run_at_command(m, m->cmd_buf);
		m->cmd_len = 0;
	} else if (b == 0x08 || b == 0x7f) {
		if (m->cmd_len > 0) m->cmd_len--;
	} else if (b >= 0x20 && b < 0x7f) {
		if (m->cmd_len < VMODEM_CMD_BUF - 1) {
			m->cmd_buf[m->cmd_len++] = (char)b;
		}
	}
}

// Handle a single byte from DTE while online: detect +++ escape, else
// pass to socket.
static void online_handle_byte(struct vmodem *m, uint8_t b) {
	time_t now = time(NULL);
	time_t since = now - m->last_tx_time;

	// +++ escape: needs >= 1s of silence before the first '+', three +'s
	// with no other chars between, then >= 1s of silence after.  We detect
	// the count-up here; the post-guard is checked in vmodem_pump().
	if (b == '+') {
		if (m->plus_count == 0) {
			// Need pre-guard
			if (since >= 1) m->plus_count = 1;
		} else if (m->plus_count < 3) {
			m->plus_count++;
		}
	} else {
		m->plus_count = 0;
	}
	m->last_tx_time = now;

	// Send to socket
	if (m->sockfd >= 0) {
		uint8_t out = b;
		ssize_t n = send(m->sockfd, (const char *)&out, 1, 0);
		if (n < 0) {
			// Connection probably broken
			hangup(m);
			emit_result(m, 3, "NO CARRIER");
		}
	}
}

void vmodem_tx_byte(struct vmodem *m, uint8_t b) {
	if (!m) return;
	switch (m->state) {
	case VM_COMMAND:
	case VM_ONLINE_COMMAND:
		cmd_handle_byte(m, b);
		break;
	case VM_ONLINE:
		online_handle_byte(m, b);
		break;
	}
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// Telnet IAC handler: returns 1 if byte was consumed by negotiation,
// 0 if it should be passed up to the DTE.

static void tn_send(struct vmodem *m, uint8_t a, uint8_t b, uint8_t c) {
	uint8_t buf[3] = { a, b, c };
	if (m->sockfd >= 0) {
		(void)send(m->sockfd, (const char *)buf, 3, 0);
	}
}

static int telnet_filter(struct vmodem *m, uint8_t b) {
	switch (m->tn_st) {
	case TN_NORMAL:
		if (b == TN_IAC) { m->tn_st = TN_IAC_SEEN; return 1; }
		return 0;
	case TN_IAC_SEEN:
		if (b == TN_IAC) {
			// Escaped 0xFF in data
			m->tn_st = TN_NORMAL;
			return 0;
		}
		if (b == TN_DO || b == TN_DONT || b == TN_WILL || b == TN_WONT) {
			m->tn_last_verb = b;
			m->tn_st = TN_OPT;
			return 1;
		}
		if (b == TN_SB) {
			m->tn_st = TN_SB_DATA;
			return 1;
		}
		// Other 2-byte commands: just drop
		m->tn_st = TN_NORMAL;
		return 1;
	case TN_OPT:
		// Refuse everything politely.
		if (m->tn_last_verb == TN_DO)   tn_send(m, TN_IAC, TN_WONT, b);
		if (m->tn_last_verb == TN_WILL) tn_send(m, TN_IAC, TN_DONT, b);
		// DONT/WONT need no reply.
		m->tn_st = TN_NORMAL;
		return 1;
	case TN_SB_DATA:
		if (b == TN_IAC) m->tn_st = TN_IAC_SEEN; // expecting SE
		return 1;
	}
	return 0;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

int vmodem_pump(struct vmodem *m) {
	if (!m) return 0;
	int delivered = 0;

	// 1. Drain queued response bytes -> DTE.
	while (m->resp_head != m->resp_tail) {
		uint8_t b = m->resp_buf[m->resp_head];
		m->resp_head = (m->resp_head + 1) & 0xff;
		DELEGATE_SAFE_CALL(m->signal_rx, b);
		delivered++;
		// Don't deliver too many per pump or we'll back up the ACIA.
		if (delivered >= 16) return delivered;
	}

	// 2. +++ escape post-guard check.
	if (m->state == VM_ONLINE && m->plus_count == 3) {
		if (time(NULL) - m->last_tx_time >= 1) {
			m->state = VM_ONLINE_COMMAND;
			m->plus_count = 0;
			emit_result(m, 0, "OK");
		}
	}

	// 3. Drain socket -> DTE (only when online).
	if (m->sockfd >= 0 && m->state == VM_ONLINE && delivered < 16) {
		uint8_t buf[VMODEM_RX_BUF];
		ssize_t n = recv(m->sockfd, (char *)buf, sizeof(buf), 0);
		if (n > 0) {
			for (ssize_t i = 0; i < n && delivered < 16; ++i) {
				uint8_t b = buf[i];
				if (m->telnet_mode && telnet_filter(m, b)) continue;
				DELEGATE_SAFE_CALL(m->signal_rx, b);
				delivered++;
			}
		} else if (n == 0) {
			// Remote closed
			hangup(m);
			emit_result(m, 3, "NO CARRIER");
		}
		// n < 0 with EAGAIN/EWOULDBLOCK is fine; ignore.
	}

	return delivered;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

struct vmodem *vmodem_open(void) {
	struct vmodem *m = xmalloc(sizeof(*m));
	*m = (struct vmodem){0};
	m->sockfd = -1;
	m->state = VM_COMMAND;
	m->echo = 1;
	m->quiet = 0;
	m->verbose = 1;
	m->signal_rx  = DELEGATE_DEFAULT1(void, uint8);
	m->signal_dcd = DELEGATE_DEFAULT1(void, bool);
	m->last_tx_time = 0;
	m->tn_st = TN_NORMAL;
	return m;
}

void vmodem_close(struct vmodem *m) {
	if (!m) return;
	close_socket(m);
	free(m);
}

void vmodem_reset(struct vmodem *m) {
	if (!m) return;
	hangup(m);
	m->cmd_len = 0;
	m->plus_count = 0;
	m->resp_head = m->resp_tail = 0;
	m->echo = 1;
	m->quiet = 0;
	m->verbose = 1;
}

void vmodem_set_rx_delegate(struct vmodem *m, DELEGATE_T1(void, uint8) d) {
	if (!m) return;
	m->signal_rx = d;
}

void vmodem_set_dcd_delegate(struct vmodem *m, DELEGATE_T1(void, bool) d) {
	if (!m) return;
	m->signal_dcd = d;
}

#else  // !WANT_VMODEM

extern inline struct vmodem *vmodem_open(void);
extern inline void vmodem_close(struct vmodem *m);
extern inline void vmodem_reset(struct vmodem *m);
extern inline void vmodem_tx_byte(struct vmodem *m, uint8_t b);
extern inline int vmodem_pump(struct vmodem *m);
extern inline void vmodem_set_rx_delegate(struct vmodem *m, DELEGATE_T1(void, uint8) d);
extern inline void vmodem_set_dcd_delegate(struct vmodem *m, DELEGATE_T1(void, bool) d);

#endif
