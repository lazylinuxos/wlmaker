/* ========================================================================= */
/**
 * @file app_keys.c
 *
 * @copyright
 * Copyright (c) 2026 Big WindowMaker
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

/** For FNM_CASEFOLD. */
#define _GNU_SOURCE

#include "app_keys.h"

#include <fcntl.h>
#include <fnmatch.h>
#include <ini.h>
#include <libgen.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

/* == Declarations ========================================================= */

/** State: All the files' entries. */
struct _wlmaker_app_keys_t {
    /** Entries, in the order of the files. @ref _wlmaker_app_keys_entry_t. */
    bs_dllist_t               entries;
};

/** One "name = value" line. */
typedef struct {
    /** List node, of @ref wlmaker_app_keys_t::entries. */
    bs_dllist_node_t          dlnode;
    /** Its section. */
    char                      *section_ptr;
    /** Name: The key, or "match". */
    char                      *name_ptr;
    /** Value: The command, or the patterns. */
    char                      *value_ptr;
} _wlmaker_app_keys_entry_t;

static void _wlmaker_app_keys_load_file(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *fname_ptr);
static int _wlmaker_app_keys_handle_line(
    void *user_ptr,
    const char *section_ptr,
    const char *name_ptr,
    const char *value_ptr);
static const char *_wlmaker_app_keys_section_value(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *section_ptr,
    const char *name_ptr);
static const char *_wlmaker_app_keys_section_command(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *section_ptr,
    const char *name_ptr);
static bool _wlmaker_app_keys_section_matches(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *section_ptr,
    const char *app_id_ptr);
static bool _wlmaker_app_keys_matches(
    const char *patterns_ptr,
    const char *app_id_ptr);
