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

#include "top-config.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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

#include "events.h"
#include "logging.h"
#include "vmodem.h"

#ifdef WANT_VMODEM

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define CMD_BUF_SIZE (128)
#define RX_BUF_SIZE  (4096)  // power of two

// Escape guard time
#define GUARD_TICKS  EVENT_MS(1000)

// Telnet protocol bytes
#define TN_IAC  (255)
#define TN_DONT (254)
#define TN_DO   (253)
#define TN_WONT (252)
#define TN_WILL (251)
#define TN_SB   (250)
#define TN_SE   (240)

// Telnet options
#define TN_OPT_ECHO (1)
#define TN_OPT_SGA  (3)

enum vmodem_state {
	VM_COMMAND,         // not connected: AT parser
	VM_ONLINE,          // connected: bytes pass through
	VM_ONLINE_COMMAND,  // connected, after +++ escape: AT parser
};

enum tn_state {
	TN_NORMAL,
	TN_IAC_SEEN,
	TN_OPT,      // after DO/DONT/WILL/WONT, expect option
	TN_SB_DATA,  // inside subnegotiation
	TN_SB_IAC,   // IAC inside subnegotiation
};

struct vmodem {
	int sockfd;
	enum vmodem_state state;

	// AT parser
	char cmd_buf[CMD_BUF_SIZE];
	int cmd_len;

	// Settings
	bool echo;     // E0/E1
	bool quiet;    // Q0/Q1
	bool verbose;  // V0/V1
	bool telnet;   // filter Telnet protocol
	bool dcd_follows_carrier;  // &C1 (default &C0: DCD always on)
	bool dcd;      // current DCD output
	int dtr_mode;  // &D0 ignore DTR (default), &D1 command mode, &D2 hang up
	bool xonxoff;  // &K4: XON/XOFF flow control from the computer
	bool rx_held;  // XOFF received

	// +++ escape: idle time is counted in event ticks, capped
	int plus_count;
	unsigned idle_ticks;
	event_ticks last_poll_tick;

	enum tn_state tn_st;
	uint8_t tn_verb;

	// Bytes waiting for the computer
	uint8_t rx_buf[RX_BUF_SIZE];
	unsigned rx_head, rx_tail;

	DELEGATE_T1(void, bool) signal_dcd;
};

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

static unsigned rx_used(struct vmodem *m) {
	return (m->rx_tail - m->rx_head) & (RX_BUF_SIZE - 1);
}

static unsigned rx_free(struct vmodem *m) {
	return RX_BUF_SIZE - 1 - rx_used(m);
}

static void emit_byte(struct vmodem *m, uint8_t b) {
	if (rx_free(m) == 0)
		return;
	m->rx_buf[m->rx_tail] = b;
	m->rx_tail = (m->rx_tail + 1) & (RX_BUF_SIZE - 1);
}

static void emit_str(struct vmodem *m, const char *s) {
	while (*s)
		emit_byte(m, (uint8_t)*s++);
}

static void emit_result(struct vmodem *m, int numeric, const char *text) {
	if (m->quiet)
		return;
	if (m->verbose) {
		emit_str(m, "\r\n");
		emit_str(m, text);
		emit_str(m, "\r\n");
	} else {
		char tmp[8];
		snprintf(tmp, sizeof(tmp), "%d\r", numeric);
		emit_str(m, tmp);
	}
}

static void close_socket(int s) {
#ifndef WINDOWS32
	close(s);
#else
	closesocket(s);
#endif
}

static bool would_block(void) {
#ifndef WINDOWS32
	return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#else
	return WSAGetLastError() == WSAEWOULDBLOCK;
#endif
}

// DCD output: always on (&C0), or on while connected (&C1).  Some drivers
// (e.g., the Dragon 64 OS-9 ACIA51) do not transmit while DCD is off, so &C0
// is the default, as on Hayes modems.
static void update_dcd(struct vmodem *m) {
	bool dcd = !m->dcd_follows_carrier || m->sockfd >= 0;
	if (dcd != m->dcd) {
		m->dcd = dcd;
		DELEGATE_CALL(m->signal_dcd, dcd);
	}
}

static void hangup(struct vmodem *m) {
	if (m->sockfd >= 0) {
		close_socket(m->sockfd);
		m->sockfd = -1;
		update_dcd(m);
		LOG_MOD_DEBUG(1, "vmodem", "hang up\n");
	}
	m->state = VM_COMMAND;
	m->tn_st = TN_NORMAL;
	m->plus_count = 0;
}

static void lost_carrier(struct vmodem *m) {
	hangup(m);
	emit_result(m, 3, "NO CARRIER");
}

