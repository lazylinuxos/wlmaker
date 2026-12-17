/* ========================================================================= */
/**
 * @file app_keys.h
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
 *
 * Commands for the function keys of some keyboards (Copy, Paste, Undo, Help,
 * ...), by application: What types "Copy" into a terminal is not what types it
 * into an editor.
 *
 * The rules are read from `big-wm/app-keys.conf`, in the XDG data directories,
 * and the user's in the XDG configuration home. Each section has patterns for
 * the windows' application ID (or the class, for X11 windows), and the
 * commands by the key's name:
 *
 *     [terminal]
 *     match = foot, xterm, *terminal*
 *     Copy = Ctrl+Shift+C
 *     Cut = none
 *
 * The first section that matches and has the key wins, the user's before the
 * others. Without any, `[default]` applies. `[desktop]` is for when nothing
 * has the keyboard focus. A panel or launcher in focus has no application ID:
 * It matches `*`, and gets `[default]`. A section of the same name in the
 * user's file adds to the system's: Its keys go first, and its `match` lines
 * add patterns. `all` is for the keys that the section does not name, also in
 * `[default]` and `[desktop]`. A `;` after a blank starts a comment.
 *
 * The files are read at the first AppKey after the key bindings are loaded:
 * Changes apply after ReloadConfiguration.
 *
 * Commands:
 *
 * - A key combo, as for key bindings: "Ctrl+Shift+C".
 * - `none`: Ignores the key.
 * - `native`: Passes the key on to the application.
 * - `exec:` with a shell command.
 */
#ifndef __WLMAKER_APP_KEYS_H__
#define __WLMAKER_APP_KEYS_H__

#include <libbase/libbase.h>
#include <stdbool.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/** Forward declaration: The rules. */
typedef struct _wlmaker_app_keys_t wlmaker_app_keys_t;

/**
 * Loads the rules from the files.
 *
 * @return The rules. May hold no rule, if there are no files. NULL on error.
 */
wlmaker_app_keys_t *wlmaker_app_keys_load(void);

/** Frees the rules. */
void wlmaker_app_keys_destroy(wlmaker_app_keys_t *app_keys_ptr);

/**
 * Looks up the command for a key.
 *
 * @param app_keys_ptr
 * @param app_id_ptr          Application ID of the window, "" for a surface
 *                            that is no window (a panel), or NULL if nothing
 *                            has the keyboard focus: For the desktop.
 * @param name_ptr            Name of the key. Case is ignored.
 *
 * @return The command, or NULL if there's no rule for it.
 */
const char *wlmaker_app_keys_lookup(
    wlmaker_app_keys_t *app_keys_ptr,
    const char *app_id_ptr,
    const char *name_ptr);

/**
 * Tells whether the process is of an application built on Chromium: A browser
 * or an Electron application. These compose accents by their own table, that
 * ignores the locale.
 *
 * @param pid
 *
 * @return true if it is. Also for a process in a sandbox (Flatpak, Snap):
 *         The files are looked up in its own root.
 */
bool wlmaker_app_keys_is_chromium(pid_t pid);

/** Unit test set. */
extern const bs_test_set_t wlmaker_app_keys_test_set;

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLMAKER_APP_KEYS_H__ */
/* == End of app_keys.h ==================================================== */
