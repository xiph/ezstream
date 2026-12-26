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

#ifdef HAVE_CONFIG_H
# include "config.h"
#endif /* HAVE_CONFIG_H */

#include <check.h>
#include <limits.h>
#include <string.h>

#include "rate.h"

#define CD	176400ULL
#define DAT	192000ULL

Suite * rate_suite(void);
void	setup_checked(void);

static struct rate	rate;

static void
expect_unknown_(void)
{
	ck_assert_uint_eq(rate_per_second(&rate), 0);
	ck_assert_uint_eq(rate_bytes_at(&rate, -1), ULLONG_MAX);
	ck_assert_uint_eq(rate_bytes_at(&rate, 0), ULLONG_MAX);
	ck_assert_uint_eq(rate_bytes_at(&rate, 1), ULLONG_MAX);
	ck_assert_int_eq(rate_ms_at(&rate, 0), -1);
	ck_assert_int_eq(rate_ms_at(&rate, CD), -1);
}

START_TEST(test_rate_unknown)
{
	expect_unknown_();
	ck_assert_int_eq(rate_note_track(&rate, 0, 1000), RATE_SAME);
	expect_unknown_();
	ck_assert_int_eq(rate_note_track(&rate, CD, 0), RATE_SAME);
	expect_unknown_();
	ck_assert_int_eq(rate_note_track(&rate, CD, -1000), RATE_SAME);
	expect_unknown_();
}
END_TEST

START_TEST(test_rate_per_second)
{
	ck_assert_int_eq(rate_note_track(&rate, 3 * CD, 3000), RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), CD);
	ck_assert_int_eq(rate_note_track(&rate, 9 * CD, 9045), RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), 175522);
	ck_assert_int_eq(rate_note_track(&rate, 9001, 18000), RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), 500);
	ck_assert_int_eq(rate_note_track(&rate, 9520, 19000), RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), 501);
}
END_TEST

START_TEST(test_rate_bytes_at)
{
	ck_assert_int_eq(rate_note_track(&rate, 1000001, 3000), RATE_CHANGED);
	ck_assert_uint_eq(rate_bytes_at(&rate, -1), 0);
	ck_assert_uint_eq(rate_bytes_at(&rate, 0), 0);
	ck_assert_uint_eq(rate_bytes_at(&rate, 1), 333);
	ck_assert_uint_eq(rate_bytes_at(&rate, 3000), 1000001);
	ck_assert_uint_eq(rate_bytes_at(&rate, 6000), 2000002);
	ck_assert_uint_eq(rate_bytes_at(&rate, 6001), ULLONG_MAX);
}
END_TEST

START_TEST(test_rate_ms_at)
{
	ck_assert_int_eq(rate_note_track(&rate, 1000001, 3000), RATE_CHANGED);
	ck_assert_int_eq(rate_ms_at(&rate, 0), 0);
	ck_assert_int_eq(rate_ms_at(&rate, 333), 1);
	ck_assert_int_eq(rate_ms_at(&rate, 500), 1);
	ck_assert_int_eq(rate_ms_at(&rate, 501), 2);
	ck_assert_int_eq(rate_ms_at(&rate, 1000001), 3000);
	ck_assert_int_eq(rate_ms_at(&rate, 3000003), 9000);
}
END_TEST

START_TEST(test_rate_large)
{
	const unsigned long long	video = 1920ULL * 1080 * 3 / 2 * 60;

	ck_assert_int_eq(rate_note_track(&rate, 36000 * video, 36000000),
	    RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), video);
	ck_assert_uint_eq(rate_bytes_at(&rate, 72000000), 72000 * video);
	ck_assert_int_eq(rate_ms_at(&rate, 36000 * video), 36000000);
	ck_assert_int_eq(rate_ms_at(&rate, 71999 * video), 71999000);
}
END_TEST