// Send raw bytes to the network.  A full socket buffer drops data; a real
// error drops the carrier.
static void net_send(struct vmodem *m, const uint8_t *buf, size_t len) {
	if (m->sockfd < 0)
		return;
	ssize_t n = send(m->sockfd, (const char *)buf, len, MSG_NOSIGNAL);
	if (n < 0 && !would_block()) {
		lost_carrier(m);
	}
}

// Parse "host:port", "host port" or "host" (port 23).
static bool parse_dial(const char *s, char *host, size_t hsize, char *port, size_t psize) {
	while (*s == ' ' || *s == '\t')
		s++;
	const char *sep = strrchr(s, ':');
	if (!sep)
		sep = strchr(s, ' ');
	if (sep) {
		size_t hlen = (size_t)(sep - s);
		if (hlen == 0 || hlen >= hsize)
			return 0;
		memcpy(host, s, hlen);
		host[hlen] = 0;
		const char *p = sep + 1;
		while (*p == ' ')
			p++;
		snprintf(port, psize, "%s", p);
	} else {
		snprintf(host, hsize, "%s", s);
		snprintf(port, psize, "23");
	}
	return host[0] && port[0];
}

// Note: name lookup and connect block the emulator until they finish.
static bool dial(struct vmodem *m, const char *target) {
	char host[128], port[16];
	if (!parse_dial(target, host, sizeof(host), port, sizeof(port)))
		return 0;

	struct addrinfo hints, *info = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_family = AF_UNSPEC;
	if (getaddrinfo(host, port, &hints, &info) != 0 || !info) {
		LOG_MOD_WARN("vmodem", "lookup %s:%s failed\n", host, port);
		return 0;
	}

	int s = -1;
	for (struct addrinfo *ai = info; ai; ai = ai->ai_next) {
		s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (s < 0)
			continue;
		if (connect(s, ai->ai_addr, ai->ai_addrlen) == 0)
			break;
		close_socket(s);
		s = -1;
	}
	freeaddrinfo(info);
	if (s < 0) {
		LOG_MOD_WARN("vmodem", "connect %s:%s failed\n", host, port);
		return 0;
	}

	int flag = 1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (void const *)&flag, sizeof(flag));

#ifndef WINDOWS32
	int fl = fcntl(s, F_GETFL, 0);
	fcntl(s, F_SETFL, fl | O_NONBLOCK);
#else
	u_long iMode = 1;
	ioctlsocket(s, FIONBIO, &iMode);
#endif

	m->sockfd = s;
	m->tn_st = TN_NORMAL;
	m->telnet = (strcmp(port, "23") == 0);
	LOG_MOD_DEBUG(1, "vmodem", "connected to %s:%s%s\n", host, port, m->telnet ? " (telnet)" : "");
	return 1;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// AT command parser.  Receives one line without the CR.

static void reset_settings(struct vmodem *m) {
	m->echo = 1;
	m->quiet = 0;
	m->verbose = 1;
	m->dcd_follows_carrier = 0;
	m->dtr_mode = 0;
	m->xonxoff = 0;
	m->rx_held = 0;
	update_dcd(m);
}

