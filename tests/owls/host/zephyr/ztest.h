/*
 * Minimal host-side stand-in for <zephyr/ztest.h>.
 *
 * Lets tests/owls/src/main.c compile and run with a plain C compiler when
 * no Zephyr workspace is available (see tests/owls/host/Makefile). Only the
 * subset of the ztest API used by the OWLS tests is provided. In a real
 * Zephyr build this header is shadowed by the genuine ztest.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef OWLS_HOST_ZTEST_SHIM_H_
#define OWLS_HOST_ZTEST_SHIM_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef void (*ztest_shim_fn_t)(void);

void ztest_shim_register(const char *name, ztest_shim_fn_t fn);
void ztest_shim_fail(const char *file, int line, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));

#define ZTEST(suite, name)                                                     \
	static void suite##_##name(void);                                      \
	__attribute__((constructor)) static void register_##suite##_##name(void) \
	{                                                                      \
		ztest_shim_register(#suite "." #name, suite##_##name);         \
	}                                                                      \
	static void suite##_##name(void)

/* Suite registration is a no-op on the host; tests self-register above. */
#define ZTEST_SUITE(name, predicate, setup, before, after, teardown)          \
	static const int ztest_shim_suite_##name __attribute__((unused)) = 0

#define zassert_true(cond, ...)                                                \
	do {                                                                   \
		if (!(cond)) {                                                 \
			ztest_shim_fail(__FILE__, __LINE__, __VA_ARGS__);      \
		}                                                              \
	} while (0)

#define zassert_false(cond, ...)     zassert_true(!(cond), __VA_ARGS__)
#define zassert_equal(a, b, ...)     zassert_true((a) == (b), __VA_ARGS__)
#define zassert_not_equal(a, b, ...) zassert_true((a) != (b), __VA_ARGS__)
#define zassert_not_null(ptr, ...)   zassert_true((ptr) != NULL, __VA_ARGS__)
#define zassert_mem_equal(p1, p2, size, ...)                                   \
	zassert_true(memcmp((p1), (p2), (size)) == 0, __VA_ARGS__)

#endif /* OWLS_HOST_ZTEST_SHIM_H_ */
