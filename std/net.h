/* TCP behind std.net. A connection or listener is a number; -1 means failure. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

int64_t net_listen(int32_t port, bool everyone);
int32_t net_port(int64_t listener);
int64_t net_accept(int64_t listener);
int64_t net_connect(const char* host, int32_t port);
void net_close(int64_t handle);
/* True when accept or receive would not wait; at most `milliseconds`, or for ever
   if that is negative. */
bool net_ready(int64_t handle, int32_t milliseconds);
int64_t net_connect_within(const char* host, int32_t port, int32_t milliseconds);
/* UDP. A peer is an address and a port in one number; -1 is none. */
int64_t net_udp(int32_t port, bool everyone);
int64_t net_udp_client(void);
int64_t net_peer(const char* host, int32_t port);
int64_t net_sender(int64_t handle);
bool net_send_to(int64_t handle, int64_t peer, const char* data, int64_t length);
/* Used by the compiler's runtime: strings carry their length. */
int32_t net_receive_bytes(int64_t handle, char* buffer, int32_t capacity);
bool net_send_bytes(int64_t handle, const char* data, uint64_t length);
