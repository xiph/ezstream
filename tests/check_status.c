/*
 * Copyright (C) 2026        Moritz Grimm <mgrimm@mrsserver.net>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <check.h>
#include <stdio.h>
#include <string.h>

#include "status.h"

#include "hooks.h"

#define OUTPUT	BUILDDIR "/check_status-output"

Suite * status_suite(void);

static void
expect_(struct status *st, size_t bytes, long s, long ms, const char *expected)
{
	struct timespec now;

	now.tv_sec = s;
	now.tv_nsec = ms * 1000000L;
	hooks_capture_stdout(OUTPUT);
	status_sent(st, bytes, &now);
	ck_assert_str_eq(hooks_stdout(OUTPUT), expected);
}

START_TEST(test_status)
{
	const struct timespec	start = { 10, 500000000 };
	struct status		st;

	memset(&st, 0, sizeof(st));
	status_start(&st, "   1/2   ", 83, &start);
	expect_(&st, 1000, 10, 600, "  [   1/2   ]  [ 0h00m00s/0h01m23s]"
	    "                   \r");
	expect_(&st, 1000, 11, 499, "  [   1/2   ]  [ 0h00m01s/0h01m23s]"
	    "                   \r");
	expect_(&st, 1000, 11, 500, "  [   1/2   ]  [ 0h00m01s/0h01m23s]"
	    "  [   24.00 kbps]  \r");
	expect_(&st, 8000, 12, 0, "  [   1/2   ]  [ 0h00m02s/0h01m23s]"
	    "  [   24.00 kbps]  \r");
	expect_(&st, 8000, 12, 500, "  [   1/2   ]  [ 0h00m02s/0h01m23s]"
	    "  [  128.00 kbps]  \r");
	expect_(&st, 0, 3671, 500, "  [   1/2   ]  [ 1h01m01s/0h01m23s]"
	    "  [    0.00 kbps]  \r");

	status_start(&st, "", 0, &start);
	expect_(&st, 1000, 10, 600, "  [ 0h00m00s]                   \r");
	status_start(&st, NULL, -1, &start);
	expect_(&st, 1000, 11, 600, "  [ 0h00m01s]  [    7.27 kbps]  \r");
	status_clear(&st);
	ck_assert_ptr_eq(st.position, NULL);
	status_clear(&st);
}
END_TEST

Suite *
status_suite(void)
{
	Suite	*s;
	TCase	*tc_status;

	s = suite_create("Status");

	tc_status = tcase_create("Status");
	tcase_add_test(tc_status, test_status);
	suite_add_tcase(s, tc_status);

	return (s);
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = status_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
