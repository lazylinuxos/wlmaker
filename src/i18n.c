/* ========================================================================= */
/**
 * @file i18n.c
 *
 * @copyright
 * Copyright (c) 2026 Big WindowMaker contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "i18n.h"

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
const char *wlmaker_i18n(const char *text_ptr)
{
    return text_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_i18n_set_locale(const char *locale_ptr)
{
    (void)locale_ptr;
}

/* == Unit tests =========================================================== */

static void test_translate(bs_test_t *test_ptr);

/** Test cases. */
static const bs_test_case_t _wlmaker_i18n_test_cases[] = {
    { true, "translate", test_translate },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmaker_i18n_test_set = BS_TEST_SET(
    true, "i18n", _wlmaker_i18n_test_cases);

/* ------------------------------------------------------------------------- */
/** Keeps English until gettext catalogs are added. */
void test_translate(bs_test_t *test_ptr)
{
    wlmaker_i18n_set_locale("en_US.UTF-8");
    BS_TEST_VERIFY_STREQ(test_ptr, "Move Up", wlmaker_i18n("Move Up"));
    wlmaker_i18n_set_locale(NULL);
    BS_TEST_VERIFY_STREQ(test_ptr, "Kill", wlmaker_i18n("Kill"));
}

/* == End of i18n.c ======================================================== */
