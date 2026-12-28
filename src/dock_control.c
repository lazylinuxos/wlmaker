/* ========================================================================= */
/**
 * @file dock_control.c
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
#include "dock_control.h"

#include <libbase/libbase.h>
#include <libbase/plist.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <wayland-server-core.h>

#include "clip.h"
#include "clip_grid.h"
#include "dock_launchers.h"
#include "dockapps.h"
#include "icon_manager.h"
#include "tile_drag.h"
#include "toolkit/toolkit.h"
#include "wlmaker-dock-control-unstable-v1-server-protocol.h"

/* == Declarations ========================================================= */

/** Most dock-apps waited for: More than a Dock and a Clip hold. */
#define _WLMAKER_DOCK_CONTROL_MAX_WAITING 64

/** Lanes and slots: More than fit on any output. */
#define _WLMAKER_DOCK_CONTROL_MAX_CELL 1024

/** A dock-app that is not running yet, and its slot. */
typedef struct {
    /** Node of @ref wlmaker_dock_control_t::waiting. */
    bs_dllist_node_t          dlnode;
    /** Name of the dock-app. */
    char                      *name_ptr;
    /** Where it goes: @ref WLMAKER_COLUMN_CLIP or _DOCK. */
    int                       column;
    /** The cell there. A negative slot: The first free one. */
    wlmaker_clip_cell_t       cell;
} wlmaker_dock_control_waiting_t;

/** State of the dock control. */
struct _wlmaker_dock_control_t {
    /** Back-link. */
    wlmaker_server_t          *server_ptr;
    /** The global. */
    struct wl_global          *wl_global_ptr;
    /** Resources of the clients, linked by `wl_resource_get_link`. */
    struct wl_list            resources;
    /** Elements of @ref wlmaker_dock_control_waiting_t. */
    bs_dllist_t               waiting;
    /** Set while a change is to be handled. */
    struct wl_event_source    *idle_source_ptr;
};

static void _wlmaker_dock_control_bind(
    struct wl_client *wl_client_ptr,
    void *data_ptr,
    uint32_t version,
    uint32_t id);
static void _wlmaker_dock_control_resource_destroy(
    struct wl_resource *wl_resource_ptr);
static void _wlmaker_dock_control_handle_destroy(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr);
static void _wlmaker_dock_control_handle_put(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    const char *name_ptr,
    uint32_t place,
    int32_t lane,
    int32_t slot);
static void _wlmaker_dock_control_handle_remove(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    const char *name_ptr);
static void _wlmaker_dock_control_handle_idle(void *ud_ptr);
static void _wlmaker_dock_control_send(
    wlmaker_dock_control_t *dock_control_ptr,
    struct wl_resource *wl_resource_ptr);
static wlmtk_tile_t *_wlmaker_dock_control_find(
    wlmaker_dock_control_t *dock_control_ptr,
    const char *name_ptr);
static wlmaker_dock_control_waiting_t *_wlmaker_dock_control_find_waiting(
    wlmaker_dock_control_t *dock_control_ptr,
    const char *name_ptr);
static void _wlmaker_dock_control_forget(
    wlmaker_dock_control_t *dock_control_ptr,
    wlmaker_dock_control_waiting_t *waiting_ptr);
static bool _wlmaker_dock_control_put(
    wlmaker_dock_control_t *dock_control_ptr,
    wlmtk_tile_t *tile_ptr,
    int column,
    wlmaker_clip_cell_t cell);

/* == Data ================================================================= */

/** Implementation of the requests. */
static const struct zwlmaker_dock_control_v1_interface
_wlmaker_dock_control_implementation = {
    .destroy = _wlmaker_dock_control_handle_destroy,
    .put = _wlmaker_dock_control_handle_put,
    .remove = _wlmaker_dock_control_handle_remove,
};

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmaker_dock_control_t *wlmaker_dock_control_create(
    wlmaker_server_t *server_ptr)
{
    wlmaker_dock_control_t *dock_control_ptr = logged_calloc(
        1, sizeof(wlmaker_dock_control_t));
    if (NULL == dock_control_ptr) return NULL;
    dock_control_ptr->server_ptr = server_ptr;
    wl_list_init(&dock_control_ptr->resources);
    dock_control_ptr->wl_global_ptr = wl_global_create(
        server_ptr->wl_display_ptr,
        &zwlmaker_dock_control_v1_interface,
        2,
        dock_control_ptr,
        _wlmaker_dock_control_bind);
    if (NULL == dock_control_ptr->wl_global_ptr) {
        bs_log(BS_ERROR, "Failed wl_global_create");
        wlmaker_dock_control_destroy(dock_control_ptr);
        return NULL;
    }
    return dock_control_ptr;
}

