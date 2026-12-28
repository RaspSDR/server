#pragma once

// What one `upnpc` invocation amounted to. The numbers are what net.auto_nat
// keeps and what the admin Console text is chosen from, so the existing ones are
// unchanged; UPNP_NO_HELPER is new.
#define UPNP_CREATED      1   // the router made the mapping
#define UPNP_NO_IGD       2   // the router did not answer the request
#define UPNP_ALREADY      3   // mapping already present
#define UPNP_CMD_FAILED   4   // nothing to judge (no output at all)
#define UPNP_NO_HELPER    8   // the upnpc program is not installed
#define UPNP_DELETED      7   // the mapping was removed

// The same numbers decide the wording of the admin "auto NAT" line
// (web/kiwi/admin.js network_auto_nat_status_cb), so both sides change together.
//
// output is everything the shell printed for the upnpc run, stderr included
int upnp_result(const char* output);
