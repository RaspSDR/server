#pragma once

#include <stdbool.h>
#include <time.h>

// The file `noip2 -C` is asked to write. ui/admin.cpp passes this path to the
// program and then checks that the run created it, because noip2 can exit
// successfully without having written anything.
#define DUC_CONF_FN DIR_CFG "/noip2.conf"

// What the admin page is told. Below 300 this is noip2's own exit status, whose
// wording web/kiwi/admin.js connect_DUC_status_cb() already has; DUC_NOT_CREATED
// is new and is the server's own finding.
#define DUC_OK             0
#define DUC_START_FAILED 300
#define DUC_RUNNING      301
#define DUC_NOT_CREATED  302

// Whether the attempt just made wrote the configuration: the file has to be
// there and at least as new as the moment noip2 was started, so one left by an
// earlier attempt does not count. kiwi_file_mtime() gives -1 for no file.
bool duc_conf_written(time_t conf_mtime, time_t attempt_started);

int duc_start_result(int noip_exit_status, bool conf_written);