START_TEST(test_rate_longest_track)
{
	ck_assert_int_eq(rate_note_track(&rate, CD, 1043), RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), 169128);
	ck_assert_int_eq(rate_note_track(&rate, 3 * CD, 3030), RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), 174653);
	ck_assert_int_eq(rate_note_track(&rate, CD, 1000), RATE_SAME);
	ck_assert_int_eq(rate_note_track(&rate, 3 * CD, 3030), RATE_SAME);
	ck_assert_uint_eq(rate_per_second(&rate), 174653);
	ck_assert_uint_eq(rate_bytes_at(&rate, 6061), ULLONG_MAX);

	ck_assert_int_eq(rate_note_track(&rate, 6 * CD, 6060), RATE_SAME);
	ck_assert_uint_eq(rate_per_second(&rate), 174653);
	ck_assert_uint_ne(rate_bytes_at(&rate, 12120), ULLONG_MAX);
	ck_assert_uint_eq(rate_bytes_at(&rate, 12121), ULLONG_MAX);
}
END_TEST

START_TEST(test_rate_mixed)
{
	const unsigned long long	rates[] = { CD, DAT };
	const unsigned long long	before = rates[_i], now = rates[!_i];

	ck_assert_int_eq(rate_note_track(&rate, 60 * before, 60000),
	    RATE_CHANGED);
	ck_assert_int_eq(rate_note_track(&rate, 10 * now, 10000), RATE_MIXED);
	expect_unknown_();
	ck_assert_int_eq(rate_note_track(&rate, 100 * before, 100000),
	    RATE_SAME);
	ck_assert_int_eq(rate_note_track(&rate, 10 * now, 10000), RATE_SAME);
	expect_unknown_();
}
END_TEST

START_TEST(test_rate_mixed_short_tracks)
{
	ck_assert_int_eq(rate_note_track(&rate, 9999 * CD / 1000, 9999),
	    RATE_CHANGED);
	ck_assert_int_eq(rate_note_track(&rate, 5 * DAT, 5000), RATE_SAME);
	ck_assert_int_eq(rate_note_track(&rate, 10 * DAT, 10000),
	    RATE_CHANGED);
	ck_assert_uint_eq(rate_per_second(&rate), DAT);
	ck_assert_int_eq(rate_note_track(&rate, 9999 * CD / 1000, 9999),
	    RATE_SAME);
	ck_assert_uint_eq(rate_per_second(&rate), DAT);
	ck_assert_int_eq(rate_note_track(&rate, 10 * CD, 10000), RATE_MIXED);
}
END_TEST

START_TEST(test_rate_nearly_the_same)
{
	const int	sign = _i ? 1 : -1;

	ck_assert_int_eq(rate_note_track(&rate, 200000, 10000), RATE_CHANGED);
	ck_assert_int_eq(rate_note_track(&rate,
	    (unsigned long long)(200000 + sign * 10000), 10000), RATE_SAME);
	ck_assert_uint_eq(rate_per_second(&rate), 20000);
	ck_assert_int_eq(rate_note_track(&rate,
	    (unsigned long long)(200000 + sign * 10010), 10000), RATE_MIXED);
}
END_TEST

Suite *
rate_suite(void)
{
	Suite	*s;
	TCase	*tc_rate;

	s = suite_create("Rate");

	tc_rate = tcase_create("Rate");
	tcase_add_checked_fixture(tc_rate, setup_checked, NULL);
	tcase_add_test(tc_rate, test_rate_unknown);
	tcase_add_test(tc_rate, test_rate_per_second);
	tcase_add_test(tc_rate, test_rate_bytes_at);
	tcase_add_test(tc_rate, test_rate_ms_at);
	tcase_add_test(tc_rate, test_rate_large);
	tcase_add_test(tc_rate, test_rate_longest_track);
	tcase_add_loop_test(tc_rate, test_rate_mixed, 0, 2);
	tcase_add_test(tc_rate, test_rate_mixed_short_tracks);
	tcase_add_loop_test(tc_rate, test_rate_nearly_the_same, 0, 2);
	suite_add_tcase(s, tc_rate);

	return (s);
}

void
setup_checked(void)
{
	memset(&rate, 0, sizeof(rate));
}

int
main(void)
{
	int	 num_failed;
	Suite	*s;
	SRunner *sr;

	s = rate_suite();
	sr = srunner_create(s);

	srunner_run_all(sr, CK_NORMAL);
	num_failed = srunner_ntests_failed(sr);
	srunner_free(sr);

	if (num_failed)
		return (1);
	return (0);
}
