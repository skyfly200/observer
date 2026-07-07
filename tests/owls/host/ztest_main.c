/*
 * Host-side test runner backing the shim in zephyr/ztest.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include <zephyr/ztest.h>

#define MAX_TESTS 128

struct registered_test {
	const char *name;
	ztest_shim_fn_t fn;
};

static struct registered_test tests[MAX_TESTS];
static size_t test_count;
static jmp_buf fail_jmp;

void ztest_shim_register(const char *name, ztest_shim_fn_t fn)
{
	if (test_count >= MAX_TESTS) {
		fprintf(stderr, "too many tests, raise MAX_TESTS\n");
		exit(2);
	}

	tests[test_count].name = name;
	tests[test_count].fn = fn;
	test_count++;
}

void ztest_shim_fail(const char *file, int line, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "    assertion failed at %s:%d: ", file, line);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fprintf(stderr, "\n");

	longjmp(fail_jmp, 1);
}

int main(void)
{
	size_t failed = 0;

	for (size_t i = 0; i < test_count; i++) {
		printf("RUN  %s\n", tests[i].name);
		if (setjmp(fail_jmp) == 0) {
			tests[i].fn();
			printf("PASS %s\n", tests[i].name);
		} else {
			printf("FAIL %s\n", tests[i].name);
			failed++;
		}
	}

	printf("\n%zu/%zu tests passed\n", test_count - failed, test_count);

	return failed == 0 ? 0 : 1;
}
