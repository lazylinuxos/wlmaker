/* ========================================================================= */
/**
 * @file gtk_shell.h
 *
 * Server side of GTK's private `gtk_shell1` protocol. It is the only way that
 * GTK 3 tells that a dialog is modal: It has no `xdg_wm_dialog_v1`.
 *
 * Version 1 has all it takes. From version 2 on, GTK expects the compositor to
 * send the edges that can be resized.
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
#ifndef __WLMAKER_GTK_SHELL_H__
#define __WLMAKER_GTK_SHELL_H__

#include <stdbool.h>
#include <wayland-server-core.h>

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/** Creates the global. It lives as long as the display. */
bool wlmaker_gtk_shell_create(struct wl_display *wl_display_ptr);

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLMAKER_GTK_SHELL_H__ */
/* == End of gtk_shell.h =================================================== */
