#pragma once

#include <stddef.h>

bool web888_proxy_peer_trusted(const char* peer_ip);
bool web888_proxy_marker_trusted(const char* peer_ip, const char* marker);
bool web888_forwarded_ip(const char* peer_ip, const char* x_real_ip,
                         const char* x_forwarded_for, char* remote_ip,
                         size_t remote_ip_size);
