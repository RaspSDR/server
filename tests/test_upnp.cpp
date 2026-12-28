/*
 What the admin Console says after an `upnpc` run has to match what actually
 happened, because it is the only thing an operator sees about "auto NAT".

 The classification used to be a chain of protocol matches with "No IGD UPnP
 local network firewall/router found" as the fallback, so anything the shell
 printed for a run that never started (upnpc not being installed at all, as on
 the target image) was reported as a router problem.
*/

#include "upnp.h"
#include "test_assert.h"

#include <stdio.h>

static void test_protocol_answers()
{
    REQUIRE(upnp_result("addmap() macro succeed.\ngateWay->getExternalIP() = 1.2.3.4:11968\n"
                        "addmap() success.\nprotocol [TCP] is redirected to port 8073\n") == UPNP_CREATED);
    REQUIRE(upnp_result("addmap() failed. IGD returns SOAPAction error: code 718\n") == UPNP_ALREADY);
    REQUIRE(upnp_result("UPNP_DeletePortMapping() returned : 0\n") == UPNP_DELETED);
}

static void test_missing_helper_is_not_a_router_problem()
{
    // busybox sh and ash for a program the image does not contain
    REQUIRE(upnp_result("sh: upnpc: not found\n") == UPNP_NO_HELPER);
    REQUIRE(upnp_result("/bin/sh: upnpc: not found\n") == UPNP_NO_HELPER);
    REQUIRE(upnp_result("sh: /usr/bin/upnpc: No such file or directory\n") == UPNP_NO_HELPER);
}

static void test_unanswered_router()
{
    REQUIRE(upnp_result("Connect to UPNP Device: Failed\n") == UPNP_NO_IGD);
    REQUIRE(upnp_result("") == UPNP_NO_IGD);

    // no output at all is a failed run, not a router answer
    REQUIRE(upnp_result(NULL) == UPNP_CMD_FAILED);
}

int main()
{
    test_protocol_answers();
    test_missing_helper_is_not_a_router_problem();
    test_unanswered_router();
    fprintf(stdout, "upnp: ok\n");
    return 0;
}