static void run_at_command(struct vmodem *m, const char *line) {
	if (line[0] == 0)
		return;
	if (strncasecmp(line, "AT", 2) != 0) {
		emit_result(m, 4, "ERROR");
		return;
	}

	const char *p = line + 2;
	while (*p) {
		char c = *p++;
		switch (c) {
		case ' ': case '\t': case ';':
			break;

		case 'D': case 'd':
			// ATD[T|P] target: dial modifiers are skipped
			while (*p == 'T' || *p == 't' || *p == 'P' || *p == 'p'
			       || *p == 'W' || *p == 'w' || *p == ',' || *p == ' ')
				p++;
			hangup(m);
			if (dial(m, p)) {
				update_dcd(m);
				m->state = VM_ONLINE;
				m->idle_ticks = GUARD_TICKS;
				emit_result(m, 1, "CONNECT");
			} else {
				emit_result(m, 3, "NO CARRIER");
			}
			return;

		case 'H': case 'h':
			if (*p == '0' || *p == '1')
				p++;
			hangup(m);
			break;

		case 'O': case 'o':
			if (*p == '0' || *p == '1')
				p++;
			if (m->sockfd >= 0) {
				m->state = VM_ONLINE;
				m->idle_ticks = GUARD_TICKS;
				emit_result(m, 1, "CONNECT");
			} else {
				emit_result(m, 3, "NO CARRIER");
			}
			return;

		case 'Z': case 'z':
			if (*p >= '0' && *p <= '9')
				p++;
			hangup(m);
			reset_settings(m);
			break;

		case 'E': case 'e':
			m->echo = (*p != '0');
			if (*p == '0' || *p == '1')
				p++;
			break;

		case 'Q': case 'q':
			m->quiet = (*p == '1');
			if (*p == '0' || *p == '1')
				p++;
			break;

		case 'V': case 'v':
			m->verbose = (*p != '0');
			if (*p == '0' || *p == '1')
				p++;
			break;

		case 'I': case 'i':
			while (*p >= '0' && *p <= '9')
				p++;
			emit_str(m, "\r\nXRoar virtual modem\r\n");
			break;

		case 'S': case 's':
			// ATSr=v, ATSr?: accepted and ignored
			while (*p && *p != ' ' && *p != ';')
				p++;
			break;

		case '&':
			// &C0/&C1: DCD always on / follows carrier.  &D0-&D2: DTR
			// drop action.  &K0/&K4: no flow control / XON/XOFF.  &F:
			// factory settings.  Others are accepted
			// and ignored.
			if (*p == 'C' || *p == 'c') {
				p++;
				m->dcd_follows_carrier = (*p == '1');
				update_dcd(m);
			} else if (*p == 'D' || *p == 'd') {
				p++;
				m->dtr_mode = (*p >= '0' && *p <= '2') ? (*p - '0') : 2;
			} else if (*p == 'K' || *p == 'k') {
				p++;
				m->xonxoff = (*p == '4');
				m->rx_held = 0;
			} else if (*p == 'F' || *p == 'f') {
				p++;
				reset_settings(m);
			} else if (*p) {
				p++;
			}
			while (*p >= '0' && *p <= '9')
				p++;
			break;

		default:
			// Unknown command: accept it and skip its digits
			while (*p >= '0' && *p <= '9')
				p++;
			break;
		}
	}
	emit_result(m, 0, "OK");
}

static void cmd_handle_byte(struct vmodem *m, uint8_t b) {
	if (b == '\n')
		return;
	if (m->echo)
		emit_byte(m, b);
	if (b == '\r') {
		while (m->cmd_len > 0 && (m->cmd_buf[m->cmd_len-1] == ' ' || m->cmd_buf[m->cmd_len-1] == '\t'))
			m->cmd_len--;
		m->cmd_buf[m->cmd_len] = 0;
		m->cmd_len = 0;
		run_at_command(m, m->cmd_buf);
	} else if (b == 0x08 || b == 0x7f) {
		if (m->cmd_len > 0)
			m->cmd_len--;
	} else if (b >= 0x20 && b < 0x7f) {
		if (m->cmd_len < CMD_BUF_SIZE - 1)
			m->cmd_buf[m->cmd_len++] = (char)b;
	}
}

// Byte from the computer while online.  Watches for "+++" and sends the byte
// on.  In Telnet mode, IAC is doubled and CR becomes CR NUL.
static void online_handle_byte(struct vmodem *m, uint8_t b) {
	if (b == '+') {
		if (m->plus_count == 0) {
			if (m->idle_ticks >= GUARD_TICKS)
				m->plus_count = 1;
		} else if (m->plus_count < 3) {
			m->plus_count++;
		} else {
			m->plus_count = 0;
		}
	} else {
		m->plus_count = 0;
	}
	m->idle_ticks = 0;

	uint8_t buf[2] = { b, 0 };
	size_t len = 1;
	if (m->telnet) {
		if (b == TN_IAC) {
			buf[1] = TN_IAC;
			len = 2;
		} else if (b == '\r') {
			len = 2;
		}
	}
	net_send(m, buf, len);
}

