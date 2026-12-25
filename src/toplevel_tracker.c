/* ========================================================================= */
/**
 * @file toplevel_tracker.c
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser <kaeser@gubbe.ch>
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

#include "toplevel_tracker.h"

#include <libbase/libbase.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wayland-server-core.h>
#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_output_layout.h>
#undef WLR_USE_UNSTABLE

#include "toolkit/toolkit.h"
#include "toolkit/test.h"

/* == Declarations ========================================================= */

/** State of the toplevel tracker. */
struct wlmaker_toplevel_tracker {
    /** The tracked toplevels. */
    bs_dllist_t               toplevels;

    /** Handle for the `ext-foreign-toplevel-list-v1` protocol. */
    struct wlr_ext_foreign_toplevel_list_v1 *ext_foreign_toplevel_list_ptr;
    /** Handle for `wlr-foreign-toplevel-management-unstable-v1` (docks, taskbars). */
    struct wlr_foreign_toplevel_manager_v1 *wlr_foreign_toplevel_manager_ptr;

    /** The event loop, for @ref idle_wl_event_source_ptr. */
    struct wl_event_loop      *wl_event_loop_ptr;
    /** Updates each toplevel's output. NULL if nothing is pending. */
    struct wl_event_source    *idle_wl_event_source_ptr;

    /** Connects to a `struct wl_display` destroy notification. */
    struct wl_listener        display_destroy_listener;
    /** Listener for `wlr_output_layout::events.change`. */
    struct wl_listener        output_layout_change_listener;
    /** Listener for `wlr_output_layout::events.destroy`. */
    struct wl_listener        output_layout_destroy_listener;
};

/** Handle of one tracked toplevel. */
struct wlmaker_toplevel_tracker_handle {
    /** Back-link to the toplevel tracker. */
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr;
    /** List node, to @ref wlmaker_toplevel_tracker::toplevels. */
    bs_dllist_node_t          dlnode;

    /** Handle for this toplevel for the ext-foreign-toplevel list. */
    struct wlr_ext_foreign_toplevel_handle_v1 *ext_foreign_toplevel_handle_ptr;

    /** The toplevel's title. */
    char                      *title_ptr;
    /** The toplevel's application ID. */
    char                      *app_id_ptr;

    /** The window for this toplevel. */
    wlmtk_window_t            *window_ptr;

    /** Handle for wlr-foreign-toplevel-management. */
    struct wlr_foreign_toplevel_handle_v1 *wlr_handle_ptr;
    /** Listeners for requests from wlr-foreign-toplevel-management clients. */
    struct wl_listener        request_activate_listener;
    /** See above. */
    struct wl_listener        request_minimize_listener;
    /** See above. */
    struct wl_listener        request_close_listener;
    /** Window activation changes, mirrored as the `activated` state. */
    struct wl_listener        window_set_activated_listener;
    /**
     * Window state changes (minimized by the compositor: its button, the
     * Dock's or an application icon's "Hide"), mirrored as `minimized`.
     */
    struct wl_listener        window_state_changed_listener;
    /** Window position changes: It may be on another output. */
    struct wl_listener        window_position_changed_listener;
    /** Window size changes: Its center may be on another output. */
    struct wl_listener        window_size_changed_listener;
};

static void _wlmaker_toplevel_tracker_handle_update_output(
    struct wlmaker_toplevel_tracker_handle *handle_ptr);