/* ------------------------------------------------------------------------- */
void wlmaker_dock_control_destroy(wlmaker_dock_control_t *dock_control_ptr)
{
    struct wl_resource *wl_resource_ptr, *next_ptr;
    wl_resource_for_each_safe(wl_resource_ptr, next_ptr,
                              &dock_control_ptr->resources) {
        wl_resource_set_user_data(wl_resource_ptr, NULL);
        wl_list_remove(wl_resource_get_link(wl_resource_ptr));
        wl_list_init(wl_resource_get_link(wl_resource_ptr));
    }
    while (NULL != dock_control_ptr->waiting.head_ptr) {
        _wlmaker_dock_control_forget(
            dock_control_ptr,
            BS_CONTAINER_OF(dock_control_ptr->waiting.head_ptr,
                            wlmaker_dock_control_waiting_t, dlnode));
    }
    if (NULL != dock_control_ptr->idle_source_ptr) {
        wl_event_source_remove(dock_control_ptr->idle_source_ptr);
        dock_control_ptr->idle_source_ptr = NULL;
    }
    if (NULL != dock_control_ptr->wl_global_ptr) {
        wl_global_destroy(dock_control_ptr->wl_global_ptr);
        dock_control_ptr->wl_global_ptr = NULL;
    }
    free(dock_control_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmaker_dock_control_changed(wlmaker_dock_control_t *dock_control_ptr)
{
    if (NULL == dock_control_ptr ||
        NULL != dock_control_ptr->idle_source_ptr ||
        (wl_list_empty(&dock_control_ptr->resources) &&
         bs_dllist_empty(&dock_control_ptr->waiting))) return;
    dock_control_ptr->idle_source_ptr = wl_event_loop_add_idle(
        wl_display_get_event_loop(
            dock_control_ptr->server_ptr->wl_display_ptr),
        _wlmaker_dock_control_handle_idle,
        dock_control_ptr);
}

/* ------------------------------------------------------------------------- */
bool wlmaker_dock_control_waits_for(
    wlmaker_dock_control_t *dock_control_ptr,
    const char *name_ptr)
{
    return NULL != dock_control_ptr && NULL !=
        _wlmaker_dock_control_find_waiting(dock_control_ptr, name_ptr);
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Binds the global for the client, and tells it what is there. */
void _wlmaker_dock_control_bind(
    struct wl_client *wl_client_ptr,
    void *data_ptr,
    uint32_t version,
    uint32_t id)
{
    wlmaker_dock_control_t *dock_control_ptr = data_ptr;
    struct wl_resource *wl_resource_ptr = wl_resource_create(
        wl_client_ptr, &zwlmaker_dock_control_v1_interface, version, id);
    if (NULL == wl_resource_ptr) {
        wl_client_post_no_memory(wl_client_ptr);
        return;
    }
    wl_resource_set_implementation(
        wl_resource_ptr,
        &_wlmaker_dock_control_implementation,
        dock_control_ptr,
        _wlmaker_dock_control_resource_destroy);
    wl_list_insert(&dock_control_ptr->resources,
                   wl_resource_get_link(wl_resource_ptr));
    _wlmaker_dock_control_send(dock_control_ptr, wl_resource_ptr);
}

/* ------------------------------------------------------------------------- */
/** Destructor of the resource. */
void _wlmaker_dock_control_resource_destroy(
    struct wl_resource *wl_resource_ptr)
{
    wl_list_remove(wl_resource_get_link(wl_resource_ptr));
}

/* ------------------------------------------------------------------------- */
/** Implements `destroy`. */
void _wlmaker_dock_control_handle_destroy(
    __UNUSED__ struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr)
{
    wl_resource_destroy(wl_resource_ptr);
}

/* ------------------------------------------------------------------------- */
/** Implements `put`. */
void _wlmaker_dock_control_handle_put(
    __UNUSED__ struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    const char *name_ptr,
    uint32_t place,
    int32_t lane,
    int32_t slot)
{
    wlmaker_dock_control_t *dock_control_ptr = wl_resource_get_user_data(
        wl_resource_ptr);
    if (NULL == dock_control_ptr) return;
    wlmaker_server_t *server_ptr = dock_control_ptr->server_ptr;
    int column = ZWLMAKER_DOCK_CONTROL_V1_PLACE_DOCK == place ?
        WLMAKER_COLUMN_DOCK : WLMAKER_COLUMN_CLIP;
    wlmaker_clip_cell_t cell = { .lane = lane, .slot = slot };

    if (NULL == wlmaker_clip_dockapps_id(server_ptr, column) ||
        ZWLMAKER_DOCK_CONTROL_V1_PLACE_DRAWER <= place ||
        0 > lane || _WLMAKER_DOCK_CONTROL_MAX_CELL <= lane ||
        _WLMAKER_DOCK_CONTROL_MAX_CELL <= slot) {
        zwlmaker_dock_control_v1_send_result(
            wl_resource_ptr, ZWLMAKER_DOCK_CONTROL_V1_CODE_FULL);
        return;
    }
    if (NULL != server_ptr->tile_drag_ptr) {
        zwlmaker_dock_control_v1_send_result(
            wl_resource_ptr, ZWLMAKER_DOCK_CONTROL_V1_CODE_BUSY);
        return;
    }
    wlmaker_dock_control_waiting_t *waiting_ptr =
        _wlmaker_dock_control_find_waiting(dock_control_ptr, name_ptr);
    if (NULL != waiting_ptr) {
        _wlmaker_dock_control_forget(dock_control_ptr, waiting_ptr);
    }

    wlmtk_tile_t *tile_ptr = _wlmaker_dock_control_find(
        dock_control_ptr, name_ptr);
    if (NULL != tile_ptr) {
        bool put = _wlmaker_dock_control_put(
            dock_control_ptr, tile_ptr, column, cell);
        zwlmaker_dock_control_v1_send_result(
            wl_resource_ptr,
            put ? ZWLMAKER_DOCK_CONTROL_V1_CODE_OK :
            ZWLMAKER_DOCK_CONTROL_V1_CODE_FULL);
        return;
    }

    if (_WLMAKER_DOCK_CONTROL_MAX_WAITING <=
        bs_dllist_size(&dock_control_ptr->waiting)) {
        zwlmaker_dock_control_v1_send_result(
            wl_resource_ptr, ZWLMAKER_DOCK_CONTROL_V1_CODE_FULL);
        return;
    }
    waiting_ptr = logged_calloc(1, sizeof(wlmaker_dock_control_waiting_t));
    if (NULL != waiting_ptr) waiting_ptr->name_ptr = logged_strdup(name_ptr);
    if (NULL == waiting_ptr || NULL == waiting_ptr->name_ptr) {
        if (NULL != waiting_ptr) free(waiting_ptr);
        wl_resource_post_no_memory(wl_resource_ptr);
        return;
    }
    waiting_ptr->column = column;
    waiting_ptr->cell = cell;
    bs_dllist_push_back(&dock_control_ptr->waiting, &waiting_ptr->dlnode);
    zwlmaker_dock_control_v1_send_result(
        wl_resource_ptr, ZWLMAKER_DOCK_CONTROL_V1_CODE_WAITING);
}

/* ------------------------------------------------------------------------- */
/** Implements `remove`. */
void _wlmaker_dock_control_handle_remove(
    __UNUSED__ struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    const char *name_ptr)
{
    wlmaker_dock_control_t *dock_control_ptr = wl_resource_get_user_data(
        wl_resource_ptr);
    if (NULL == dock_control_ptr) return;
    wlmaker_dock_control_waiting_t *waiting_ptr =
        _wlmaker_dock_control_find_waiting(dock_control_ptr, name_ptr);
    wlmtk_tile_t *tile_ptr = _wlmaker_dock_control_find(
        dock_control_ptr, name_ptr);
    uint32_t code = ZWLMAKER_DOCK_CONTROL_V1_CODE_OK;

    if (NULL != dock_control_ptr->server_ptr->tile_drag_ptr) {
        code = ZWLMAKER_DOCK_CONTROL_V1_CODE_BUSY;
    } else if (NULL == tile_ptr && NULL == waiting_ptr) {
        code = ZWLMAKER_DOCK_CONTROL_V1_CODE_GONE;
    } else {
        if (NULL != waiting_ptr) {
            _wlmaker_dock_control_forget(dock_control_ptr, waiting_ptr);
        }
        if (NULL != tile_ptr &&
            !wlmaker_icon_manager_take_off_docks(tile_ptr)) {
            code = ZWLMAKER_DOCK_CONTROL_V1_CODE_GONE;
        }
    }
    zwlmaker_dock_control_v1_send_result(wl_resource_ptr, code);
}

/* ------------------------------------------------------------------------- */
/** Puts the dock-apps waited for, then tells the clients what is there. */
void _wlmaker_dock_control_handle_idle(void *ud_ptr)
{
    wlmaker_dock_control_t *dock_control_ptr = ud_ptr;

    // Kept set: Putting them reports changes, too.
    for (bs_dllist_node_t *node_ptr = dock_control_ptr->waiting.head_ptr;
         NULL != node_ptr; ) {
        wlmaker_dock_control_waiting_t *waiting_ptr = BS_CONTAINER_OF(
            node_ptr, wlmaker_dock_control_waiting_t, dlnode);
        node_ptr = node_ptr->next_ptr;
        wlmtk_tile_t *tile_ptr = _wlmaker_dock_control_find(
            dock_control_ptr, waiting_ptr->name_ptr);
        if (NULL == tile_ptr) continue;
        if (!_wlmaker_dock_control_put(dock_control_ptr, tile_ptr,
                                       waiting_ptr->column,
                                       waiting_ptr->cell)) {
            bs_log(BS_WARNING, "No room for \"%s\" where asked for.",
                   waiting_ptr->name_ptr);
        }
        _wlmaker_dock_control_forget(dock_control_ptr, waiting_ptr);
    }
    dock_control_ptr->idle_source_ptr = NULL;

    struct wl_resource *wl_resource_ptr;
    wl_resource_for_each(wl_resource_ptr, &dock_control_ptr->resources) {
        _wlmaker_dock_control_send(dock_control_ptr, wl_resource_ptr);
    }
}

/* ------------------------------------------------------------------------- */
/** Sends the places and icons of all columns. */
void _wlmaker_dock_control_send(
    wlmaker_dock_control_t *dock_control_ptr,
    struct wl_resource *wl_resource_ptr)
{
    wlmaker_server_t *server_ptr = dock_control_ptr->server_ptr;
    for (int id = 0; id < wlmaker_clip_columns(server_ptr); ++id) {
        wlmaker_dockapps_t *dockapps_ptr = wlmaker_clip_dockapps_id(
            server_ptr, id);
        wlmaker_dock_column_t column;
        if (NULL == dockapps_ptr ||
            !wlmaker_clip_column_id(server_ptr, id, &column)) continue;
        uint32_t place = WLMAKER_COLUMN_CLIP == id ?
            ZWLMAKER_DOCK_CONTROL_V1_PLACE_CLIP :
            (WLMAKER_COLUMN_DOCK == id ? ZWLMAKER_DOCK_CONTROL_V1_PLACE_DOCK :
             ZWLMAKER_DOCK_CONTROL_V1_PLACE_DRAWER);
        zwlmaker_dock_control_v1_send_place(wl_resource_ptr, place);

        size_t grid_launchers = 0;
        const wlmaker_clip_grid_t *grid_ptr = column.grid ?
            wlmaker_clip_grid(server_ptr, &grid_launchers) : NULL;
        bspl_array_t *launchers_ptr = wlmaker_dock_launchers_load_column(
            server_ptr, id);
        size_t launchers = NULL != launchers_ptr ?
            bspl_array_size(launchers_ptr) : 0;
        size_t dockapps = wlmaker_dockapps_size(dockapps_ptr);
        for (size_t i = 0; i < launchers + dockapps; ++i) {
            bool dockapp = i >= launchers;
            size_t index = dockapp ? i - launchers : i;
            wlmaker_clip_cell_t cell = { .lane = id < 2 ? 0 : id - 2 };
            if (NULL != grid_ptr) {
                size_t icon = dockapp ? grid_launchers + index : index;
                if (icon >= grid_ptr->n) continue;
                cell = grid_ptr->cells_ptr[icon];
            } else {
                cell.slot = 1 + (dockapp ?
                    wlmaker_dock_column_dockapp_position(&column, index) :
                    wlmaker_dock_column_launcher_position(&column, index));
            }
            if (dockapp) {
                wlmtk_tile_t *tile_ptr = wlmaker_dockapps_tile_at(
                    dockapps_ptr, index);
                const char *name_ptr = wlmaker_dockapps_name(
                    dockapps_ptr, tile_ptr);
                zwlmaker_dock_control_v1_send_icon(
                    wl_resource_ptr, place, cell.lane, cell.slot,
                    ZWLMAKER_DOCK_CONTROL_V1_KIND_DOCKAPP,
                    NULL != name_ptr ? name_ptr : "",
                    wlmaker_icon_manager_dockapp_pid(tile_ptr));
                continue;
            }
            // Its balloon's first line: The application's name.
            char *text_ptr = wlmaker_dock_launcher_balloon_text(
                bspl_dict_from_object(bspl_array_at(launchers_ptr, index)));
            if (NULL != text_ptr) text_ptr[strcspn(text_ptr, "\n")] = '\0';
            zwlmaker_dock_control_v1_send_icon(
                wl_resource_ptr, place, cell.lane, cell.slot,
                ZWLMAKER_DOCK_CONTROL_V1_KIND_LAUNCHER,
                NULL != text_ptr ? text_ptr : "", 0);
            if (NULL != text_ptr) free(text_ptr);
        }
        if (NULL != launchers_ptr) bspl_array_unref(launchers_ptr);
    }
    zwlmaker_dock_control_v1_send_done(wl_resource_ptr);
}

/* ------------------------------------------------------------------------- */
/** @return The tile of dock-app `name_ptr`, or NULL if not on the docks. */
wlmtk_tile_t *_wlmaker_dock_control_find(
    wlmaker_dock_control_t *dock_control_ptr,
    const char *name_ptr)
{
    wlmaker_server_t *server_ptr = dock_control_ptr->server_ptr;
    for (int id = 0; id < wlmaker_clip_columns(server_ptr); ++id) {
        wlmaker_dockapps_t *dockapps_ptr = wlmaker_clip_dockapps_id(
            server_ptr, id);
        if (NULL == dockapps_ptr) continue;
        for (size_t i = 0; i < wlmaker_dockapps_size(dockapps_ptr); ++i) {
            wlmtk_tile_t *tile_ptr = wlmaker_dockapps_tile_at(dockapps_ptr, i);
            const char *n_ptr = wlmaker_dockapps_name(dockapps_ptr, tile_ptr);
            if (NULL != n_ptr && 0 == strcmp(n_ptr, name_ptr)) return tile_ptr;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** @return The entry waiting for dock-app `name_ptr`, or NULL. */
wlmaker_dock_control_waiting_t *_wlmaker_dock_control_find_waiting(
    wlmaker_dock_control_t *dock_control_ptr,
    const char *name_ptr)
{
    for (bs_dllist_node_t *node_ptr = dock_control_ptr->waiting.head_ptr;
         NULL != node_ptr;
         node_ptr = node_ptr->next_ptr) {
        wlmaker_dock_control_waiting_t *waiting_ptr = BS_CONTAINER_OF(
            node_ptr, wlmaker_dock_control_waiting_t, dlnode);
        if (0 == strcmp(waiting_ptr->name_ptr, name_ptr)) return waiting_ptr;
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** No longer waits for that dock-app. */
void _wlmaker_dock_control_forget(
    wlmaker_dock_control_t *dock_control_ptr,
    wlmaker_dock_control_waiting_t *waiting_ptr)
{
    bs_dllist_remove(&dock_control_ptr->waiting, &waiting_ptr->dlnode);
    free(waiting_ptr->name_ptr);
    free(waiting_ptr);
}

/* ------------------------------------------------------------------------- */
/** @return Whether the tile was put at the cell (or the first free one). */
bool _wlmaker_dock_control_put(
    wlmaker_dock_control_t *dock_control_ptr,
    wlmtk_tile_t *tile_ptr,
    int id,
    wlmaker_clip_cell_t cell)
{
    wlmaker_server_t *server_ptr = dock_control_ptr->server_ptr;
    wlmaker_dock_column_t column;
    if (!wlmaker_clip_column_id(server_ptr, id, &column)) return false;
    if (0 > cell.slot) {
        // Already there: It stays, at the next login too.
        if (id == wlmaker_clip_dockapps_column_of(server_ptr, tile_ptr)) {
            if (column.grid) wlmaker_clip_freeze_grid(server_ptr);
            return true;
        }
        const wlmaker_clip_grid_t *grid_ptr = column.grid ?
            wlmaker_clip_grid(server_ptr, NULL) : NULL;
        if (NULL == grid_ptr) {
            cell = (wlmaker_clip_cell_t){
                .slot = 1 + column.launchers + column.dockapps };
        } else if (!wlmaker_clip_grid_free_cell(grid_ptr, &cell)) {
            return false;
        }
    }
    return wlmaker_tile_drag_put(server_ptr, tile_ptr, id, &cell);
}

/* == End of dock_control.c ================================================ */
