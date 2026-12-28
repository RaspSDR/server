#pragma once

// The admin "Check port open" button asks the rx-888.com service whether it can
// reach the receiver from outside. The answer is a small JSON document, but the
// service reports some failures as an HTTP error page rather than as
// isOpen:false, so the reply has to be read for what it says and not for the
// status it arrived with. See ui/admin.cpp and web/kiwi/admin.js.

// The values the browser is given one nibble at a time; PORT_CHECK_OPEN is 0
// because the admin panel has always read a zero nibble as "YES, open".
#define PORT_CHECK_OPEN 0
#define PORT_CHECK_CLOSED 1
#define PORT_CHECK_UNKNOWN 2

// malloc'ed request URL for host:port, or NULL when there is no host to check
char* port_check_url(const char* host, int port);

// what a reply body says: open, closed, or nothing usable
int port_check_state(const char* reply);

// the two answers are sent to the browser in one byte, the domain name in the
// high nibble and the public address in the low one. web/kiwi/admin.js
// (network_check_port_status_cb) is the other half of this.
int port_check_pack(int dom_state, int ip_state);