static void _wlmaker_toplevel_tracker_handle_request_activate(
    struct wl_listener *listener_ptr, void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_request_minimize(
    struct wl_listener *listener_ptr, void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_request_close(
    struct wl_listener *listener_ptr, void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_window_set_activated(
    struct wl_listener *listener_ptr, void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_window_state_changed(
    struct wl_listener *listener_ptr, void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_window_position_changed(
    struct wl_listener *listener_ptr, void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_window_size_changed(
    struct wl_listener *listener_ptr, void *data_ptr);

static void _wlmaker_toplevel_tracker_destroy(
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr);
static void _wlmaker_toplevel_tracker_handle_display_destroy(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_output_layout_change(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_toplevel_tracker_handle_output_layout_destroy(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_toplevel_tracker_idle_update_outputs(void *data_ptr);

/* == Data ================================================================= */

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
struct wlmaker_toplevel_tracker *wlmaker_toplevel_tracker_create(
    struct wl_display *wl_display_ptr,
    struct wlr_output_layout *wlr_output_layout_ptr)
{
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr = logged_calloc(
        1, sizeof(*toplevel_tracker_ptr));
    if (NULL == toplevel_tracker_ptr) return NULL;
    toplevel_tracker_ptr->wl_event_loop_ptr = wl_display_get_event_loop(
        wl_display_ptr);

    // Note: Will automatically be destroyed when wl_display_ptr destroys.
    toplevel_tracker_ptr->ext_foreign_toplevel_list_ptr =
        wlr_ext_foreign_toplevel_list_v1_create(wl_display_ptr, 1);
    toplevel_tracker_ptr->wlr_foreign_toplevel_manager_ptr =
        wlr_foreign_toplevel_manager_v1_create(wl_display_ptr);

    toplevel_tracker_ptr->display_destroy_listener.notify =
        _wlmaker_toplevel_tracker_handle_display_destroy;
    wl_display_add_destroy_listener(
        wl_display_ptr, &toplevel_tracker_ptr->display_destroy_listener);
    wlmtk_util_connect_listener_signal(
        &wlr_output_layout_ptr->events.change,
        &toplevel_tracker_ptr->output_layout_change_listener,
        _wlmaker_toplevel_tracker_handle_output_layout_change);
    wlmtk_util_connect_listener_signal(
        &wlr_output_layout_ptr->events.destroy,
        &toplevel_tracker_ptr->output_layout_destroy_listener,
        _wlmaker_toplevel_tracker_handle_output_layout_destroy);
    return toplevel_tracker_ptr;
}

/* ------------------------------------------------------------------------- */
struct wlmaker_toplevel_tracker_handle *wlmaker_toplevel_tracker_handle_create(
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr,
    wlmtk_window_t *window_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = logged_calloc(
        1, sizeof(*handle_ptr));
    if (NULL == handle_ptr) return NULL;
    handle_ptr->window_ptr = window_ptr;

    struct wlr_ext_foreign_toplevel_handle_v1_state state = {};
    handle_ptr->ext_foreign_toplevel_handle_ptr =
        wlr_ext_foreign_toplevel_handle_v1_create(
            toplevel_tracker_ptr->ext_foreign_toplevel_list_ptr,
            &state);

    if (NULL != toplevel_tracker_ptr->wlr_foreign_toplevel_manager_ptr) {
        handle_ptr->wlr_handle_ptr = wlr_foreign_toplevel_handle_v1_create(
            toplevel_tracker_ptr->wlr_foreign_toplevel_manager_ptr);
    }
    if (NULL != handle_ptr->wlr_handle_ptr) {
        wlmtk_util_connect_listener_signal(
            &handle_ptr->wlr_handle_ptr->events.request_activate,
            &handle_ptr->request_activate_listener,
            _wlmaker_toplevel_tracker_handle_request_activate);
        wlmtk_util_connect_listener_signal(
            &handle_ptr->wlr_handle_ptr->events.request_minimize,
            &handle_ptr->request_minimize_listener,
            _wlmaker_toplevel_tracker_handle_request_minimize);
        wlmtk_util_connect_listener_signal(
            &handle_ptr->wlr_handle_ptr->events.request_close,
            &handle_ptr->request_close_listener,
            _wlmaker_toplevel_tracker_handle_request_close);
        if (NULL != window_ptr) {
            wlmtk_util_connect_listener_signal(
                &wlmtk_window_events(window_ptr)->set_activated,
                &handle_ptr->window_set_activated_listener,
                _wlmaker_toplevel_tracker_handle_window_set_activated);
            wlmtk_util_connect_listener_signal(
                &wlmtk_window_events(window_ptr)->state_changed,
                &handle_ptr->window_state_changed_listener,
                _wlmaker_toplevel_tracker_handle_window_state_changed);
            wlmtk_util_connect_listener_signal(
                &wlmtk_window_events(window_ptr)->position_changed,
                &handle_ptr->window_position_changed_listener,
                _wlmaker_toplevel_tracker_handle_window_position_changed);
            wlmtk_util_connect_listener_signal(
                &wlmtk_window_events(window_ptr)->size_changed,
                &handle_ptr->window_size_changed_listener,
                _wlmaker_toplevel_tracker_handle_window_size_changed);
        }
    }

    bs_dllist_push_back(
        &toplevel_tracker_ptr->toplevels,
        &handle_ptr->dlnode);
    handle_ptr->toplevel_tracker_ptr = toplevel_tracker_ptr;
    return handle_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_toplevel_tracker_handle_destroy(
    struct wlmaker_toplevel_tracker_handle *handle_ptr)
{
    if (NULL != handle_ptr->wlr_handle_ptr) {
        wlmtk_util_disconnect_listener(&handle_ptr->request_activate_listener);
        wlmtk_util_disconnect_listener(&handle_ptr->request_minimize_listener);
        wlmtk_util_disconnect_listener(&handle_ptr->request_close_listener);
        if (NULL != handle_ptr->window_ptr) {
            wlmtk_util_disconnect_listener(
                &handle_ptr->window_set_activated_listener);
            wlmtk_util_disconnect_listener(
                &handle_ptr->window_state_changed_listener);
            wlmtk_util_disconnect_listener(
                &handle_ptr->window_position_changed_listener);
            wlmtk_util_disconnect_listener(
                &handle_ptr->window_size_changed_listener);
        }
        wlr_foreign_toplevel_handle_v1_destroy(handle_ptr->wlr_handle_ptr);
        handle_ptr->wlr_handle_ptr = NULL;
    }
    if (NULL != handle_ptr->ext_foreign_toplevel_handle_ptr) {
        wlr_ext_foreign_toplevel_handle_v1_destroy(
            handle_ptr->ext_foreign_toplevel_handle_ptr);
        handle_ptr->ext_foreign_toplevel_handle_ptr = NULL;
    }

    if (NULL != handle_ptr->toplevel_tracker_ptr) {
        bs_dllist_remove(
            &handle_ptr->toplevel_tracker_ptr->toplevels,
            &handle_ptr->dlnode);
        handle_ptr->toplevel_tracker_ptr = NULL;
    }

    if (NULL != handle_ptr->title_ptr) {
        free(handle_ptr->title_ptr);
        handle_ptr->title_ptr = NULL;
    }
    if (NULL != handle_ptr->app_id_ptr) {
        free(handle_ptr->app_id_ptr);
        handle_ptr->app_id_ptr = NULL;
    }

    free(handle_ptr);
}

/* ------------------------------------------------------------------------- */
bool wlmaker_toplevel_tracker_handle_set_title(
    struct wlmaker_toplevel_tracker_handle *handle_ptr,
    const char *title_ptr)
{
    char *copied_title_ptr = NULL;
    if (NULL != title_ptr) {
        copied_title_ptr = logged_strdup(title_ptr);
        if (NULL == copied_title_ptr) return false;
    }

    if (NULL != handle_ptr->title_ptr) {
        free(handle_ptr->title_ptr);
    }
    handle_ptr->title_ptr = copied_title_ptr;

    if (NULL != handle_ptr->ext_foreign_toplevel_handle_ptr) {
        struct wlr_ext_foreign_toplevel_handle_v1_state state = {
            .title = handle_ptr->title_ptr,
            .app_id = handle_ptr->app_id_ptr
        };
        wlr_ext_foreign_toplevel_handle_v1_update_state(
            handle_ptr->ext_foreign_toplevel_handle_ptr, &state);
    }
    if (NULL != handle_ptr->wlr_handle_ptr && NULL != handle_ptr->title_ptr) {
        wlr_foreign_toplevel_handle_v1_set_title(
            handle_ptr->wlr_handle_ptr, handle_ptr->title_ptr);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
bool wlmaker_toplevel_tracker_handle_set_app_id(
    struct wlmaker_toplevel_tracker_handle *handle_ptr,
    const char *app_id_ptr)
{
    char *copied_app_id_ptr = NULL;
    if (NULL != app_id_ptr) {
        copied_app_id_ptr = logged_strdup(app_id_ptr);
        if (NULL == copied_app_id_ptr) return false;
    }

    if (NULL != handle_ptr->app_id_ptr) {
        free(handle_ptr->app_id_ptr);
    }
    handle_ptr->app_id_ptr = copied_app_id_ptr;

    if (NULL != handle_ptr->ext_foreign_toplevel_handle_ptr) {
        struct wlr_ext_foreign_toplevel_handle_v1_state state = {
            .title = handle_ptr->title_ptr,
            .app_id = handle_ptr->app_id_ptr
        };
        wlr_ext_foreign_toplevel_handle_v1_update_state(
            handle_ptr->ext_foreign_toplevel_handle_ptr, &state);
    }
    if (NULL != handle_ptr->wlr_handle_ptr && NULL != handle_ptr->app_id_ptr) {
        wlr_foreign_toplevel_handle_v1_set_app_id(
            handle_ptr->wlr_handle_ptr, handle_ptr->app_id_ptr);
    }
    return true;
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/**
 * Tells the clients which output the window is on: The one holding its center.
 *
 * A window that is not mapped, or without any output left, is on none.
 */
void _wlmaker_toplevel_tracker_handle_update_output(
    struct wlmaker_toplevel_tracker_handle *handle_ptr)
{
    if (NULL == handle_ptr->window_ptr || NULL == handle_ptr->wlr_handle_ptr) {
        return;
    }

    // The workspace may still be bound to an output that is being destroyed.
    // Only one of the layout can be entered.
    struct wlr_output *wlr_output_ptr = NULL;
    wlmtk_workspace_t *workspace_ptr = wlmtk_window_get_workspace(
        handle_ptr->window_ptr);
    if (NULL != workspace_ptr) {
        struct wlr_output *window_output_ptr = wlmtk_window_get_wlr_output(
            handle_ptr->window_ptr);
        struct wlr_output_layout_output *olo_ptr;
        wl_list_for_each(
            olo_ptr,
            &wlmtk_workspace_get_wlr_output_layout(workspace_ptr)->outputs,
            link) {
            if (olo_ptr->output == window_output_ptr) {
                wlr_output_ptr = window_output_ptr;
            }
        }
    }

    bool entered = false;
    struct wlr_foreign_toplevel_handle_v1_output *o_ptr, *tmp_ptr;
    wl_list_for_each_safe(
        o_ptr, tmp_ptr, &handle_ptr->wlr_handle_ptr->outputs, link) {
        if (o_ptr->output == wlr_output_ptr) {
            entered = true;
        } else {
            wlr_foreign_toplevel_handle_v1_output_leave(
                handle_ptr->wlr_handle_ptr, o_ptr->output);
        }
    }
    if (!entered && NULL != wlr_output_ptr) {
        wlr_foreign_toplevel_handle_v1_output_enter(
            handle_ptr->wlr_handle_ptr, wlr_output_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/** Handles `request_activate`: raises and activates, restoring if minimized. */
void _wlmaker_toplevel_tracker_handle_request_activate(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
        listener_ptr, struct wlmaker_toplevel_tracker_handle,
        request_activate_listener);
    if (NULL == handle_ptr->window_ptr) return;
    wlmtk_workspace_t *workspace_ptr = wlmtk_window_get_workspace(
        handle_ptr->window_ptr);
    if (NULL == workspace_ptr) return;
    wlmtk_workspace_raise_window(workspace_ptr, handle_ptr->window_ptr);
    wlmtk_workspace_activate_window(workspace_ptr, handle_ptr->window_ptr);
    wlr_foreign_toplevel_handle_v1_set_minimized(handle_ptr->wlr_handle_ptr, false);
}

/* ------------------------------------------------------------------------- */
/** Handles `request_minimize` (set_minimized / unset_minimized). */
void _wlmaker_toplevel_tracker_handle_request_minimize(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
        listener_ptr, struct wlmaker_toplevel_tracker_handle,
        request_minimize_listener);
    struct wlr_foreign_toplevel_handle_v1_minimized_event *event_ptr = data_ptr;
    if (NULL == handle_ptr->window_ptr) return;
    if (event_ptr->minimized) {
        wlmtk_window_request_minimize(handle_ptr->window_ptr);
    } else {
        wlmtk_workspace_t *workspace_ptr = wlmtk_window_get_workspace(
            handle_ptr->window_ptr);
        if (NULL != workspace_ptr) {
            wlmtk_workspace_raise_window(workspace_ptr, handle_ptr->window_ptr);
        }
    }
    wlr_foreign_toplevel_handle_v1_set_minimized(
        handle_ptr->wlr_handle_ptr, event_ptr->minimized);
}

/* ------------------------------------------------------------------------- */
/** Handles `request_close`. */
void _wlmaker_toplevel_tracker_handle_request_close(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
        listener_ptr, struct wlmaker_toplevel_tracker_handle,
        request_close_listener);
    if (NULL != handle_ptr->window_ptr) {
        wlmtk_window_request_close(handle_ptr->window_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/** Mirrors the window's minimized state as the handle's `minimized`. */
void _wlmaker_toplevel_tracker_handle_window_state_changed(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
        listener_ptr, struct wlmaker_toplevel_tracker_handle,
        window_state_changed_listener);
    wlr_foreign_toplevel_handle_v1_set_minimized(
        handle_ptr->wlr_handle_ptr,
        wlmtk_window_is_minimized(handle_ptr->window_ptr));
    // Also when the window is mapped, unmapped or changes the workspace.
    _wlmaker_toplevel_tracker_handle_update_output(handle_ptr);
}

/* ------------------------------------------------------------------------- */
/** The window moved. */
void _wlmaker_toplevel_tracker_handle_window_position_changed(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
        listener_ptr, struct wlmaker_toplevel_tracker_handle,
        window_position_changed_listener);
    _wlmaker_toplevel_tracker_handle_update_output(handle_ptr);
}

/* ------------------------------------------------------------------------- */
/** The window has another size. */
void _wlmaker_toplevel_tracker_handle_window_size_changed(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
        listener_ptr, struct wlmaker_toplevel_tracker_handle,
        window_size_changed_listener);
    _wlmaker_toplevel_tracker_handle_update_output(handle_ptr);
}

/* ------------------------------------------------------------------------- */
/** Mirrors the window's activation into the `activated` state. */
void _wlmaker_toplevel_tracker_handle_window_set_activated(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
        listener_ptr, struct wlmaker_toplevel_tracker_handle,
        window_set_activated_listener);
    bool activated = wlmtk_window_is_activated(handle_ptr->window_ptr);
    if (activated) {
        wlr_foreign_toplevel_handle_v1_set_minimized(
            handle_ptr->wlr_handle_ptr, false);
    }
    wlr_foreign_toplevel_handle_v1_set_activated(
        handle_ptr->wlr_handle_ptr, activated);
}

/* ------------------------------------------------------------------------- */
/** Destroys the toplevel tracker. */
void _wlmaker_toplevel_tracker_destroy(
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr)
{
    if (NULL != toplevel_tracker_ptr->idle_wl_event_source_ptr) {
        wl_event_source_remove(toplevel_tracker_ptr->idle_wl_event_source_ptr);
        toplevel_tracker_ptr->idle_wl_event_source_ptr = NULL;
    }
    wlmtk_util_disconnect_listener(
        &toplevel_tracker_ptr->output_layout_destroy_listener);
    wlmtk_util_disconnect_listener(
        &toplevel_tracker_ptr->output_layout_change_listener);
    wlmtk_util_disconnect_listener(
        &toplevel_tracker_ptr->display_destroy_listener);

    free(toplevel_tracker_ptr);
}

/* ------------------------------------------------------------------------- */
/** wl_display destroy handler. Call @ref _wlmaker_toplevel_tracker_destroy. */
void _wlmaker_toplevel_tracker_handle_display_destroy(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
     struct wlmaker_toplevel_tracker *toplevel_tracker_ptr = BS_CONTAINER_OF(
        listener_ptr,
        struct wlmaker_toplevel_tracker,
        display_destroy_listener);
    _wlmaker_toplevel_tracker_destroy(toplevel_tracker_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * An output came, left or moved: The windows may be on another one, once the
 * workspaces followed the change too.
 */
void _wlmaker_toplevel_tracker_handle_output_layout_change(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr = BS_CONTAINER_OF(
        listener_ptr,
        struct wlmaker_toplevel_tracker,
        output_layout_change_listener);
    if (NULL != toplevel_tracker_ptr->idle_wl_event_source_ptr) return;
    toplevel_tracker_ptr->idle_wl_event_source_ptr = wl_event_loop_add_idle(
        toplevel_tracker_ptr->wl_event_loop_ptr,
        _wlmaker_toplevel_tracker_idle_update_outputs,
        toplevel_tracker_ptr);
}

/* ------------------------------------------------------------------------- */
/** Updates the output of each toplevel. */
void _wlmaker_toplevel_tracker_idle_update_outputs(void *data_ptr)
{
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr = data_ptr;
    toplevel_tracker_ptr->idle_wl_event_source_ptr = NULL;
    for (bs_dllist_node_t *dlnode_ptr = toplevel_tracker_ptr->toplevels.head_ptr;
         NULL != dlnode_ptr;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        _wlmaker_toplevel_tracker_handle_update_output(
            BS_CONTAINER_OF(
                dlnode_ptr, struct wlmaker_toplevel_tracker_handle, dlnode));
    }
}

/* ------------------------------------------------------------------------- */
/** The layout goes first when the display is destroyed. */
void _wlmaker_toplevel_tracker_handle_output_layout_destroy(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr = BS_CONTAINER_OF(
        listener_ptr,
        struct wlmaker_toplevel_tracker,
        output_layout_destroy_listener);
    wlmtk_util_disconnect_listener(
        &toplevel_tracker_ptr->output_layout_destroy_listener);
    wlmtk_util_disconnect_listener(
        &toplevel_tracker_ptr->output_layout_change_listener);
}

/* ------------------------------------------------------------------------- */
size_t wlmaker_toplevel_tracker_for_each_app_window(
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr,
    const char *app_id_ptr,
    wlmaker_toplevel_tracker_window_callback_t callback,
    void *ud_ptr)
{
    if (NULL == toplevel_tracker_ptr || NULL == app_id_ptr ||
        '\0' == *app_id_ptr) return 0;
    size_t windows = 0;
    bs_dllist_node_t *dlnode_ptr = toplevel_tracker_ptr->toplevels.head_ptr;
    while (NULL != dlnode_ptr) {
        struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
            dlnode_ptr, struct wlmaker_toplevel_tracker_handle, dlnode);
        // The callback may close the window: Step ahead first.
        dlnode_ptr = dlnode_ptr->next_ptr;
        if (NULL == handle_ptr->window_ptr ||
            NULL == handle_ptr->app_id_ptr ||
            0 != strcasecmp(handle_ptr->app_id_ptr, app_id_ptr)) continue;
        ++windows;
        if (NULL != callback) callback(handle_ptr->window_ptr, ud_ptr);
    }
    return windows;
}

/* ------------------------------------------------------------------------- */
size_t wlmaker_toplevel_tracker_for_each_window(
    struct wlmaker_toplevel_tracker *toplevel_tracker_ptr,
    wlmaker_toplevel_tracker_any_window_callback_t callback,
    void *ud_ptr)
{
    if (NULL == toplevel_tracker_ptr) return 0;
    size_t windows = 0;
    bs_dllist_node_t *dlnode_ptr = toplevel_tracker_ptr->toplevels.head_ptr;
    while (NULL != dlnode_ptr) {
        struct wlmaker_toplevel_tracker_handle *handle_ptr = BS_CONTAINER_OF(
            dlnode_ptr, struct wlmaker_toplevel_tracker_handle, dlnode);
        // The callback may close the window: Step ahead first.
        dlnode_ptr = dlnode_ptr->next_ptr;
        if (NULL == handle_ptr->window_ptr) continue;
        ++windows;
        if (NULL != callback) {
            callback(handle_ptr->window_ptr, handle_ptr->app_id_ptr, ud_ptr);
        }
    }
    return windows;
}

/* == Unit Tests =========================================================== */

static void _wlmaker_toplevel_tracker_test_handle(bs_test_t *test_ptr);
static void _wlmaker_toplevel_tracker_test_app_windows(bs_test_t *test_ptr);
static void _wlmaker_toplevel_tracker_test_output(bs_test_t *test_ptr);

/** Unit test cases. */
const bs_test_case_t _wlmaker_toplevel_tracker_test_cases[] = {
    { true, "handle", _wlmaker_toplevel_tracker_test_handle },
    { true, "app_windows", _wlmaker_toplevel_tracker_test_app_windows },
    { true, "output", _wlmaker_toplevel_tracker_test_output },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmaker_toplevel_tracker_test_set = BS_TEST_SET(
    true, "toplevel_tracker", _wlmaker_toplevel_tracker_test_cases);


/* ------------------------------------------------------------------------- */
/** Tests handle basic functionality. */
void _wlmaker_toplevel_tracker_test_handle(bs_test_t *test_ptr)
{
    struct wlmaker_toplevel_tracker_handle *h = logged_calloc(1, sizeof(*h));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, h);

    wlmaker_toplevel_tracker_handle_set_title(h, "title0");
    wlmaker_toplevel_tracker_handle_set_title(h, NULL);
    wlmaker_toplevel_tracker_handle_set_title(h, "title1");

    wlmaker_toplevel_tracker_handle_set_app_id(h, "app_id0");
    wlmaker_toplevel_tracker_handle_set_app_id(h, NULL);
    wlmaker_toplevel_tracker_handle_set_app_id(h, "app_id1");

    wlmaker_toplevel_tracker_handle_destroy(h);
}

/* ------------------------------------------------------------------------- */
/** Counts calls, for the test. */
static void _test_count_window(__UNUSED__ wlmtk_window_t *w, void *ud_ptr)
{
    ++*(int*)ud_ptr;
}

/** Counts the windows of "firefox", for the test. */
static void _test_count_firefox(
    __UNUSED__ wlmtk_window_t *w,
    const char *app_id_ptr,
    void *ud_ptr)
{
    if (NULL != app_id_ptr && 0 == strcmp(app_id_ptr, "firefox")) {
        ++*(int*)ud_ptr;
    }
}

/** Tests finding the windows of an application by app ID. */
void _wlmaker_toplevel_tracker_test_app_windows(bs_test_t *test_ptr)
{
    struct wlmaker_toplevel_tracker tracker = {};
    struct wlmaker_toplevel_tracker_handle h[3] = {};
    // Not dereferenced: Just to tell them apart.
    int windows[3];
    const char *app_ids[3] = { "firefox", "thunar", "firefox" };
    for (int i = 0; i < 3; ++i) {
        h[i].window_ptr = (wlmtk_window_t*)&windows[i];
        h[i].app_id_ptr = (char*)app_ids[i];
        bs_dllist_push_back(&tracker.toplevels, &h[i].dlnode);
    }
    int calls = 0;
    BS_TEST_VERIFY_EQ(test_ptr, 2, wlmaker_toplevel_tracker_for_each_app_window(
                          &tracker, "firefox", _test_count_window, &calls));
    BS_TEST_VERIFY_EQ(test_ptr, 2, calls);
    BS_TEST_VERIFY_EQ(test_ptr, 1, wlmaker_toplevel_tracker_for_each_app_window(
                          &tracker, "thunar", NULL, NULL));
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmaker_toplevel_tracker_for_each_app_window(
                          &tracker, "", NULL, NULL));
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmaker_toplevel_tracker_for_each_app_window(
                          &tracker, NULL, NULL, NULL));

    // All windows, with their app IDs (a window without one too).
    h[1].app_id_ptr = NULL;
    int firefox = 0;
    BS_TEST_VERIFY_EQ(test_ptr, 3, wlmaker_toplevel_tracker_for_each_window(
                          &tracker, _test_count_firefox, &firefox));
    BS_TEST_VERIFY_EQ(test_ptr, 2, firefox);
    BS_TEST_VERIFY_EQ(test_ptr, 0, wlmaker_toplevel_tracker_for_each_window(
                          NULL, _test_count_firefox, &firefox));
}

/* ------------------------------------------------------------------------- */
/** Returns the only output the toplevel is on. NULL if on none or several. */
static struct wlr_output *_test_output(
    struct wlmaker_toplevel_tracker_handle *handle_ptr)
{
    struct wl_list *outputs_ptr = &handle_ptr->wlr_handle_ptr->outputs;
    if (1 != wl_list_length(outputs_ptr)) return NULL;
    struct wlr_foreign_toplevel_handle_v1_output *o_ptr = BS_CONTAINER_OF(
        outputs_ptr->next, struct wlr_foreign_toplevel_handle_v1_output, link);
    return o_ptr->output;
}

/** Tests that the toplevel follows the output holding the window's center. */
void _wlmaker_toplevel_tracker_test_output(bs_test_t *test_ptr)
{
    struct wl_display *display_ptr = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, display_ptr);
    struct wlr_output_layout *layout_ptr = wlr_output_layout_create(
        display_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, layout_ptr);
    struct wlr_output o1 = { .width = 1000, .height = 800, .scale = 1 };
    wlmtk_test_wlr_output_init(&o1);
    wlr_output_layout_add(layout_ptr, &o1, 0, 0);
    struct wlr_output o2 = { .width = 1000, .height = 800, .scale = 1 };
    wlmtk_test_wlr_output_init(&o2);
    wlr_output_layout_add(layout_ptr, &o2, 1000, 0);

    struct wlmaker_toplevel_tracker *tracker_ptr =
        wlmaker_toplevel_tracker_create(display_ptr, layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, tracker_ptr);
    struct wlmtk_tile_style ts = {};
    wlmtk_workspace_t *ws_ptr = wlmtk_workspace_create(layout_ptr, "t", &ts);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ws_ptr);
    wlmtk_workspace_enable(ws_ptr, true);
    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    wlmtk_window_t *w = wlmtk_test_window_create(&fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, w);
    wlmtk_fake_element_set_dimensions(fe_ptr, 200, 100);

    struct wlmaker_toplevel_tracker_handle *h =
        wlmaker_toplevel_tracker_handle_create(tracker_ptr, w);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, h);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, _test_output(h));

    // Mapped, then moved: The center decides, not the corner.
    wlmtk_workspace_map_window(ws_ptr, w);
    wlmtk_workspace_set_window_position(ws_ptr, w, 850, 10);
    BS_TEST_VERIFY_EQ(test_ptr, &o1, _test_output(h));
    wlmtk_workspace_set_window_position(ws_ptr, w, 950, 10);
    BS_TEST_VERIFY_EQ(test_ptr, &o2, _test_output(h));

    // Resized at the right edge: Same position, other center.
    wlmtk_fake_element_set_dimensions(fe_ptr, 60, 100);
    wlmtk_window_commit_size(w, 60, 100);
    BS_TEST_VERIFY_EQ(test_ptr, &o1, _test_output(h));
    wlmtk_fake_element_set_dimensions(fe_ptr, 200, 100);
    wlmtk_window_commit_size(w, 200, 100);
    BS_TEST_VERIFY_EQ(test_ptr, &o2, _test_output(h));

    // The output leaves, also when it is the one preferred, and comes back.
    struct wl_event_loop *loop_ptr = wl_display_get_event_loop(display_ptr);
    wlr_output_layout_remove(layout_ptr, &o2);
    wl_event_loop_dispatch_idle(loop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, &o1, _test_output(h));
    wlr_output_layout_add(layout_ptr, &o2, 1000, 0);
    wlmtk_window_set_preferred_wlr_output(w, &o2);
    wl_event_loop_dispatch_idle(loop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, &o2, _test_output(h));
    wlr_output_layout_remove(layout_ptr, &o2);
    wl_event_loop_dispatch_idle(loop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, &o1, _test_output(h));

    // No output at all, then one.
    wlr_output_layout_remove(layout_ptr, &o1);
    wl_event_loop_dispatch_idle(loop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, _test_output(h));
    wlr_output_layout_add(layout_ptr, &o1, 0, 0);
    wl_event_loop_dispatch_idle(loop_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, &o1, _test_output(h));

    wlmtk_workspace_unmap_window(ws_ptr, w);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, _test_output(h));

    wlmaker_toplevel_tracker_handle_destroy(h);
    wlmtk_window_destroy(w);
    wlmtk_element_destroy(&fe_ptr->element);
    wlmtk_workspace_destroy(ws_ptr);
    wl_display_destroy(display_ptr);
}

/* == End of toplevel_tracker.c ============================================ */
