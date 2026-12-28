/*
 The DUC button used to report success whenever noip2 exited 0, which is what
 noip2 does after asking which host to update and getting no answer through the
 pipe (issue #18). What decides is whether the configuration file it was asked to
 write is there.
*/

#include "duc.h"
#include "test_assert.h"

#include <stdio.h>

int main()
{
    // a real failure of noip2 keeps its own code, which the panel has words for
    REQUIRE(duc_start_result(100, false) == 100);   // incorrect user/password
    REQUIRE(duc_start_result(101, false) == 101);   // no hosts on the account
    REQUIRE(duc_start_result(102, true) == 102);    // noip's answer outranks the file
    REQUIRE(duc_start_result(103, true) == 103);

    // exit 0 alone is not success
    REQUIRE(duc_start_result(0, false) == DUC_NOT_CREATED);
    REQUIRE(duc_start_result(0, false) != DUC_OK);

    // exit 0 with the configuration written is
    REQUIRE(duc_start_result(0, true) == DUC_OK);

    // the file only counts as written if this attempt wrote it, so an earlier
    // success cannot make a later no-op look like one
    REQUIRE(duc_conf_written(-1, 1000) == false);      // no configuration file at all
    REQUIRE(duc_conf_written(999, 1000) == false);     // left behind by an earlier attempt
    REQUIRE(duc_conf_written(1000, 1000) == true);     // noip2 ran within the same second
    REQUIRE(duc_conf_written(1001, 1000) == true);

    // what the caller passes when nothing was written, however the file looks
    REQUIRE(duc_start_result(0, duc_conf_written(-1, 1000)) == DUC_NOT_CREATED);
    REQUIRE(duc_start_result(0, duc_conf_written(999, 1000)) == DUC_NOT_CREATED);
    REQUIRE(duc_start_result(0, duc_conf_written(1001, 1000)) == DUC_OK);

    // the value the browser has wording for
    REQUIRE(DUC_NOT_CREATED == 302);

    printf("duc: ok\n");
    return 0;
}
