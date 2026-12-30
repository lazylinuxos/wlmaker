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

#include <libintl.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* == Declarations ========================================================= */

#ifndef WLMAKER_LOCALEDIR
/** Where the catalogs are installed. Set by CMake. */
#define WLMAKER_LOCALEDIR "/usr/share/locale"
#endif  // WLMAKER_LOCALEDIR

static void _wlmaker_i18n_bind(const char *localedir_ptr);

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
void wlmaker_i18n_init(void)
{
    // All categories from the environment, as any program. If the locale is
    // not available (eg. not generated), glibc keeps "C": English.
    if (NULL == setlocale(LC_ALL, "")) {
        bs_log(BS_WARNING, "Locale from the environment is not available, "
               "using \"C\" (texts in English).");
    }
    // Numbers stay with a dot: The plist parser (strtod), the configuration
    // files we write, and wlroots expect that.
    setlocale(LC_NUMERIC, "C");

    const char *dir_ptr = getenv("WLMAKER_LOCALEDIR");
    if (NULL == dir_ptr || '\0' == *dir_ptr) dir_ptr = WLMAKER_LOCALEDIR;
    _wlmaker_i18n_bind(dir_ptr);
}

/* ------------------------------------------------------------------------- */
const char *wlmaker_i18n(const char *text_ptr)
{
    // The empty msgid would return the catalog's header.
    if (NULL == text_ptr || '\0' == *text_ptr) return text_ptr;
    return dgettext(WLMAKER_I18N_DOMAIN, text_ptr);
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Binds the domain to `localedir_ptr`, with translations in UTF-8. */
void _wlmaker_i18n_bind(const char *localedir_ptr)
{
    if (NULL == bindtextdomain(WLMAKER_I18N_DOMAIN, localedir_ptr) ||
        NULL == bind_textdomain_codeset(WLMAKER_I18N_DOMAIN, "UTF-8")) {
        bs_log(BS_WARNING | BS_ERRNO, "Failed bindtextdomain(\"%s\", \"%s\")",
               WLMAKER_I18N_DOMAIN, localedir_ptr);
    }
    // Also the default domain, for gettext() in code shared with others.
    textdomain(WLMAKER_I18N_DOMAIN);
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
/** Falls back to English when there is no catalog. */
void test_translate(bs_test_t *test_ptr)
{
#if defined(WLMAKER_BINARY_DIR)
    _wlmaker_i18n_bind(WLMAKER_BINARY_DIR "/po/locale");
    const char *close_ptr = "Close", *unknown_ptr = "No such text, really";
    BS_TEST_VERIFY_STREQ(test_ptr, close_ptr, wlmaker_i18n(close_ptr));
    BS_TEST_VERIFY_STREQ(test_ptr, unknown_ptr, wlmaker_i18n(unknown_ptr));
    BS_TEST_VERIFY_STREQ(test_ptr, "", wlmaker_i18n(""));
    _wlmaker_i18n_bind(WLMAKER_LOCALEDIR);
#else
    BS_TEST_FAIL(test_ptr, "WLMAKER_BINARY_DIR undefined");
#endif
}

/* == End of i18n.c ======================================================== */