void vmodem_tx_byte(struct vmodem *m, uint8_t b) {
	// With &K4 the modem takes XON and XOFF; they do not go further
	if (m->xonxoff && (b == 0x11 || b == 0x13)) {
		m->rx_held = (b == 0x13);
		return;
	}
	if (m->state == VM_ONLINE) {
		online_handle_byte(m, b);
	} else {
		cmd_handle_byte(m, b);
	}
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// Telnet filter.  Returns true if the byte was protocol, not data.  The server
// may echo and suppress go-ahead; everything else is refused.

static void tn_reply(struct vmodem *m, uint8_t verb, uint8_t opt) {
	uint8_t buf[3] = { TN_IAC, verb, opt };
	net_send(m, buf, 3);
}

static bool telnet_filter(struct vmodem *m, uint8_t b) {
	switch (m->tn_st) {
	case TN_NORMAL:
		if (b == TN_IAC) {
			m->tn_st = TN_IAC_SEEN;
			return 1;
		}
		return 0;

	case TN_IAC_SEEN:
		if (b == TN_IAC) {
			// Escaped 0xff in data
			m->tn_st = TN_NORMAL;
			return 0;
		}
		if (b == TN_DO || b == TN_DONT || b == TN_WILL || b == TN_WONT) {
			m->tn_verb = b;
			m->tn_st = TN_OPT;
		} else if (b == TN_SB) {
			m->tn_st = TN_SB_DATA;
		} else {
			m->tn_st = TN_NORMAL;
		}
		return 1;

	case TN_OPT:
		if (m->tn_verb == TN_DO) {
			tn_reply(m, (b == TN_OPT_SGA) ? TN_WILL : TN_WONT, b);
		} else if (m->tn_verb == TN_WILL) {
			bool ok = (b == TN_OPT_ECHO || b == TN_OPT_SGA);
			tn_reply(m, ok ? TN_DO : TN_DONT, b);
		}
		m->tn_st = TN_NORMAL;
		return 1;

	case TN_SB_DATA:
		if (b == TN_IAC)
			m->tn_st = TN_SB_IAC;
		return 1;

	case TN_SB_IAC:
		m->tn_st = (b == TN_SE) ? TN_NORMAL : TN_SB_DATA;
		return 1;
	}
	return 0;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

void vmodem_poll(struct vmodem *m) {
	// Count idle time for the escape guard
	int dt = event_tick_delta(event_current_tick, m->last_poll_tick);
	m->last_poll_tick = event_current_tick;
	if (dt > 0) {
		unsigned idle = m->idle_ticks + (unsigned)dt;
		m->idle_ticks = (idle > 2 * GUARD_TICKS) ? 2 * GUARD_TICKS : idle;
	}

	// "+++" followed by guard time: enter command mode
	if (m->state == VM_ONLINE && m->plus_count == 3 && m->idle_ticks >= GUARD_TICKS) {
		m->state = VM_ONLINE_COMMAND;
		m->plus_count = 0;
		m->cmd_len = 0;
		emit_result(m, 0, "OK");
	}

	if (m->sockfd < 0)
		return;

	// Read only what the queue can take; the rest stays in the socket.
	// Data is held back in online command mode.
	if (m->state != VM_ONLINE)
		return;
	unsigned space = rx_free(m);
	if (space < 64)
		return;
	uint8_t buf[RX_BUF_SIZE];
	ssize_t n = recv(m->sockfd, (char *)buf, space, 0);
	if (n > 0) {
		for (ssize_t i = 0; i < n; i++) {
			if (m->telnet && telnet_filter(m, buf[i]))
				continue;
			emit_byte(m, buf[i]);
		}
	} else if (n == 0 || !would_block()) {
		LOG_MOD_DEBUG(1, "vmodem", "remote closed connection\n");
		lost_carrier(m);
	}
}

int vmodem_rx_byte(struct vmodem *m) {
	if (m->rx_held || m->rx_head == m->rx_tail)
		return -1;
	uint8_t b = m->rx_buf[m->rx_head];
	m->rx_head = (m->rx_head + 1) & (RX_BUF_SIZE - 1);
	return b;
}

void vmodem_dtr_drop(struct vmodem *m) {
	if (m->sockfd < 0)
		return;
	if (m->dtr_mode == 2) {
		lost_carrier(m);
	} else if (m->dtr_mode == 1 && m->state == VM_ONLINE) {
		m->state = VM_ONLINE_COMMAND;
		m->plus_count = 0;
		m->cmd_len = 0;
		emit_result(m, 0, "OK");
	}
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

struct vmodem *vmodem_new(void) {
	struct vmodem *m = xmalloc(sizeof(*m));
	*m = (struct vmodem){0};
	m->sockfd = -1;
	m->signal_dcd = DELEGATE_DEFAULT1(void, bool);
	vmodem_reset(m);
	return m;
}

void vmodem_free(struct vmodem *m) {
	if (!m)
		return;
	if (m->sockfd >= 0)
		close_socket(m->sockfd);
	free(m);
}

void vmodem_reset(struct vmodem *m) {
	hangup(m);
	m->cmd_len = 0;
	m->rx_head = m->rx_tail = 0;
	m->idle_ticks = 0;
	m->last_poll_tick = event_current_tick;
	reset_settings(m);
}

void vmodem_set_dcd_delegate(struct vmodem *m, DELEGATE_T1(void, bool) d) {
	m->signal_dcd = d;
}

bool vmodem_dcd(struct vmodem *m) {
	return m->dcd;
}

#endif
