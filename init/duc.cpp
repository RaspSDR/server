#include "duc.h"

// noip2's answer about the account arrives as its exit status, so that is what
// the panel gets whenever the program is not claiming success. Success is the
// case that cannot be taken at face value: with more than one host on the
// account `noip2 -C` asks which one to update, the question cannot be answered
// through the pipe the server holds, it selects none, prints "Configuration
// file '...' NOT created." and still exits 0. Telling the browser "DUC started
// successfully" then promises something the server knows did not happen, so the
// file it was asked to write decides.

bool duc_conf_written(time_t conf_mtime, time_t attempt_started)
{
    // both are whole seconds, and the st_mtime of a file written by the attempt
    // is never earlier than the second the attempt started in
    return conf_mtime >= attempt_started;
}

int duc_start_result(int noip_exit_status, bool conf_written)
{
    if (noip_exit_status != 0)
        return noip_exit_status;

    return conf_written ? DUC_OK : DUC_NOT_CREATED;
}
