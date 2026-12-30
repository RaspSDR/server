/*
 Shared check macro for the standalone tests in this directory.

 This is deliberately not assert(). CMake compiles Release builds (the default
 here) with -DNDEBUG, which removes every assert() from the translation unit and
 leaves a test that reports success without checking anything. Several tests
 call functions with side effects inside assert(), so a Release build was not
 even running the code under test.
*/
#ifndef TEST_ASSERT_H
#define TEST_ASSERT_H

#include <stdio.h>
#include <stdlib.h>

#ifdef __cplusplus
// -fsingle-precision-constant changes the type of every unsuffixed decimal
// literal to float, so a literal that needs more than 24 bits of mantissa is
// wrong before the code using it runs, and only the GCC build would have it:
// clang ignores the option, so the ARM binary this repository ships never did.
// This makes the build say so, rather than letting every test that touches a
// large number fail somewhere unrelated to the flag.
static_assert(sizeof(1.0) == sizeof(double),
    "unsuffixed decimal literals must be double: -fsingle-precision-constant is off for a reason");
#endif

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        fflush(stderr); \
        fflush(stdout); \
        exit(1); \
    } \
} while (0)

#endif
