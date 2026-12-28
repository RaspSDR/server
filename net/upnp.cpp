#include "upnp.h"

#include <string.h>

// upnpc is run through a shell with its stderr folded into its stdout, so a run
// that never started arrives as text as well ("sh: upnpc: not found"). Every
// reply that did not match the upnpc protocol used to be reported as "No IGD
// UPnP local network firewall/router found", which told the operator to go and
// configure a router that was never asked. A missing helper and an unanswered
// router are different faults with different fixes, so keep them apart.
int upnp_result(const char* output)
{
    if (output == NULL)
        return UPNP_CMD_FAILED;

    // protocol answers first: a router that replies may say anything
    if (strstr(output, "is redirected to"))
        return UPNP_CREATED;

    if (strstr(output, "code 718"))
        return UPNP_ALREADY;

    if (strstr(output, "UPNP_DeletePortMapping() returned :"))
        return UPNP_DELETED;

    // what sh reports for a program the image does not contain
    if (strstr(output, "not found") || strstr(output, "No such file or directory"))
        return UPNP_NO_HELPER;

    return UPNP_NO_IGD;
}