static void _wlmaker_app_keys_entry_destroy(
    _wlmaker_app_keys_entry_t *entry_ptr);

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmaker_app_keys_t *wlmaker_app_keys_load(void)
{
    static const char *fname_ptr = "big-wm/app-keys.conf";
    wlmaker_app_keys_t *app_keys_ptr = logged_calloc(1, sizeof(*app_keys_ptr));
    if (NULL == app_keys_ptr) return NULL;

    // The user's first: The first match wins.
    const char *config_ptr = getenv("XDG_CONFIG_HOME");
    const char *home_ptr = getenv("HOME");
    char *path_ptr = NULL;
    if (NULL != config_ptr && '\0' != *config_ptr) {
        path_ptr = bs_strdupf("%s/%s", config_ptr, fname_ptr);
    } else if (NULL != home_ptr) {
        path_ptr = bs_strdupf("%s/.config/%s", home_ptr, fname_ptr);
    }
    if (NULL != path_ptr) _wlmaker_app_keys_load_file(app_keys_ptr, path_ptr);
    free(path_ptr);

    const char *dirs_ptr = getenv("XDG_DATA_DIRS");
    if (NULL == dirs_ptr || '\0' == *dirs_ptr) {
        dirs_ptr = "/usr/local/share:/usr/share";
    }
    while ('\0' != *dirs_ptr) {
        size_t len = strcspn(dirs_ptr, ":");
        if (0 < len) {
            path_ptr = bs_strdupf("%.*s/%s", (int)len, dirs_ptr, fname_ptr);
            if (NULL != path_ptr && 0 == access(path_ptr, R_OK)) {
                _wlmaker_app_keys_load_file(app_keys_ptr, path_ptr);
                free(path_ptr);
                break;
            }
            free(path_ptr);
        }
        dirs_ptr += len;
        if (':' == *dirs_ptr) ++dirs_ptr;
    }
    return app_keys_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_app_keys_destroy(wlmaker_app_keys_t *app_keys_ptr)
{
    bs_dllist_node_t *dlnode_ptr;
    while (NULL != (dlnode_ptr = bs_dllist_pop_front(
                        &app_keys_ptr->entries))) {
        _wlmaker_app_keys_entry_destroy(BS_CONTAINER_OF(
            dlnode_ptr, _wlmaker_app_keys_entry_t, dlnode));
    }
    free(app_keys_ptr);
}

/* ------------------------------------------------------------------------- */
const char *wlmaker_app_keys_lookup(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *app_id_ptr,
    const char *name_ptr)
{
    if (NULL == app_id_ptr) {
        return _wlmaker_app_keys_section_command(
            app_keys_ptr, "desktop", name_ptr);
    }

    for (bs_dllist_node_t *dlnode_ptr = app_keys_ptr->entries.head_ptr;
         NULL != dlnode_ptr;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        _wlmaker_app_keys_entry_t *entry_ptr = BS_CONTAINER_OF(
            dlnode_ptr, _wlmaker_app_keys_entry_t, dlnode);
        // "all" is for any key that the section doesn't name.
        bool all = 0 == strcasecmp(entry_ptr->name_ptr, "all");
        if (0 != strcasecmp(entry_ptr->name_ptr, name_ptr) &&
            (!all || NULL != _wlmaker_app_keys_section_value(
                app_keys_ptr, entry_ptr->section_ptr, name_ptr))) continue;
        // The user's section of a name known already needs no patterns.
        if (_wlmaker_app_keys_section_matches(
                app_keys_ptr, entry_ptr->section_ptr, app_id_ptr)) {
            return entry_ptr->value_ptr;
        }
    }
    return _wlmaker_app_keys_section_command(
        app_keys_ptr, "default", name_ptr);
}

/* ------------------------------------------------------------------------- */
bool wlmaker_app_keys_is_chromium(pid_t pid)
{
    // Not kept for the next call: Another process may get the same PID.
    if (1 >= pid) return false;

    char link[64], path[PATH_MAX];
    snprintf(link, sizeof(link), "/proc/%jd/exe", (intmax_t)pid);
    ssize_t len = readlink(link, path, sizeof(path) - 1);
    if (0 >= len) return false;
    path[len] = '\0';

    // Chromium's resources, next to the executable. Electron has them, too.
    // The path is in the process' own root: Flatpak and Snap have another.
    char *fname_ptr = bs_strdupf(
        "/proc/%jd/root%s/chrome_100_percent.pak",
        (intmax_t)pid, dirname(path));
    if (NULL == fname_ptr) return false;
    bool rv = 0 == access(fname_ptr, F_OK);
    free(fname_ptr);
    return rv;
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Appends the file's entries. It's fine if there's no such file. */
void _wlmaker_app_keys_load_file(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *fname_ptr)
{
    int rv = ini_parse(fname_ptr, _wlmaker_app_keys_handle_line, app_keys_ptr);
    if (0 < rv) {
        bs_log(BS_WARNING, "%s:%d: Not a section, nor \"name = value\".",
               fname_ptr, rv);
    }
}

/* ------------------------------------------------------------------------- */
/** inih callback: Appends an entry. @return 1 on success. */
int _wlmaker_app_keys_handle_line(
    void *user_ptr,
    const char *section_ptr,
    const char *name_ptr,
    const char *value_ptr)
{
    wlmaker_app_keys_t *app_keys_ptr = user_ptr;
    _wlmaker_app_keys_entry_t *entry_ptr = logged_calloc(
        1, sizeof(*entry_ptr));
    if (NULL == entry_ptr) return 0;
    entry_ptr->section_ptr = logged_strdup(section_ptr);
    entry_ptr->name_ptr = logged_strdup(name_ptr);
    entry_ptr->value_ptr = logged_strdup(value_ptr);
    if (NULL == entry_ptr->section_ptr ||
        NULL == entry_ptr->name_ptr ||
        NULL == entry_ptr->value_ptr) {
        _wlmaker_app_keys_entry_destroy(entry_ptr);
        return 0;
    }
    bs_dllist_push_back(&app_keys_ptr->entries, &entry_ptr->dlnode);
    return 1;
}

/* ------------------------------------------------------------------------- */
/** Frees the entry. It must not be in the list. */
void _wlmaker_app_keys_entry_destroy(_wlmaker_app_keys_entry_t *entry_ptr)
{
    free(entry_ptr->section_ptr);
    free(entry_ptr->name_ptr);
    free(entry_ptr->value_ptr);
    free(entry_ptr);
}

/* ------------------------------------------------------------------------- */
/** @return The first value of that name in the section, or NULL if none. */
const char *_wlmaker_app_keys_section_value(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *section_ptr,
    const char *name_ptr)
{
    for (bs_dllist_node_t *dlnode_ptr = app_keys_ptr->entries.head_ptr;
         NULL != dlnode_ptr;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        _wlmaker_app_keys_entry_t *entry_ptr = BS_CONTAINER_OF(
            dlnode_ptr, _wlmaker_app_keys_entry_t, dlnode);
        if (0 == strcasecmp(entry_ptr->section_ptr, section_ptr) &&
            0 == strcasecmp(entry_ptr->name_ptr, name_ptr)) {
            return entry_ptr->value_ptr;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** @return The section's command for the key, else its `all`, or NULL. */
const char *_wlmaker_app_keys_section_command(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *section_ptr,
    const char *name_ptr)
{
    const char *value_ptr = _wlmaker_app_keys_section_value(
        app_keys_ptr, section_ptr, name_ptr);
    if (NULL != value_ptr) return value_ptr;
    return _wlmaker_app_keys_section_value(app_keys_ptr, section_ptr, "all");
}

/* ------------------------------------------------------------------------- */
/**
 * @return Whether a `match` line of the section matches. The lines of all the
 *         files count: The user's section of a known name adds patterns.
 */
bool _wlmaker_app_keys_section_matches(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *section_ptr,
    const char *app_id_ptr)
{
    for (bs_dllist_node_t *dlnode_ptr = app_keys_ptr->entries.head_ptr;
         NULL != dlnode_ptr;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        _wlmaker_app_keys_entry_t *entry_ptr = BS_CONTAINER_OF(
            dlnode_ptr, _wlmaker_app_keys_entry_t, dlnode);
        if (0 == strcasecmp(entry_ptr->section_ptr, section_ptr) &&
            0 == strcasecmp(entry_ptr->name_ptr, "match") &&
            _wlmaker_app_keys_matches(entry_ptr->value_ptr, app_id_ptr)) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/** @return Whether one of the comma-separated patterns matches. */
bool _wlmaker_app_keys_matches(
    const char *patterns_ptr,
    const char *app_id_ptr)
{
    while ('\0' != *patterns_ptr) {
        patterns_ptr += strspn(patterns_ptr, ", \t");
        size_t len = strcspn(patterns_ptr, ",");
        size_t trimmed = len;
        while (0 < trimmed && (' ' == patterns_ptr[trimmed - 1] ||
                               '\t' == patterns_ptr[trimmed - 1])) --trimmed;
        if (0 < trimmed) {
            char *pattern_ptr = strndup(patterns_ptr, trimmed);
            if (NULL == pattern_ptr) return false;
            bool matches = 0 == fnmatch(pattern_ptr, app_id_ptr, FNM_CASEFOLD);
            free(pattern_ptr);
            if (matches) return true;
        }
        patterns_ptr += len;
    }
    return false;
}

/* == Unit tests =========================================================== */

static void _wlmaker_app_keys_test_lookup(bs_test_t *test_ptr);
static void _wlmaker_app_keys_test_all(bs_test_t *test_ptr);
static void _wlmaker_app_keys_test_empty(bs_test_t *test_ptr);
static void _wlmaker_app_keys_test_chromium(bs_test_t *test_ptr);

/** Test cases. */
static const bs_test_case_t _wlmaker_app_keys_test_cases[] = {
    { true, "lookup", _wlmaker_app_keys_test_lookup },
    { true, "all", _wlmaker_app_keys_test_all },
    { true, "empty", _wlmaker_app_keys_test_empty },
    { true, "chromium", _wlmaker_app_keys_test_chromium },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmaker_app_keys_test_set = BS_TEST_SET(
    true, "app_keys", _wlmaker_app_keys_test_cases);

/* ------------------------------------------------------------------------- */
/** Verifies the user's file goes before the system's, and the sections. */
void _wlmaker_app_keys_test_lookup(bs_test_t *test_ptr)
{
    bs_test_setenv(test_ptr, "XDG_CONFIG_HOME", "%s",
                   bs_test_data_path(test_ptr, "app_keys/user"));
    bs_test_setenv(test_ptr, "XDG_DATA_DIRS", "/nonexistent:%s",
                   bs_test_data_path(test_ptr, "app_keys/system"));
    wlmaker_app_keys_t *k = wlmaker_app_keys_load();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);

    // No rule for the application, and for the desktop.
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+C", wlmaker_app_keys_lookup(k, "gedit", "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "exec:files", wlmaker_app_keys_lookup(k, NULL, "Open"));
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmaker_app_keys_lookup(k, NULL, "Copy"));
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmaker_app_keys_lookup(k, "gedit", "Nothing"));

    // By pattern, case ignored. What the section lacks is from the default.
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+Shift+C", wlmaker_app_keys_lookup(k, "XTerm", "copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+Shift+C",
        wlmaker_app_keys_lookup(k, "org.some.Terminal.App", "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "F1", wlmaker_app_keys_lookup(k, "xterm", "Help"));

    // The user's file: In a section of its own, and by a known section.
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+Y", wlmaker_app_keys_lookup(k, "myeditor", "Again"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Shift+Insert",
        wlmaker_app_keys_lookup(k, "xterm", "Paste"));
    // The user's patterns add to the system's, for the system's keys, too.
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+Shift+C", wlmaker_app_keys_lookup(k, "foot", "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+Shift+C", wlmaker_app_keys_lookup(k, "myterm", "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Shift+Insert",
        wlmaker_app_keys_lookup(k, "myterm", "Paste"));

    // A long pattern, and a comment after the value.
    char app_id[160];
    memset(app_id, 'a', 150);
    app_id[150] = '\0';
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+Insert", wlmaker_app_keys_lookup(k, app_id, "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Shift+F1", wlmaker_app_keys_lookup(k, app_id, "Help"));
    app_id[10] = '\0';
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+C", wlmaker_app_keys_lookup(k, app_id, "Copy"));

    // Any key.
    BS_TEST_VERIFY_STREQ(
        test_ptr, "native", wlmaker_app_keys_lookup(k, "virt-viewer", "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "none", wlmaker_app_keys_lookup(k, "virt-viewer", "Stop"));
    wlmaker_app_keys_destroy(k);
}

/* ------------------------------------------------------------------------- */
/** `all` applies in `[default]` and `[desktop]`, too. */
void _wlmaker_app_keys_test_all(bs_test_t *test_ptr)
{
    bs_test_setenv(test_ptr, "XDG_CONFIG_HOME", "/nonexistent");
    bs_test_setenv(test_ptr, "XDG_DATA_DIRS", "%s",
                   bs_test_data_path(test_ptr, "app_keys/all"));
    wlmaker_app_keys_t *k = wlmaker_app_keys_load();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);

    // The key named goes first.
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+C", wlmaker_app_keys_lookup(k, "gedit", "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "native", wlmaker_app_keys_lookup(k, "gedit", "Undo"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Ctrl+Shift+C", wlmaker_app_keys_lookup(k, "xterm", "Copy"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "native", wlmaker_app_keys_lookup(k, "xterm", "Paste"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "native", wlmaker_app_keys_lookup(k, "", "Paste"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "exec:files", wlmaker_app_keys_lookup(k, NULL, "Open"));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "none", wlmaker_app_keys_lookup(k, NULL, "Copy"));
    wlmaker_app_keys_destroy(k);
}

/* ------------------------------------------------------------------------- */
/** Without the files, there are no rules. */
void _wlmaker_app_keys_test_empty(bs_test_t *test_ptr)
{
    bs_test_setenv(test_ptr, "XDG_CONFIG_HOME", "/nonexistent");
    bs_test_setenv(test_ptr, "XDG_DATA_DIRS", "/nonexistent");
    wlmaker_app_keys_t *k = wlmaker_app_keys_load();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmaker_app_keys_lookup(k, "xterm", "Copy"));
    BS_TEST_VERIFY_EQ(
        test_ptr, NULL, wlmaker_app_keys_lookup(k, NULL, "Copy"));
    wlmaker_app_keys_destroy(k);
}

/* ------------------------------------------------------------------------- */
/**
 * This test is not a Chromium. A program next to Chromium's resources is,
 * and asking again for the same PID gets a new answer. That part is skipped
 * where programs can't run from the temporary directory (noexec).
 */
void _wlmaker_app_keys_test_chromium(bs_test_t *test_ptr)
{
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_app_keys_is_chromium(0));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_app_keys_is_chromium(getpid()));

    const char *sleep_ptr = "/usr/bin/sleep";
    if (0 != access(sleep_ptr, X_OK)) sleep_ptr = "/bin/sleep";
    const char *tmpdir_ptr = getenv("TMPDIR");
    if (NULL == tmpdir_ptr || '\0' == *tmpdir_ptr) tmpdir_ptr = "/tmp";
    char *dir_ptr = bs_strdupf("%s/wlmaker_app_keys_test_XXXXXX", tmpdir_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, dir_ptr);
    if (NULL == mkdtemp(dir_ptr)) {
        free(dir_ptr);
        BS_TEST_FAIL(test_ptr, "mkdtemp in %s failed", tmpdir_ptr);
        return;
    }
    const char *dir = dir_ptr;
    char *exe_ptr = bs_strdupf("%s/sleep", dir);
    char *pak_ptr = bs_strdupf("%s/chrome_100_percent.pak", dir);
    char *cmd_ptr = bs_strdupf("cp %s %s && touch %s",
                               sleep_ptr, exe_ptr, pak_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, cmd_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, 0, system(cmd_ptr));

    // The pipe closes once the program runs: Then /proc has its executable.
    // If it can't run, the child tells by a byte.
    int fds[2];
    BS_TEST_VERIFY_EQ(test_ptr, 0, pipe2(fds, O_CLOEXEC));
    pid_t pid = fork();
    if (0 == pid) {
        close(fds[0]);
        execl(exe_ptr, "sleep", "30", (char*)NULL);
        if (1 != write(fds[1], "x", 1)) {}
        _exit(127);
    }
    close(fds[1]);
    char c;
    bool ran = true;
    while (0 < read(fds[0], &c, 1)) ran = false;
    close(fds[0]);
    if (ran) {
        BS_TEST_VERIFY_TRUE(test_ptr, wlmaker_app_keys_is_chromium(pid));
        unlink(pak_ptr);
        BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_app_keys_is_chromium(pid));
        kill(pid, SIGKILL);
    } else {
        bs_log(BS_WARNING, "Can't run %s (noexec?): Skipped.", exe_ptr);
    }
    waitpid(pid, NULL, 0);

    unlink(pak_ptr);
    unlink(exe_ptr);
    rmdir(dir);
    free(dir_ptr);
    free(cmd_ptr);
    free(pak_ptr);
    free(exe_ptr);
}

/* == End of app_keys.c ==================================================== */
