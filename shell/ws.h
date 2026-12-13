/*
 * WebSocket client (RFC 6455: ws:// and wss:// over net_conn).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef SOIE_WS_H
#define SOIE_WS_H

#include <stddef.h>
#include <soie/ext.h>

struct ws_event {
	unsigned int owner_win;
	unsigned int ws_id;
	int kind;
	int code;
	int was_clean;
	unsigned char *data;
	size_t len;
	struct ws_event *next;
};

unsigned int ws_open(unsigned int owner_win, const char *url,
	const char *origin, const char *first_party,
	const char *protocols, int flags);
int ws_send(unsigned int ws_id, const void *data, size_t len, int binary);
void ws_close(unsigned int ws_id, int code, const char *reason);
void ws_close_owner(unsigned int owner_win);
struct ws_event *ws_take_events(unsigned int owner_win);
int ws_has_events(unsigned int owner_win);
void ws_event_free(struct ws_event *ev);

#endif
