/* ========================================================================= */
/**
 * @file dock_control.h
 *
 * Server side of the `wlmaker_dock_control_unstable_v1` protocol: Tells
 * programs what is on the Dock, the Clip and the drawers, and puts or
 * removes dock-apps for them.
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
#ifndef __WLMAKER_DOCK_CONTROL_H__
#define __WLMAKER_DOCK_CONTROL_H__

#include <stdbool.h>

/** Forward definition: Handle. */
typedef struct _wlmaker_dock_control_t wlmaker_dock_control_t;

#include "server.h"

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/** @return The handle, or NULL on error. */
wlmaker_dock_control_t *wlmaker_dock_control_create(
    wlmaker_server_t *server_ptr);

/** Destroys the handle. */
void wlmaker_dock_control_destroy(wlmaker_dock_control_t *dock_control_ptr);

/**
 * Dock-apps or launchers were added, removed or moved: Puts those that were
 * waited for in their slot, and tells the clients, from the idle loop.
 *
 * @param dock_control_ptr    May be NULL.
 */
void wlmaker_dock_control_changed(wlmaker_dock_control_t *dock_control_ptr);

/**
 * @return Whether a program asked for a slot for `name_ptr`, which has not
 *     started yet.
 *
 * @param dock_control_ptr    May be NULL.
 * @param name_ptr
 */
bool wlmaker_dock_control_waits_for(
    wlmaker_dock_control_t *dock_control_ptr,
    const char *name_ptr);

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLMAKER_DOCK_CONTROL_H__ */
/* == End of dock_control.h ================================================ */
