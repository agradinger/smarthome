/*
 * Host shim for the IDF Unity test files (MSVC, compiled as C++, force-included with /FI).
 * TEST_CASE registers the test in a list; host_runner.cpp runs them all.
 */
#pragma once

extern "C" {
#include "unity.h"
}

typedef void (*host_test_fn)(void);
int host_register(const char *name, host_test_fn fn, const char *file, int line);

#define HOST_CAT2(a, b) a##b
#define HOST_CAT(a, b) HOST_CAT2(a, b)
#define HOST_TEST_IMPL(name, id)                                                         \
    static void HOST_CAT(host_tf_, id)(void);                                            \
    static const int HOST_CAT(host_tr_, id) =                                            \
        host_register(name, HOST_CAT(host_tf_, id), __FILE__, __LINE__);                 \
    static void HOST_CAT(host_tf_, id)(void)
#define TEST_CASE(name, tags) HOST_TEST_IMPL(name, __COUNTER__)

/* The device test app has its own app_main(); on the host the runner calls all tests itself. */
#define app_main host_app_main_unused
#define unity_run_all_tests() ((void)0)
