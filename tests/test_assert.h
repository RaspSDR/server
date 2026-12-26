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

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        fflush(stderr); \
        fflush(stdout); \
        exit(1); \
    } \
} while (0)

#endif
