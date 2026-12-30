/* ========================================================================= */
/**
 * @file action.c
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 * Copyright 2024 Google LLC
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

#include "action.h"

#include <libbase/libbase.h>
#include <libbase/plist.h>
#include <stdbool.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>
#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#if defined(WLMAKER_HAVE_XWAYLAND)
#include <wlr/xwayland/xwayland.h>
#endif  // defined(WLMAKER_HAVE_XWAYLAND)
#undef WLR_USE_UNSTABLE

#include "app_keys.h"
#include "backend/backend.h"
#include "config.h"
#include "default_configuration.h"
#include "i18n.h"
#include "idle.h"
#include "input/keyboard.h"
#include "input/manager.h"
#include "root_menu.h"
#include "server.h"
#include "zones.h"
#include "util/subprocess_monitor.h"
#include "toolkit/toolkit.h"
#include "workspace_manager.h"

/* == Declarations ========================================================= */

/** State of the bound actions. */
struct _wlmaker_action_handle_t {
    /** Bindings, linked by @ref _wlmaker_action_binding_t::qnode. */
    bs_dequeue_t              bindings;
    /** Back-link to server state. */
    wlmaker_server_t          *server_ptr;
    /** Whether to add 'Logo' to the bindings. */
    bool                      add_logo;
    /** Rules for AppKey. Loaded with the first such binding. */
    wlmaker_app_keys_t        *app_keys_ptr;
};

/** Pseudo-keys for the wheel. Bound like keys, eg. "Ctrl+Alt+WheelUp". */
typedef enum {
    _WLMAKER_ACTION_AXIS_NONE = 0,
    _WLMAKER_ACTION_AXIS_WHEEL_UP,
    _WLMAKER_ACTION_AXIS_WHEEL_DOWN,
    _WLMAKER_ACTION_AXIS_WHEEL_LEFT,
    _WLMAKER_ACTION_AXIS_WHEEL_RIGHT,
} _wlmaker_action_axis_t;

/** Key binding for a standard action. */
typedef struct {
    /** Node of @ref wlmaker_action_handle_t::bindings. */
    bs_dequeue_node_t         qnode;
    /** The key binding. */
    struct wlmim_keybinding_combo combo;
    /** The associated action. */
    wlmaker_action_t          action;
    /** Optional argument for the action (eg. command to execute, NULL when unset). */
    char                      *action_arg_ptr;
    /** The key binding it to this node. NULL for wheel bindings. */
    wlmim_keybinding_t        *keybinding_ptr;
    /** The wheel direction, for wheel bindings. */
    _wlmaker_action_axis_t    axis;
    /** Scrolled amount not yet run, for wheel bindings of other actions. */
    double                    axis_accumulated;
    /** State of the bound actions. */
    wlmaker_action_handle_t   *handle_ptr;
} _wlmaker_action_binding_t;

static bool _wlmaker_keybindings_parse(
    const char *string_ptr,
    uint32_t *modifiers_ptr,
    xkb_keysym_t *keysym_ptr,
    _wlmaker_action_axis_t *axis_ptr);
static double _wlmaker_action_axis_value(
    const struct wlr_pointer_axis_event *wlr_pointer_axis_event_ptr,
    _wlmaker_action_axis_t *axis_ptr);
static char *_wlmaker_action_combo_text(
    uint32_t modifiers,
    xkb_keysym_t keysym,
    _wlmaker_action_axis_t axis);

static bool _wlmaker_keybindings_bind_item(
    const char *key_ptr,
    bspl_object_t *object_ptr,
    void *userdata_ptr);

static bool _wlmaker_action_bound_callback(
    const struct wlmim_keybinding_combo *binding_ptr);
static bool _wlmaker_action_locked(wlmaker_action_handle_t *handle_ptr);
static bool _wlmaker_action_permitted_when_locked(
    const struct wlmim_keybinding_combo *combo_ptr,
    wlmaker_action_t action,
    bool add_logo);
static bool _wlmaker_action_app_key(
    wlmaker_action_handle_t *handle_ptr,
    const char *name_ptr);
static bool _wlmaker_action_own_compose(void *ud_ptr);
static wlmtk_window_t *_wlmaker_action_focused_window(
    wlmaker_server_t *server_ptr,
    bool *other_ptr);

static void _wlmaker_action_reload_idle(void *data_ptr);
static bool _wlmaker_action_workspace_index(
    const char *arg_ptr,
    size_t *index_ptr);

/* == Data ================================================================= */

/** Key to lookup the dict from the config dictionary. */
const char *wlmaker_action_config_dict_key = "KeyBindings";

/** The actions that can be bound. */
const bspl_enum_desc_t wlmaker_action_desc[] = {
    BSPL_ENUM("None", WLMAKER_ACTION_NONE),
    BSPL_ENUM("Quit", WLMAKER_ACTION_QUIT),
    BSPL_ENUM("LockScreen", WLMAKER_ACTION_LOCK_SCREEN),
    BSPL_ENUM("InhibitLockBegin", WLMAKER_ACTION_LOCK_INHIBIT_BEGIN),
    BSPL_ENUM("InhibitLockEnd", WLMAKER_ACTION_LOCK_INHIBIT_END),
    BSPL_ENUM("LaunchTerminal", WLMAKER_ACTION_LAUNCH_TERMINAL),
    BSPL_ENUM("ShellExecute", WLMAKER_ACTION_SHELL_EXECUTE),
    BSPL_ENUM("Execute", WLMAKER_ACTION_EXECUTE),

    BSPL_ENUM("WorkspacePrevious", WLMAKER_ACTION_WORKSPACE_TO_PREVIOUS),
    BSPL_ENUM("WorkspaceNext", WLMAKER_ACTION_WORKSPACE_TO_NEXT),
    BSPL_ENUM("WorkspaceAdd", WLMAKER_ACTION_WORKSPACE_ADD),
    BSPL_ENUM("WorkspaceDestroyLast", WLMAKER_ACTION_WORKSPACE_DESTROY_LAST),
    BSPL_ENUM("WorkspaceSwitchTo", WLMAKER_ACTION_WORKSPACE_SWITCH_TO),

    BSPL_ENUM("TaskPrevious", WLMAKER_ACTION_TASK_TO_PREVIOUS),
    BSPL_ENUM("TaskNext", WLMAKER_ACTION_TASK_TO_NEXT),

    BSPL_ENUM("WindowRaise", WLMAKER_ACTION_WINDOW_RAISE),
    BSPL_ENUM("WindowLower", WLMAKER_ACTION_WINDOW_LOWER),
    BSPL_ENUM("WindowRaiseLower", WLMAKER_ACTION_WINDOW_RAISE_LOWER),
    BSPL_ENUM("WindowToggleFullscreen", WLMAKER_ACTION_WINDOW_TOGGLE_FULLSCREEN),
    BSPL_ENUM("WindowToggleMaximized", WLMAKER_ACTION_WINDOW_TOGGLE_MAXIMIZED),

    BSPL_ENUM("WindowMaximize", WLMAKER_ACTION_WINDOW_MAXIMIZE),
    BSPL_ENUM("WindowUnmaximize", WLMAKER_ACTION_WINDOW_UNMAXIMIZE),
    BSPL_ENUM("WindowFullscreen", WLMAKER_ACTION_WINDOW_FULLSCREEN),
    BSPL_ENUM("WindowShade", WLMAKER_ACTION_WINDOW_SHADE),
    BSPL_ENUM("WindowUnshade", WLMAKER_ACTION_WINDOW_UNSHADE),
    BSPL_ENUM("WindowToggleShaded", WLMAKER_ACTION_WINDOW_TOGGLE_SHADED),
    BSPL_ENUM("WindowMinimize", WLMAKER_ACTION_WINDOW_MINIMIZE),
    BSPL_ENUM("WindowClose", WLMAKER_ACTION_WINDOW_CLOSE),
    BSPL_ENUM("WindowToNextWorkspace", WLMAKER_ACTION_WINDOW_TO_NEXT_WORKSPACE),
    BSPL_ENUM("WindowToPreviousWorkspace", WLMAKER_ACTION_WINDOW_TO_PREVIOUS_WORKSPACE),
    BSPL_ENUM("WindowToWorkspace", WLMAKER_ACTION_WINDOW_TO_WORKSPACE),

    BSPL_ENUM("RootMenu", WLMAKER_ACTION_ROOT_MENU),

    // By application: ("AppKey", "Copy"). See app_keys.h.
    BSPL_ENUM("AppKey", WLMAKER_ACTION_APP_KEY),

    BSPL_ENUM("ThemeLoadFromFile", WLMAKER_ACTION_THEME_LOAD_FROM_FILE),
    BSPL_ENUM("ReloadConfiguration", WLMAKER_ACTION_RELOAD_CONFIGURATION),

    BSPL_ENUM("OutputMagnify", WLMAKER_ACTION_OUTPUT_MAGNIFY),
    BSPL_ENUM("OutputReduce", WLMAKER_ACTION_OUTPUT_REDUCE),
    BSPL_ENUM("OutputSaveState", WLMAKER_ACTION_OUTPUT_SAVE_STATE),

    BSPL_ENUM("SwitchToVT1", WLMAKER_ACTION_SWITCH_TO_VT1),
    BSPL_ENUM("SwitchToVT2", WLMAKER_ACTION_SWITCH_TO_VT2),
    BSPL_ENUM("SwitchToVT3", WLMAKER_ACTION_SWITCH_TO_VT3),
    BSPL_ENUM("SwitchToVT4", WLMAKER_ACTION_SWITCH_TO_VT4),
    BSPL_ENUM("SwitchToVT5", WLMAKER_ACTION_SWITCH_TO_VT5),
    BSPL_ENUM("SwitchToVT6", WLMAKER_ACTION_SWITCH_TO_VT6),
    BSPL_ENUM("SwitchToVT7", WLMAKER_ACTION_SWITCH_TO_VT7),
    BSPL_ENUM("SwitchToVT8", WLMAKER_ACTION_SWITCH_TO_VT8),
    BSPL_ENUM("SwitchToVT9", WLMAKER_ACTION_SWITCH_TO_VT9),
    BSPL_ENUM("SwitchToVT10", WLMAKER_ACTION_SWITCH_TO_VT10),
    BSPL_ENUM("SwitchToVT11", WLMAKER_ACTION_SWITCH_TO_VT11),
    BSPL_ENUM("SwitchToVT12", WLMAKER_ACTION_SWITCH_TO_VT12),

    // Window zones and tiling (wmake-zones): (Zones, "move left") etc.
    BSPL_ENUM("Zones", WLMAKER_ACTION_ZONES),

    BSPL_ENUM("ZoomIn", WLMAKER_ACTION_ZOOM_IN),
    BSPL_ENUM("ZoomOut", WLMAKER_ACTION_ZOOM_OUT),
    BSPL_ENUM("ZoomReset", WLMAKER_ACTION_ZOOM_RESET),

    BSPL_ENUM("LocatePointer", WLMAKER_ACTION_LOCATE_POINTER),
    BSPL_ENUM("ForceCloseSelect", WLMAKER_ACTION_FORCE_CLOSE_SELECT),

    // A duplicate to ShellExecute, permits `wmmenugen` compatibility.
    BSPL_ENUM("SHEXEC", WLMAKER_ACTION_SHELL_EXECUTE),
    // A duplicate to Execute, permits compatibility with Window Maker.
    BSPL_ENUM("EXEC", WLMAKER_ACTION_EXECUTE),

    BSPL_ENUM_SENTINEL(),
};

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
/** Counts workspaces, for @ref wlmtk_desktop_for_each_workspace. */
static void _wlmaker_action_count_workspace(
    __UNUSED__ bs_dllist_node_t *dlnode_ptr,
    void *ud_ptr)
{
    ++*(size_t*)ud_ptr;
}

/* ------------------------------------------------------------------------- */
wlmaker_action_handle_t *wlmaker_action_bind_keys(
    wlmaker_server_t *server_ptr,
    bspl_dict_t *keybindings_dict_ptr,
    bool add_logo)
{
    wlmaker_action_handle_t *handle_ptr = logged_calloc(
        1, sizeof(wlmaker_action_handle_t));
    if (NULL == handle_ptr) return NULL;
    handle_ptr->server_ptr = server_ptr;
    handle_ptr->add_logo = add_logo;
    if (NULL != server_ptr) {
        wlmim_set_own_compose_callback(
            server_ptr->input_manager_ptr,
            _wlmaker_action_own_compose,
            server_ptr);
    }

    if (wlmaker_action_bind_more_keys(handle_ptr, keybindings_dict_ptr)) {
        return handle_ptr;
    }

    wlmaker_action_unbind_keys(handle_ptr);
    return NULL;
}

/* ------------------------------------------------------------------------- */
bool wlmaker_action_bind_more_keys(
    wlmaker_action_handle_t *handle_ptr,
    bspl_dict_t *keybindings_dict_ptr)
{
    // The bindings are looked up in the order they were bound.
    return bspl_dict_foreach(
        keybindings_dict_ptr, _wlmaker_keybindings_bind_item, handle_ptr);
}

/* ------------------------------------------------------------------------- */
char *wlmaker_action_shortcut(
    const wlmaker_action_handle_t *handle_ptr,
    wlmaker_action_t action,
    const char *action_arg_ptr)
{
    const _wlmaker_action_binding_t *best_ptr = NULL;
    int best_rank = 0;
    for (bs_dequeue_node_t *qnode_ptr = handle_ptr->bindings.head_ptr;
         NULL != qnode_ptr;
         qnode_ptr = qnode_ptr->next_ptr) {
        const _wlmaker_action_binding_t *binding_ptr = BS_CONTAINER_OF(
            qnode_ptr, _wlmaker_action_binding_t, qnode);
        if (binding_ptr->action != action) continue;
        if ((NULL == binding_ptr->action_arg_ptr) !=
            (NULL == action_arg_ptr)) continue;
        if (NULL != action_arg_ptr &&
            0 != strcmp(binding_ptr->action_arg_ptr, action_arg_ptr)) continue;

        // Latin-1 keysyms are their characters.
        int rank = __builtin_popcount(binding_ptr->combo.modifiers);
        xkb_keysym_t keysym = binding_ptr->combo.keysym;
        if (XKB_KEY_space > keysym || XKB_KEY_ydiaeresis < keysym) rank += 32;
        if (NULL == best_ptr || rank < best_rank) {
            best_ptr = binding_ptr;
            best_rank = rank;
        }
    }
    if (NULL == best_ptr) return NULL;
    return _wlmaker_action_combo_text(
        best_ptr->combo.modifiers, best_ptr->combo.keysym, best_ptr->axis);
}

/* ------------------------------------------------------------------------- */
void wlmaker_action_unbind_keys(wlmaker_action_handle_t *handle_ptr)
{
    bs_dequeue_node_t *qnode_ptr = handle_ptr->bindings.head_ptr;
    while (NULL != qnode_ptr) {
        _wlmaker_action_binding_t *binding_ptr = BS_CONTAINER_OF(
            qnode_ptr, _wlmaker_action_binding_t, qnode);
        qnode_ptr = qnode_ptr->next_ptr;
        if (NULL != binding_ptr->keybinding_ptr) {
            wlmim_unbind_key(
                handle_ptr->server_ptr->input_manager_ptr,
                binding_ptr->keybinding_ptr);
        }
        free(binding_ptr->action_arg_ptr);
        free(binding_ptr);
    }

    if (NULL != handle_ptr->app_keys_ptr) {
        wlmaker_app_keys_destroy(handle_ptr->app_keys_ptr);
    }
    free(handle_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmaker_action_execute(wlmaker_server_t *server_ptr,
                            wlmaker_action_t action,
                            void *arg_ptr)
{
    wlmtk_workspace_t *workspace_ptr, *next_workspace_ptr;
    wlmtk_window_t *window_ptr;
    const char **argv;
    size_t workspaces;
    char name[64];

    switch (action) {
    case WLMAKER_ACTION_NONE:
        break;

    case WLMAKER_ACTION_QUIT:
        wl_display_terminate(server_ptr->wl_display_ptr);
        break;

    case WLMAKER_ACTION_LOCK_SCREEN:
        if (NULL != server_ptr->idle_monitor_ptr) {
            wlmaker_idle_monitor_lock(server_ptr->idle_monitor_ptr);
        }
        break;

    case WLMAKER_ACTION_LOCK_INHIBIT_BEGIN:
        wlmaker_idle_monitor_inhibit(server_ptr->idle_monitor_ptr);
        break;

    case WLMAKER_ACTION_LOCK_INHIBIT_END:
        wlmaker_idle_monitor_uninhibit(server_ptr->idle_monitor_ptr);
        break;

    case WLMAKER_ACTION_LAUNCH_TERMINAL:
        argv = (const char*[]){ "/bin/sh", "-c", "/usr/bin/foot", NULL };
        wlm_util_subprocess_monitor_run(
            server_ptr->monitor_ptr,
            bs_subprocess_create(argv[0], argv, NULL));
        break;

    case WLMAKER_ACTION_ZONES:
        wlmaker_zones_command(server_ptr->zones_ptr, arg_ptr, NULL, 0);
        break;

    case WLMAKER_ACTION_SHELL_EXECUTE:
        argv = (const char*[]){ "/bin/sh", "-c", arg_ptr, NULL };
        wlm_util_subprocess_monitor_run(
            server_ptr->monitor_ptr,
            bs_subprocess_create(argv[0], argv, NULL));
        break;

    case WLMAKER_ACTION_EXECUTE:
        wlm_util_subprocess_monitor_run(
            server_ptr->monitor_ptr,
            bs_subprocess_create_cmdline(arg_ptr));
        break;

    case WLMAKER_ACTION_WORKSPACE_TO_PREVIOUS:
        wlmtk_desktop_switch_to_previous_workspace(server_ptr->desktop_ptr);
        break;

    case WLMAKER_ACTION_WORKSPACE_TO_NEXT:
        wlmtk_desktop_switch_to_next_workspace(server_ptr->desktop_ptr);
        break;

    case WLMAKER_ACTION_WORKSPACE_ADD:
        // Named like on Window Maker: By its number.
        workspaces = 0;
        wlmtk_desktop_for_each_workspace(
            server_ptr->desktop_ptr, _wlmaker_action_count_workspace,
            &workspaces);
        // TRANSLATORS: Name of a new workspace, with its number. As
        // Window Maker's "Workspace %i".
        snprintf(name, sizeof(name), wlmaker_i18n("Workspace %zu"),
                 workspaces + 1);
        wlm_workspace_manager_add_workspace(
            server_ptr->workspace_manager_ptr, name);
        break;

    case WLMAKER_ACTION_WORKSPACE_DESTROY_LAST:
        wlm_workspace_manager_destroy_last_workspace(
            server_ptr->workspace_manager_ptr);
        break;

    case WLMAKER_ACTION_WORKSPACE_SWITCH_TO:
        if (_wlmaker_action_workspace_index(arg_ptr, &workspaces)) {
            wlmtk_desktop_switch_to_workspace_at(
                server_ptr->desktop_ptr, workspaces);
        }
        break;

    case WLMAKER_ACTION_TASK_TO_PREVIOUS:
        wlmaker_server_task_list_begin(server_ptr);
        wlmtk_workspace_activate_previous_window(
            wlmtk_desktop_get_current_workspace(server_ptr->desktop_ptr));
        wlmaker_server_activate_task_list(server_ptr);
        break;

    case WLMAKER_ACTION_TASK_TO_NEXT:
        wlmaker_server_task_list_begin(server_ptr);
        wlmtk_workspace_activate_next_window(
            wlmtk_desktop_get_current_workspace(server_ptr->desktop_ptr));
        wlmaker_server_activate_task_list(server_ptr);
        break;

    case WLMAKER_ACTION_WINDOW_RAISE:
    case WLMAKER_ACTION_WINDOW_LOWER:
    case WLMAKER_ACTION_WINDOW_RAISE_LOWER:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL == window_ptr) break;
        if (WLMAKER_ACTION_WINDOW_RAISE == action) {
            wlmtk_workspace_raise_window(workspace_ptr, window_ptr);
        } else if (WLMAKER_ACTION_WINDOW_LOWER == action) {
            wlmtk_workspace_lower_window(workspace_ptr, window_ptr);
        } else {
            wlmtk_workspace_raise_lower_window(workspace_ptr, window_ptr);
        }
        break;

    case WLMAKER_ACTION_APP_KEY:
        _wlmaker_action_app_key(server_ptr->action_handle_ptr, arg_ptr);
        break;

    case WLMAKER_ACTION_WINDOW_TOGGLE_FULLSCREEN:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_fullscreen(
                window_ptr, !wlmtk_window_is_fullscreen(window_ptr));
        }
        break;

    case WLMAKER_ACTION_WINDOW_TOGGLE_MAXIMIZED:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_maximized(
                window_ptr, !wlmtk_window_is_maximized(window_ptr));
        }
        break;

    case WLMAKER_ACTION_WINDOW_MAXIMIZE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_maximized(window_ptr, true);
        }
        break;

    case WLMAKER_ACTION_WINDOW_UNMAXIMIZE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_maximized(window_ptr, false);
        }
        break;

    case WLMAKER_ACTION_WINDOW_FULLSCREEN:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_fullscreen(window_ptr, true);
        }
        break;

    case WLMAKER_ACTION_WINDOW_SHADE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_shaded(window_ptr, true);
        }
        break;

    case WLMAKER_ACTION_WINDOW_UNSHADE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_shaded(window_ptr, false);
        }
        break;

    case WLMAKER_ACTION_WINDOW_TOGGLE_SHADED:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_shaded(
                window_ptr, !wlmtk_window_is_shaded(window_ptr));
        }
        break;

    case WLMAKER_ACTION_WINDOW_MINIMIZE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_minimize(window_ptr);
        }
        break;

    case WLMAKER_ACTION_WINDOW_TO_NEXT_WORKSPACE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        next_workspace_ptr = wlmtk_desktop_neighbor_workspace(
            workspace_ptr, true);
        if (NULL != window_ptr &&
            NULL != next_workspace_ptr) {
            wlmtk_workspace_send_window(window_ptr, next_workspace_ptr);
        }
        break;

    case WLMAKER_ACTION_WINDOW_TO_PREVIOUS_WORKSPACE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        next_workspace_ptr = wlmtk_desktop_neighbor_workspace(
            workspace_ptr, false);
        if (NULL != window_ptr &&
            NULL != next_workspace_ptr) {
            wlmtk_workspace_send_window(window_ptr, next_workspace_ptr);
        }
        break;

    case WLMAKER_ACTION_WINDOW_TO_WORKSPACE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        next_workspace_ptr = NULL;
        if (_wlmaker_action_workspace_index(arg_ptr, &workspaces)) {
            next_workspace_ptr = wlmtk_desktop_get_workspace_at(
                server_ptr->desktop_ptr, workspaces);
        }
        if (NULL != window_ptr &&
            NULL != next_workspace_ptr &&
            workspace_ptr != next_workspace_ptr) {
            wlmtk_workspace_send_window(window_ptr, next_workspace_ptr);
        }
        break;

    case WLMAKER_ACTION_WINDOW_CLOSE:
        workspace_ptr = wlmtk_desktop_get_current_workspace(
            server_ptr->desktop_ptr);
        window_ptr = wlmtk_workspace_get_activated_window(workspace_ptr);
        if (NULL != window_ptr) {
            wlmtk_window_request_close(window_ptr);
        }
        break;

    case WLMAKER_ACTION_ROOT_MENU:
        if (NULL != server_ptr->root_menu_ptr) {
            wlmaker_root_menu_summon(server_ptr->root_menu_ptr,
                                     WLMTK_MENU_MODE_NORMAL, 0);
        }
        break;

    case WLMAKER_ACTION_THEME_LOAD_FROM_FILE:
        wlmaker_action_theme_load_from_file(server_ptr, arg_ptr);
        break;

    case WLMAKER_ACTION_RELOAD_CONFIGURATION:
        // Deferred: The key binding (or menu item) running this action
        // gets replaced by the reload.
        wl_event_loop_add_idle(
            wl_display_get_event_loop(server_ptr->wl_display_ptr),
            _wlmaker_action_reload_idle,
            server_ptr);
        break;

    case WLMAKER_ACTION_OUTPUT_MAGNIFY:
        wlmbe_backend_magnify(server_ptr->backend_ptr);
        break;
    case WLMAKER_ACTION_OUTPUT_REDUCE:
        wlmbe_backend_reduce(server_ptr->backend_ptr);
        break;

    case WLMAKER_ACTION_OUTPUT_SAVE_STATE:
        wlmbe_backend_save_ephemeral_output_configs(server_ptr->backend_ptr);
        break;

    case WLMAKER_ACTION_ZOOM_IN:
        wlmbe_zoom_scroll(wlmbe_backend_zoom(server_ptr->backend_ptr), 1.0);
        break;
    case WLMAKER_ACTION_ZOOM_OUT:
        wlmbe_zoom_scroll(wlmbe_backend_zoom(server_ptr->backend_ptr), -1.0);
        break;
    case WLMAKER_ACTION_ZOOM_RESET:
        wlmbe_zoom_reset(wlmbe_backend_zoom(server_ptr->backend_ptr));
        break;

    case WLMAKER_ACTION_LOCATE_POINTER:
        if (NULL != server_ptr->locate_pointer_ptr) {
            wlmaker_locate_pointer_show(server_ptr->locate_pointer_ptr);
        }
        break;

    case WLMAKER_ACTION_FORCE_CLOSE_SELECT:
        if (NULL != server_ptr->force_close_ptr) {
            wlmaker_force_close_toggle(server_ptr->force_close_ptr);
        }
        break;

    case WLMAKER_ACTION_SWITCH_TO_VT1:
    case WLMAKER_ACTION_SWITCH_TO_VT2:
    case WLMAKER_ACTION_SWITCH_TO_VT3:
    case WLMAKER_ACTION_SWITCH_TO_VT4:
    case WLMAKER_ACTION_SWITCH_TO_VT5:
    case WLMAKER_ACTION_SWITCH_TO_VT6:
    case WLMAKER_ACTION_SWITCH_TO_VT7:
    case WLMAKER_ACTION_SWITCH_TO_VT8:
    case WLMAKER_ACTION_SWITCH_TO_VT9:
    case WLMAKER_ACTION_SWITCH_TO_VT10:
    case WLMAKER_ACTION_SWITCH_TO_VT11:
    case WLMAKER_ACTION_SWITCH_TO_VT12:
        // Enums are required to be defined consecutively, so we can compute
        // the VT number from the action code.
        wlmbe_backend_switch_to_vt(
            server_ptr->backend_ptr,
            action - WLMAKER_ACTION_SWITCH_TO_VT1 + 1);
        break;

    default:
        bs_log(BS_WARNING, "Unhandled action %d.", action);
        break;
    }
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/**
 * Binds an action for one item of the 'KeyBindings' dict.
 *
 * Supports two configuration formats:
 * - Array format: `"Key" = (Action, "command");` for actions with arguments.
 * - String format: `"Key" = Action;` for simple actions without arguments.
 *
 * TODO(kaeser@gubbe.ch): Expand `wlmaker_action_t` into a struct that holds
 * both the enum and possible (multiple) arguments, and update the code here,
 * in wlmaker_action_item_create and in the parsers for corner.
 *
 * @param key_ptr             The key binding string (eg. "Logo+Return").
 * @param object_ptr          Configuration value: a string with the action
 *                            name, or an array with action and argument.
 * @param userdata_ptr        Points to @ref wlmaker_action_handle_t.
 *
 * @return true on success.
 */
bool _wlmaker_keybindings_bind_item(
    const char *key_ptr,
    bspl_object_t *object_ptr,
    void *userdata_ptr)
{
    wlmaker_action_handle_t *handle_ptr = userdata_ptr;
    const char *action_name_ptr = NULL;
    char *action_arg_ptr = NULL;

    // Extract action name and optional argument from the configuration value.
    bool repeat = false;
    bspl_array_t *array_ptr = bspl_array_from_object(object_ptr);
    if (NULL != array_ptr) {
        // Array format: (Action, "command"). The command argument is optional.
        // A third element "Repeat" is for running while the key is held.
        action_name_ptr = bspl_array_string_value_at(array_ptr, 0);
        if (NULL == action_name_ptr) {
            bs_log(BS_WARNING,
                   "Key binding \"%s\": first element must be a string.",
                   key_ptr);
            return false;
        }
        // Second element is the command argument, may be absent.
        const char *arg_ptr = bspl_array_string_value_at(array_ptr, 1);
        if (NULL != arg_ptr) {
            action_arg_ptr = logged_strdup(arg_ptr);
            if (NULL == action_arg_ptr) return false;
        }
        arg_ptr = bspl_array_string_value_at(array_ptr, 2);
        repeat = NULL != arg_ptr && 0 == strcasecmp(arg_ptr, "Repeat");
    } else {
        // String format: Action name only, no argument.
        bspl_string_t *string_ptr = bspl_string_from_object(object_ptr);
        if (NULL == string_ptr) {
            bs_log(BS_WARNING,
                   "Key binding \"%s\": must be a string or array.",
                   key_ptr);
            return false;
        }
        action_name_ptr = bspl_string_value(string_ptr);
    }

    // Parse the key binding string into modifiers and keysym.
    uint32_t modifiers;
    xkb_keysym_t keysym;
    _wlmaker_action_axis_t axis;
    if (!_wlmaker_keybindings_parse(key_ptr, &modifiers, &keysym, &axis)) {
        bs_log(BS_WARNING,
               "Failed to parse binding '%s' for keybinding action '%s'",
               key_ptr, action_name_ptr);
        free(action_arg_ptr);
        return false;
    }
    if (handle_ptr->add_logo) modifiers |= WLR_MODIFIER_LOGO;

    // Lookup the action enum value from the action name.
    int action;
    if (!bspl_enum_name_to_value(
            wlmaker_action_desc, action_name_ptr, &action)) {
        bs_log(BS_WARNING, "Not a valid keybinding action: '%s'",
               action_name_ptr);
        free(action_arg_ptr);
        return false;
    }

    // Create and populate the binding structure.
    _wlmaker_action_binding_t *action_binding_ptr = logged_calloc(
        1, sizeof(_wlmaker_action_binding_t));
    if (NULL == action_binding_ptr) {
        free(action_arg_ptr);
        return false;
    }
    action_binding_ptr->handle_ptr = handle_ptr;
    action_binding_ptr->action = action;
    action_binding_ptr->action_arg_ptr = action_arg_ptr;
    action_binding_ptr->combo.keysym = keysym;
    action_binding_ptr->combo.ignore_case = true;
    action_binding_ptr->combo.modifiers = modifiers;
    action_binding_ptr->combo.modifiers_mask = wlmim_modifiers_default_mask;
    action_binding_ptr->combo.repeat = repeat;
    action_binding_ptr->axis = axis;

    // Wheel bindings are looked up by wlmaker_action_process_axis.
    if (_WLMAKER_ACTION_AXIS_NONE != axis) {
        bs_dequeue_push_back(&handle_ptr->bindings, &action_binding_ptr->qnode);
        return true;
    }

    // Register the key binding with the server.
    action_binding_ptr->keybinding_ptr = wlmim_bind_key(
        handle_ptr->server_ptr->input_manager_ptr,
        &action_binding_ptr->combo,
        _wlmaker_action_bound_callback);
    if (NULL == action_binding_ptr->keybinding_ptr) {
        free(action_binding_ptr->action_arg_ptr);
        free(action_binding_ptr);
        return false;
    }

    bs_dequeue_push_back(&handle_ptr->bindings, &action_binding_ptr->qnode);
    return true;
}

/* ------------------------------------------------------------------------- */
/**
 * Parses a keybinding string: Tokenizes into modifiers and keysym, or
 * modifiers and a wheel direction (`WheelUp`, `WheelDown`, `WheelLeft`,
 * `WheelRight`).
 *
 * @param string_ptr
 * @param modifiers_ptr
 * @param keysym_ptr
 * @param axis_ptr            Set to the wheel direction, or
 *                            _WLMAKER_ACTION_AXIS_NONE for keys.
 *
 * @return true on success.
 */
bool _wlmaker_keybindings_parse(
    const char *string_ptr,
    uint32_t *modifiers_ptr,
    xkb_keysym_t *keysym_ptr,
    _wlmaker_action_axis_t *axis_ptr)
{
    static const struct { const char *name_ptr; _wlmaker_action_axis_t axis; }
    wheel[] = {
        { "WheelUp", _WLMAKER_ACTION_AXIS_WHEEL_UP },
        { "WheelDown", _WLMAKER_ACTION_AXIS_WHEEL_DOWN },
        { "WheelLeft", _WLMAKER_ACTION_AXIS_WHEEL_LEFT },
        { "WheelRight", _WLMAKER_ACTION_AXIS_WHEEL_RIGHT },
    };
    *keysym_ptr = XKB_KEY_NoSymbol;
    *modifiers_ptr = 0;
    *axis_ptr = _WLMAKER_ACTION_AXIS_NONE;
    bool rv = true;

    // Tokenize along '+', then lookup each of the keys.
    for (const char *start_ptr = string_ptr; *start_ptr != '\0'; ++start_ptr) {

        const char *end_ptr = start_ptr;
        while (*end_ptr != '\0' && *end_ptr != '+') ++end_ptr;

        size_t len = end_ptr - start_ptr;
        char *token_ptr = malloc(len + 1);
        memcpy(token_ptr, start_ptr, len);
        token_ptr[len] = '\0';

        start_ptr = end_ptr;

        _wlmaker_action_axis_t axis = _WLMAKER_ACTION_AXIS_NONE;
        for (size_t i = 0; i < sizeof(wheel) / sizeof(wheel[0]); ++i) {
            if (0 == strcasecmp(token_ptr, wheel[i].name_ptr)) {
                axis = wheel[i].axis;
            }
        }

        int new_modifier;
        if (bspl_enum_name_to_value(
                wlmim_keyboard_modifiers, token_ptr, &new_modifier)) {
            *modifiers_ptr |= new_modifier;
        } else if (_WLMAKER_ACTION_AXIS_NONE != axis &&
                   _WLMAKER_ACTION_AXIS_NONE == *axis_ptr &&
                   XKB_KEY_NoSymbol == *keysym_ptr) {
            *axis_ptr = axis;
        } else if (*keysym_ptr == XKB_KEY_NoSymbol &&
                   _WLMAKER_ACTION_AXIS_NONE == *axis_ptr) {
            // The exact name first. Ignoring case, "XF86ScreenSaver" would
            // be XF86Screensaver: Another keysym, that no keyboard has.
            xkb_keysym_t keysym = xkb_keysym_from_name(
                token_ptr, XKB_KEYSYM_NO_FLAGS);
            if (XKB_KEY_NoSymbol == keysym) {
                keysym = xkb_keysym_from_name(
                    token_ptr, XKB_KEYSYM_CASE_INSENSITIVE);
            }
            *keysym_ptr = xkb_keysym_to_upper(keysym);
        } else {
            rv = false;
        }

        free(token_ptr);
        if (!*start_ptr) break;
    }

    return rv && (XKB_KEY_NoSymbol != *keysym_ptr ||
                  _WLMAKER_ACTION_AXIS_NONE != *axis_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Writes a combination the way keyboards are labeled, eg. "Ctrl+Alt+T".
 *
 * @param modifiers
 * @param keysym
 * @param axis                The wheel direction, instead of `keysym`.
 *
 * @return The text, to be released with free(), or NULL on error.
 */
char *_wlmaker_action_combo_text(
    uint32_t modifiers,
    xkb_keysym_t keysym,
    _wlmaker_action_axis_t axis)
{
    static const struct { uint32_t modifier; const char *name_ptr; }
    modifier_names[] = {
        { WLR_MODIFIER_LOGO, "Super+" },
        { WLR_MODIFIER_CTRL, "Ctrl+" },
        { WLR_MODIFIER_ALT, "Alt+" },
        { WLR_MODIFIER_SHIFT, "Shift+" },
    };
    static const char *wheel_names[] = {
        [_WLMAKER_ACTION_AXIS_WHEEL_UP] = N_("Wheel up"),
        [_WLMAKER_ACTION_AXIS_WHEEL_DOWN] = N_("Wheel down"),
        [_WLMAKER_ACTION_AXIS_WHEEL_LEFT] = N_("Wheel left"),
        [_WLMAKER_ACTION_AXIS_WHEEL_RIGHT] = N_("Wheel right"),
    };
    static const struct { xkb_keysym_t keysym; const char *name_ptr; }
    key_names[] = {
        { XKB_KEY_space, N_("Space") },
        { XKB_KEY_Return, "Enter" },
        { XKB_KEY_Escape, "Esc" },
        { XKB_KEY_BackSpace, "Backspace" },
        { XKB_KEY_Delete, "Del" },
        { XKB_KEY_Left, N_("Left") },
        { XKB_KEY_Up, N_("Up") },
        { XKB_KEY_Right, N_("Right") },
        { XKB_KEY_Down, N_("Down") },
        { XKB_KEY_Page_Up, "PgUp" },
        { XKB_KEY_Page_Down, "PgDn" },
        { XKB_KEY_ISO_Left_Tab, "Tab" },
        { XKB_KEY_XF86AudioMute, N_("Mute") },
        { XKB_KEY_XF86AudioRaiseVolume, N_("Volume +") },
        { XKB_KEY_XF86AudioLowerVolume, N_("Volume -") },
    };

    char key[64] = "";
    const char *key_ptr = key;
    if (_WLMAKER_ACTION_AXIS_NONE != axis) {
        key_ptr = wlmaker_i18n(wheel_names[axis]);
    } else {
        // Other names are not translated: Print, Home, F12, ScreenSaver.
        if (XKB_KEY_exclam <= keysym && XKB_KEY_ydiaeresis >= keysym) {
            xkb_keysym_to_utf8(
                xkb_keysym_to_upper(keysym), key, sizeof(key));
        } else {
            xkb_keysym_get_name(keysym, key, sizeof(key));
            if (0 == strncmp(key, "XF86", 4)) key_ptr = key + 4;
        }
        for (size_t i = 0; i < sizeof(key_names) / sizeof(key_names[0]); ++i) {
            if (key_names[i].keysym == keysym) {
                key_ptr = wlmaker_i18n(key_names[i].name_ptr);
            }
        }
    }

    char text[128] = "";
    size_t len = 0;
    for (size_t i = 0;
         i < sizeof(modifier_names) / sizeof(modifier_names[0]); ++i) {
        if (0 == (modifiers & modifier_names[i].modifier)) continue;
        len += snprintf(
            text + len, sizeof(text) - len, "%s", modifier_names[i].name_ptr);
    }
    snprintf(text + len, sizeof(text) - len, "%s", key_ptr);
    return logged_strdup(text);
}

/* ------------------------------------------------------------------------- */
/**
 * Computes the scrolled amount of an axis event, in wheel notches.
 *
 * @param wlr_pointer_axis_event_ptr
 * @param axis_ptr            Set to the direction scrolled. NONE if none.
 *
 * @return The amount scrolled, in (possibly fractional) notches, >= 0.
 *     A notch of a high-resolution wheel comes in parts, touchpads count
 *     15 units as a notch (like libinput's wheel click angle).
 */
double _wlmaker_action_axis_value(
    const struct wlr_pointer_axis_event *wlr_pointer_axis_event_ptr,
    _wlmaker_action_axis_t *axis_ptr)
{
    const struct wlr_pointer_axis_event *ev_ptr = wlr_pointer_axis_event_ptr;
    double v = (0 != ev_ptr->delta_discrete) ?
        ev_ptr->delta_discrete / (double)WLR_POINTER_AXIS_DISCRETE_STEP :
        ev_ptr->delta / 15.0;
    *axis_ptr = _WLMAKER_ACTION_AXIS_NONE;
    if (0 == v) return 0;
    if (WL_POINTER_AXIS_VERTICAL_SCROLL == ev_ptr->orientation) {
        *axis_ptr = v < 0 ?
            _WLMAKER_ACTION_AXIS_WHEEL_UP : _WLMAKER_ACTION_AXIS_WHEEL_DOWN;
    } else {
        *axis_ptr = v < 0 ?
            _WLMAKER_ACTION_AXIS_WHEEL_LEFT : _WLMAKER_ACTION_AXIS_WHEEL_RIGHT;
    }
    return fabs(v);
}

/* ------------------------------------------------------------------------- */
bool wlmaker_action_process_axis(
    wlmaker_action_handle_t *handle_ptr,
    const struct wlr_pointer_axis_event *wlr_pointer_axis_event_ptr,
    uint32_t modifiers)
{
    if (NULL == handle_ptr) return false;
    // While locked, the wheel is for the lock screen.
    if (_wlmaker_action_locked(handle_ptr)) return false;

    // Caps Lock and Num Lock (Mod2) are states, not held modifiers.
    const uint32_t mask = (WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL |
                           WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO |
                           WLR_MODIFIER_MOD3 | WLR_MODIFIER_MOD5);
    _wlmaker_action_axis_t axis;
    double value = _wlmaker_action_axis_value(wlr_pointer_axis_event_ptr, &axis);
    bool vertical = (WL_POINTER_AXIS_VERTICAL_SCROLL ==
                     wlr_pointer_axis_event_ptr->orientation);

    for (bs_dequeue_node_t *qnode_ptr = handle_ptr->bindings.head_ptr;
         NULL != qnode_ptr;
         qnode_ptr = qnode_ptr->next_ptr) {
        _wlmaker_action_binding_t *b = BS_CONTAINER_OF(
            qnode_ptr, _wlmaker_action_binding_t, qnode);
        if (_WLMAKER_ACTION_AXIS_NONE == b->axis) continue;
        if ((modifiers & mask) != (b->combo.modifiers & mask)) continue;
        bool b_vertical = (_WLMAKER_ACTION_AXIS_WHEEL_UP == b->axis ||
                           _WLMAKER_ACTION_AXIS_WHEEL_DOWN == b->axis);
        if (b_vertical != vertical) continue;

        // The end of a touchpad scroll: Taken where the scroll was taken.
        if (_WLMAKER_ACTION_AXIS_NONE == axis) return true;
        if (b->axis != axis) continue;

        wlmaker_server_t *server_ptr = handle_ptr->server_ptr;
        switch (b->action) {
        case WLMAKER_ACTION_ZOOM_IN:
            wlmbe_zoom_scroll(
                wlmbe_backend_zoom(server_ptr->backend_ptr), value);
            break;
        case WLMAKER_ACTION_ZOOM_OUT:
            wlmbe_zoom_scroll(
                wlmbe_backend_zoom(server_ptr->backend_ptr), -value);
            break;
        default:
            // Other actions run once per notch.
            b->axis_accumulated += value;
            while (b->axis_accumulated >= 1.0 - 1e-6) {
                b->axis_accumulated -= 1.0;
                wlmaker_action_execute(server_ptr, b->action, b->action_arg_ptr);
            }
            if (b->axis_accumulated < 0) b->axis_accumulated = 0;
            break;
        }
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/**
 * Callback for when the bound key is triggered: Executes the corresponding
 * action.
 *
 * @param combo_ptr
 *
 * @return true if the key is used. false to pass it on to the client.
 */
bool _wlmaker_action_bound_callback(
    const struct wlmim_keybinding_combo *combo_ptr)
{
    _wlmaker_action_binding_t *action_binding_ptr = BS_CONTAINER_OF(
        combo_ptr, _wlmaker_action_binding_t, combo);
    wlmaker_action_handle_t *handle_ptr = action_binding_ptr->handle_ptr;

    // While locked, the keys are for the lock screen.
    if (_wlmaker_action_locked(handle_ptr) &&
        !_wlmaker_action_permitted_when_locked(
            combo_ptr, action_binding_ptr->action,
            handle_ptr->add_logo)) return false;

    if (WLMAKER_ACTION_APP_KEY == action_binding_ptr->action) {
        return _wlmaker_action_app_key(
            handle_ptr, action_binding_ptr->action_arg_ptr);
    }
    wlmaker_action_execute(
        handle_ptr->server_ptr,
        action_binding_ptr->action,
        action_binding_ptr->action_arg_ptr);
    return true;
}

/* ------------------------------------------------------------------------- */
/** @return Whether the session is locked. */
bool _wlmaker_action_locked(wlmaker_action_handle_t *handle_ptr)
{
    return (NULL != handle_ptr->server_ptr &&
            NULL != handle_ptr->server_ptr->desktop_ptr &&
            wlmtk_desktop_locked(handle_ptr->server_ptr->desktop_ptr));
}

/* ------------------------------------------------------------------------- */
/**
 * Tells whether a key binding is to run while the session is locked: None
 * that opens something behind the lock screen, or that acts on a window. But
 * locking (the command restarts a lock screen that ended unexpectedly), the
 * virtual terminals, volume and brightness.
 *
 * @param combo_ptr
 * @param action
 * @param add_logo            Whether Logo was added to all the bindings: It
 *                            does not count, then.
 */
bool _wlmaker_action_permitted_when_locked(
    const struct wlmim_keybinding_combo *combo_ptr,
    wlmaker_action_t action,
    bool add_logo)
{
    uint32_t modifiers = combo_ptr->modifiers;
    if (add_logo) modifiers &= ~(uint32_t)WLR_MODIFIER_LOGO;

    if (WLMAKER_ACTION_LOCK_SCREEN == action) return true;
    if (WLMAKER_ACTION_SWITCH_TO_VT1 <= action &&
        WLMAKER_ACTION_SWITCH_TO_VT12 >= action) return true;
    if (WLMAKER_ACTION_EXECUTE != action &&
        WLMAKER_ACTION_SHELL_EXECUTE != action) return false;

    switch (combo_ptr->keysym) {
    case XKB_KEY_XF86AudioRaiseVolume:
    case XKB_KEY_XF86AudioLowerVolume:
        // With Shift: Brightness, on keyboards without keys for it.
        return 0 == (modifiers & ~(uint32_t)WLR_MODIFIER_SHIFT);
    case XKB_KEY_XF86AudioMute:
    case XKB_KEY_XF86AudioMicMute:
    case XKB_KEY_XF86MonBrightnessUp:
    case XKB_KEY_XF86MonBrightnessDown:
        return 0 == modifiers;
    default:
        return false;
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Runs the command for a key, by the application in focus. See app_keys.h.
 *
 * @param handle_ptr
 * @param name_ptr            The key's name in the rules.
 *
 * @return false if the key is to be passed on to the client.
 */
bool _wlmaker_action_app_key(
    wlmaker_action_handle_t *handle_ptr,
    const char *name_ptr)
{
    if (NULL == handle_ptr || NULL == name_ptr) return false;
    wlmaker_server_t *server_ptr = handle_ptr->server_ptr;
    if (NULL == server_ptr || NULL == server_ptr->input_manager_ptr) {
        return false;
    }
    if (NULL == handle_ptr->app_keys_ptr) {
        handle_ptr->app_keys_ptr = wlmaker_app_keys_load();
        if (NULL == handle_ptr->app_keys_ptr) return false;
    }

    bool other;
    wlmtk_window_t *window_ptr = _wlmaker_action_focused_window(
        server_ptr, &other);
    const char *app_id_ptr = other ? "" : NULL;
    if (NULL != window_ptr) {
        app_id_ptr = wlmtk_window_get_app_id(window_ptr);
        if (NULL == app_id_ptr) app_id_ptr = "";
    }
    const char *command_ptr = wlmaker_app_keys_lookup(
        handle_ptr->app_keys_ptr, app_id_ptr, name_ptr);
    if (NULL == command_ptr) return NULL == app_id_ptr;
    if (0 == strcasecmp(command_ptr, "native")) return false;
    if (0 == strcasecmp(command_ptr, "none")) return true;
    if (0 == strncasecmp(command_ptr, "exec:", 5)) {
        wlmaker_action_execute(
            server_ptr, WLMAKER_ACTION_SHELL_EXECUTE,
            (void*)(command_ptr + 5 + strspn(command_ptr + 5, " ")));
        return true;
    }

    uint32_t modifiers;
    xkb_keysym_t keysym;
    _wlmaker_action_axis_t axis;
    if (!_wlmaker_keybindings_parse(
            command_ptr, &modifiers, &keysym, &axis) ||
        XKB_KEY_NoSymbol == keysym) {
        bs_log(BS_WARNING, "AppKey \"%s\": Invalid command \"%s\".",
               name_ptr, command_ptr);
        return true;
    }
    if (!wlmim_send_combo(server_ptr->input_manager_ptr, modifiers,
                          xkb_keysym_to_lower(keysym))) {
        bs_log(BS_INFO, "AppKey \"%s\": No key for \"%s\", or no focus.",
               name_ptr, command_ptr);
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/** Tells the input manager whether the focused client is a Chromium. */
bool _wlmaker_action_own_compose(void *ud_ptr)
{
    wlmaker_server_t *server_ptr = ud_ptr;
    bool other;
    if (NULL == server_ptr || NULL == server_ptr->desktop_ptr ||
        wlmtk_desktop_locked(server_ptr->desktop_ptr)) return false;
    wlmtk_window_t *window_ptr = _wlmaker_action_focused_window(
        server_ptr, &other);
    if (NULL == window_ptr) return false;
    const wlmtk_util_client_t *client_ptr = wlmtk_window_get_client_ptr(
        window_ptr);
    return NULL != client_ptr && wlmaker_app_keys_is_chromium(client_ptr->pid);
}

/* ------------------------------------------------------------------------- */
/**
 * Gets the window that the keys go to.
 *
 * @param server_ptr
 * @param other_ptr           Set to whether the keys go to something that is
 *                            not a window: A launcher, or another panel.
 *
 * @return The window, or NULL if there is none.
 */
wlmtk_window_t *_wlmaker_action_focused_window(
    wlmaker_server_t *server_ptr,
    bool *other_ptr)
{
    *other_ptr = false;
    if (NULL == server_ptr->wlr_seat_ptr ||
        NULL == server_ptr->desktop_ptr) return NULL;
    struct wlr_surface *wlr_surface_ptr =
        server_ptr->wlr_seat_ptr->keyboard_state.focused_surface;
    wlmtk_workspace_t *workspace_ptr = wlmtk_desktop_get_current_workspace(
        server_ptr->desktop_ptr);
    if (NULL == wlr_surface_ptr || NULL == workspace_ptr) return NULL;

    wlmtk_window_t *window_ptr = wlmtk_workspace_get_activated_window(
        workspace_ptr);
    if (NULL != window_ptr) {
        const wlmtk_util_client_t *client_ptr = wlmtk_window_get_client_ptr(
            window_ptr);
        pid_t pid = 0;
#if defined(WLMAKER_HAVE_XWAYLAND)
        // The surface's client is XWayland: The X11 client's PID is the X11
        // surface's. The window's dialogs and menus have the same.
        struct wlr_xwayland_surface *wlr_xwayland_surface_ptr =
            wlr_xwayland_surface_try_from_wlr_surface(wlr_surface_ptr);
        if (NULL != wlr_xwayland_surface_ptr) {
            pid = wlr_xwayland_surface_ptr->pid;
        } else
#endif  // defined(WLMAKER_HAVE_XWAYLAND)
        {
            wl_client_get_credentials(
                wl_resource_get_client(wlr_surface_ptr->resource),
                &pid, NULL, NULL);
        }
        if (NULL != client_ptr && client_ptr->pid == pid) return window_ptr;
    }
    *other_ptr = true;
    return NULL;
}

/* ------------------------------------------------------------------------- */
/** Idle callback for ReloadConfiguration. */
void _wlmaker_action_reload_idle(void *data_ptr)
{
    wlmaker_server_reload(data_ptr);
    wlmaker_zones_reload(((wlmaker_server_t*)data_ptr)->zones_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Parses the workspace number of WorkspaceSwitchTo and WindowToWorkspace.
 *
 * @param arg_ptr             The workspace's number, counting from 1.
 * @param index_ptr           Set to the workspace's index, counting from 0.
 *
 * @return true if `arg_ptr` holds a valid number.
 */
bool _wlmaker_action_workspace_index(const char *arg_ptr, size_t *index_ptr)
{
    if (NULL == arg_ptr) {
        bs_log(BS_WARNING, "Missing workspace number.");
        return false;
    }
    char *end_ptr = NULL;
    unsigned long number = strtoul(arg_ptr, &end_ptr, 10);
    if (end_ptr == arg_ptr || '\0' != *end_ptr || 0 == number) {
        bs_log(BS_WARNING, "Invalid workspace number \"%s\"", arg_ptr);
        return false;
    }
    *index_ptr = number - 1;
    return true;
}

/* ------------------------------------------------------------------------- */
bool wlmaker_action_theme_load_from_file(
    wlmaker_server_t *server_ptr,
    const char *fname_ptr)
{
    if (!wlmaker_theme_load(
            server_ptr->files_ptr,
            fname_ptr,
            server_ptr->style_ptr)) return false;

    // TODO(kaeser@gubbe.ch): Als update style for ...
    // - Dock
    // - Clip
    // - Cursor
    // - Tasklist

    bool rv = true;
    rv &= wlmtk_desktop_set_style(
        server_ptr->desktop_ptr,
        &server_ptr->style_ptr->desktop,
        wlmtk_window_style_to_ref(server_ptr->style_ptr->window_style_ptr),
        wlmtk_menu_style_to_ref(server_ptr->style_ptr->menu_style_ptr));

    if (NULL != server_ptr->root_menu_ptr) {
        wlmtk_menu_set_style(
            wlmaker_root_menu_menu(server_ptr->root_menu_ptr),
            wlmtk_menu_style_to_ref(server_ptr->style_ptr->menu_style_ptr));
        wlmtk_window_set_style(
            wlmaker_root_menu_window(server_ptr->root_menu_ptr),
            wlmtk_window_style_to_ref(server_ptr->style_ptr->window_style_ptr),
            wlmtk_menu_style_to_ref(server_ptr->style_ptr->menu_style_ptr));
        wlmaker_root_menu_restyle(server_ptr->root_menu_ptr);
    }

    rv &= wlmim_set_style(
        server_ptr->input_manager_ptr,
        &server_ptr->style_ptr->cursor);

    wl_signal_emit(&server_ptr->theme_changed_event, server_ptr->style_ptr);

    return rv;
}

/* == Unit tests =========================================================== */

static void test_keybindings_parse(bs_test_t *test_ptr);
static void test_default_keybindings(bs_test_t *test_ptr);
static void test_keybindings_formats(bs_test_t *test_ptr);
static void test_locked(bs_test_t *test_ptr);
static void test_workspace_index(bs_test_t *test_ptr);
static void test_wheel_bindings(bs_test_t *test_ptr);
static void test_shortcut(bs_test_t *test_ptr);

/** Test cases for key bindings. */
static const bs_test_case_t   wlmaker_action_test_cases[] = {
    { true, "parse", test_keybindings_parse },
    { true, "default_keybindings", test_default_keybindings },
    { true, "formats", test_keybindings_formats },
    { true, "locked", test_locked },
    { true, "workspace_index", test_workspace_index },
    { true, "wheel_bindings", test_wheel_bindings },
    { true, "shortcut", test_shortcut },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmaker_action_test_set = BS_TEST_SET(
    true, "action", wlmaker_action_test_cases);

/** Calls @ref _wlmaker_keybindings_parse, for keys: No wheel permitted. */
static bool _wlmaker_keybindings_parse_test(
    const char *string_ptr,
    uint32_t *modifiers_ptr,
    xkb_keysym_t *keysym_ptr)
{
    _wlmaker_action_axis_t axis;
    bool rv = _wlmaker_keybindings_parse(
        string_ptr, modifiers_ptr, keysym_ptr, &axis);
    return rv && _WLMAKER_ACTION_AXIS_NONE == axis;
}

/* ------------------------------------------------------------------------- */
/** Tests @ref _wlmaker_keybindings_parse. */
void test_keybindings_parse(bs_test_t *test_ptr)
{
    uint32_t m;
    xkb_keysym_t ks;
    _wlmaker_action_axis_t axis;

    // Wheel pseudo-keys.
    BS_TEST_VERIFY_TRUE(test_ptr, _wlmaker_keybindings_parse(
                            "Ctrl+Alt+WheelUp", &m, &ks, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, m);
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_WHEEL_UP, axis);
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_NoSymbol, ks);
    BS_TEST_VERIFY_TRUE(test_ptr, _wlmaker_keybindings_parse(
                            "wheeldown", &m, &ks, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_WHEEL_DOWN, axis);
    BS_TEST_VERIFY_FALSE(test_ptr, _wlmaker_keybindings_parse(
                             "Ctrl+WheelUp+A", &m, &ks, &axis));
    BS_TEST_VERIFY_FALSE(test_ptr, _wlmaker_keybindings_parse(
                             "WheelUp+WheelDown", &m, &ks, &axis));
    BS_TEST_VERIFY_TRUE(test_ptr, _wlmaker_keybindings_parse(
                            "Ctrl+Alt+0", &m, &ks, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_0, ks);
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_NONE, axis);

    // Lower- and upper case.
    BS_TEST_VERIFY_TRUE(test_ptr, _wlmaker_keybindings_parse_test("A", &m, &ks));
    BS_TEST_VERIFY_EQ(test_ptr, 0, m);
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_A, ks);
    BS_TEST_VERIFY_TRUE(test_ptr, _wlmaker_keybindings_parse_test("a", &m, &ks));
    BS_TEST_VERIFY_EQ(test_ptr, 0, m);
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_A, ks);

    // Modifier.
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_keybindings_parse_test("Ctrl+Logo+Q", &m, &ks));
    BS_TEST_VERIFY_EQ(test_ptr, WLR_MODIFIER_CTRL | WLR_MODIFIER_LOGO, m);
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_Q, ks);

    // Test some fancier keys.
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_keybindings_parse_test("Escape", &m, &ks));
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_Escape, ks);
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_keybindings_parse_test("XF86AudioLowerVolume", &m, &ks));
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_XF86AudioLowerVolume, ks);

    // Two keysyms, by case only. The exact one wins.
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_keybindings_parse_test("XF86ScreenSaver", &m, &ks));
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_XF86ScreenSaver, ks);
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_keybindings_parse_test("escape", &m, &ks));
    BS_TEST_VERIFY_EQ(test_ptr, XKB_KEY_Escape, ks);

    // Not peritted: Empty, just modifiers, more than one keysym.
    BS_TEST_VERIFY_FALSE(
        test_ptr, _wlmaker_keybindings_parse_test("", &m, &ks));
    BS_TEST_VERIFY_FALSE(
        test_ptr, _wlmaker_keybindings_parse_test("A+B", &m, &ks));
    BS_TEST_VERIFY_FALSE(
        test_ptr, _wlmaker_keybindings_parse_test("Shift+Ctrl", &m, &ks));
}

/* ------------------------------------------------------------------------- */
/** Tests the default configuration's 'KeyBindings' section. */
void test_default_keybindings(bs_test_t *test_ptr)
{
    wlmaker_server_t server = {
        .input_manager_ptr = wlmim_input_manager_create(
            NULL, NULL, NULL, NULL, NULL, NULL, NULL)
    };
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, server.input_manager_ptr);
    bspl_object_t *obj_ptr = bspl_create_object_from_plist_data(
        embedded_binary_default_configuration_data,
        embedded_binary_default_configuration_size);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, bspl_dict_from_object(obj_ptr));

    bspl_dict_t *dict_ptr = bspl_dict_get_dict(
        bspl_dict_from_object(obj_ptr), wlmaker_action_config_dict_key);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);

    wlmaker_action_handle_t *handle_ptr = wlmaker_action_bind_keys(
        &server, dict_ptr, false);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, handle_ptr);
    bspl_object_unref(obj_ptr);
    wlmaker_action_unbind_keys(handle_ptr);

    wlmim_input_manager_destroy(server.input_manager_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests string and array format keybindings. */
void test_keybindings_formats(bs_test_t *test_ptr)
{
    wlmaker_server_t server = {
        .input_manager_ptr = wlmim_input_manager_create(
            NULL, NULL, NULL, NULL, NULL, NULL, NULL)
    };
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, server.input_manager_ptr);
    bspl_object_t *obj_ptr;
    bspl_dict_t *dict_ptr;
    wlmaker_action_handle_t *handle_ptr;

    // Test: String format (original format).
    const char *string_format =
        "{ \"Logo+q\" = Quit; \"Logo+l\" = LockScreen; }";
    obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)string_format, strlen(string_format));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, obj_ptr);
    dict_ptr = bspl_dict_from_object(obj_ptr);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);
    handle_ptr = wlmaker_action_bind_keys(&server, dict_ptr, false);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, handle_ptr);
    wlmaker_action_unbind_keys(handle_ptr);
    bspl_object_unref(obj_ptr);

    // Test: Array format with command argument.
    const char *array_format =
        "{ \"Logo+Return\" = (Execute, \"/usr/bin/foot\"); }";
    obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)array_format, strlen(array_format));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, obj_ptr);
    dict_ptr = bspl_dict_from_object(obj_ptr);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);
    handle_ptr = wlmaker_action_bind_keys(&server, dict_ptr, false);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, handle_ptr);
    wlmaker_action_unbind_keys(handle_ptr);
    bspl_object_unref(obj_ptr);

    // Test: Array format, for running while the key is held.
    const char *repeat_format =
        "{ XF86AudioRaiseVolume = (Execute, \"/bin/true\", Repeat); }";
    obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)repeat_format, strlen(repeat_format));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, obj_ptr);
    dict_ptr = bspl_dict_from_object(obj_ptr);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);
    handle_ptr = wlmaker_action_bind_keys(&server, dict_ptr, false);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, handle_ptr);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        BS_CONTAINER_OF(handle_ptr->bindings.head_ptr,
                        _wlmaker_action_binding_t, qnode)->combo.repeat);
    wlmaker_action_unbind_keys(handle_ptr);
    bspl_object_unref(obj_ptr);

    // Test: Array format without command argument.
    const char *array_no_arg = "{ \"Logo+q\" = (Quit); }";
    obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)array_no_arg, strlen(array_no_arg));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, obj_ptr);
    dict_ptr = bspl_dict_from_object(obj_ptr);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);
    handle_ptr = wlmaker_action_bind_keys(&server, dict_ptr, false);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, handle_ptr);
    wlmaker_action_unbind_keys(handle_ptr);
    bspl_object_unref(obj_ptr);

    // Test: Mixed formats in one dict.
    const char *mixed_format =
        "{ \"Logo+q\" = Quit; \"Logo+Return\" = (Execute, \"/bin/sh\"); }";
    obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)mixed_format, strlen(mixed_format));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, obj_ptr);
    dict_ptr = bspl_dict_from_object(obj_ptr);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);
    handle_ptr = wlmaker_action_bind_keys(&server, dict_ptr, false);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, handle_ptr);
    wlmaker_action_unbind_keys(handle_ptr);
    bspl_object_unref(obj_ptr);

    // Test: Empty array should fail.
    const char *empty_array = "{ \"Logo+q\" = (); }";
    obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)empty_array, strlen(empty_array));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, obj_ptr);
    dict_ptr = bspl_dict_from_object(obj_ptr);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);
    handle_ptr = wlmaker_action_bind_keys(&server, dict_ptr, false);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, handle_ptr);
    bspl_object_unref(obj_ptr);

    // Test: Invalid action name should fail.
    const char *invalid_action = "{ \"Logo+q\" = NotAnAction; }";
    obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)invalid_action, strlen(invalid_action));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, obj_ptr);
    dict_ptr = bspl_dict_from_object(obj_ptr);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, dict_ptr);
    handle_ptr = wlmaker_action_bind_keys(&server, dict_ptr, false);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, handle_ptr);
    bspl_object_unref(obj_ptr);

    wlmim_input_manager_destroy(server.input_manager_ptr);
}

/* ------------------------------------------------------------------------- */
/** Verifies which keys run while the session is locked. */
void test_locked(bs_test_t *test_ptr)
{
    static const struct {
        const char *key_ptr; wlmaker_action_t action; bool permitted;
    } cases[] = {
        { "XF86ScreenSaver", WLMAKER_ACTION_LOCK_SCREEN, true },
        { "Ctrl+Alt+F2", WLMAKER_ACTION_SWITCH_TO_VT2, true },
        { "XF86AudioRaiseVolume", WLMAKER_ACTION_EXECUTE, true },
        { "Shift+XF86AudioRaiseVolume", WLMAKER_ACTION_EXECUTE, true },
        { "XF86AudioMute", WLMAKER_ACTION_SHELL_EXECUTE, true },
        // Opens a window: Not behind the lock screen.
        { "Shift+XF86AudioMute", WLMAKER_ACTION_EXECUTE, false },
        { "XF86Copy", WLMAKER_ACTION_APP_KEY, false },
        { "Logo+Return", WLMAKER_ACTION_LAUNCH_TERMINAL, false },
        { "Alt+F2", WLMAKER_ACTION_SHELL_EXECUTE, false },
        { "Ctrl+Alt+BackSpace", WLMAKER_ACTION_QUIT, false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct wlmim_keybinding_combo combo = {};
        BS_TEST_VERIFY_TRUE(
            test_ptr, _wlmaker_keybindings_parse_test(
                cases[i].key_ptr, &combo.modifiers, &combo.keysym));
        BS_TEST_VERIFY_EQ(
            test_ptr, cases[i].permitted,
            _wlmaker_action_permitted_when_locked(
                &combo, cases[i].action, false));
    }

    // With Logo added to all bindings: It does not count.
    struct wlmim_keybinding_combo combo = {};
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_keybindings_parse_test(
            "Logo+XF86AudioMute", &combo.modifiers, &combo.keysym));
    BS_TEST_VERIFY_FALSE(
        test_ptr, _wlmaker_action_permitted_when_locked(
            &combo, WLMAKER_ACTION_EXECUTE, false));
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_action_permitted_when_locked(
            &combo, WLMAKER_ACTION_EXECUTE, true));
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_keybindings_parse_test(
            "Logo+Shift+XF86AudioLowerVolume", &combo.modifiers,
            &combo.keysym));
    BS_TEST_VERIFY_TRUE(
        test_ptr, _wlmaker_action_permitted_when_locked(
            &combo, WLMAKER_ACTION_EXECUTE, true));
    BS_TEST_VERIFY_FALSE(
        test_ptr, _wlmaker_action_permitted_when_locked(
            &combo, WLMAKER_ACTION_LAUNCH_TERMINAL, true));
}

/* ------------------------------------------------------------------------- */
/** Tests @ref _wlmaker_action_workspace_index. */
void test_workspace_index(bs_test_t *test_ptr)
{
    size_t i = 42;
    BS_TEST_VERIFY_TRUE(test_ptr, _wlmaker_action_workspace_index("1", &i));
    BS_TEST_VERIFY_EQ(test_ptr, 0, i);
    BS_TEST_VERIFY_TRUE(test_ptr, _wlmaker_action_workspace_index("10", &i));
    BS_TEST_VERIFY_EQ(test_ptr, 9, i);

    BS_TEST_VERIFY_FALSE(test_ptr, _wlmaker_action_workspace_index(NULL, &i));
    BS_TEST_VERIFY_FALSE(test_ptr, _wlmaker_action_workspace_index("", &i));
    BS_TEST_VERIFY_FALSE(test_ptr, _wlmaker_action_workspace_index("0", &i));
    BS_TEST_VERIFY_FALSE(test_ptr, _wlmaker_action_workspace_index("2x", &i));
    BS_TEST_VERIFY_EQ(test_ptr, 9, i);

    // Both actions take the workspace's number as argument.
    wlmaker_server_t server = {
        .input_manager_ptr = wlmim_input_manager_create(
            NULL, NULL, NULL, NULL, NULL, NULL, NULL)
    };
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, server.input_manager_ptr);
    const char *s = "{ \"Alt+1\" = (WorkspaceSwitchTo, \"1\"); "
        "\"Shift+Alt+1\" = (WindowToWorkspace, \"1\"); }";
    bspl_object_t *obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)s, strlen(s));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, obj_ptr);
    wlmaker_action_handle_t *handle_ptr = wlmaker_action_bind_keys(
        &server, bspl_dict_from_object(obj_ptr), false);
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, handle_ptr);
    if (NULL != handle_ptr) wlmaker_action_unbind_keys(handle_ptr);
    bspl_object_unref(obj_ptr);
    wlmim_input_manager_destroy(server.input_manager_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests the text of the keys bound to an action, and which one is chosen. */
void test_shortcut(bs_test_t *test_ptr)
{
    static const struct {
        wlmaker_action_t action;
        const char *arg_ptr;
        const char *expected_ptr;
    } cases[] = {
        { WLMAKER_ACTION_SHELL_EXECUTE, "files", "Super+E" },
        { WLMAKER_ACTION_SHELL_EXECUTE, "terminal", "Ctrl+Alt+T" },
        { WLMAKER_ACTION_SHELL_EXECUTE, "sound", "AudioMedia" },
        { WLMAKER_ACTION_SHELL_EXECUTE, "other", NULL },
        { WLMAKER_ACTION_SHELL_EXECUTE, NULL, NULL },
        { WLMAKER_ACTION_LOCK_SCREEN, NULL, "Super+Esc" },
        { WLMAKER_ACTION_WORKSPACE_TO_NEXT, NULL, "Super+Ctrl+Shift+Right" },
        { WLMAKER_ACTION_ZOOM_IN, NULL, "Ctrl++" },
        { WLMAKER_ACTION_QUIT, NULL, NULL },
    };
    wlmaker_server_t server = {
        .input_manager_ptr = wlmim_input_manager_create(
            NULL, NULL, NULL, NULL, NULL, NULL, NULL)
    };
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, server.input_manager_ptr);
    const char *c =
        "{ \"Logo+E\" = (ShellExecute, files);"
        " \"Ctrl+Alt+Shift+x\" = (ShellExecute, terminal);"
        " \"Alt+Ctrl+t\" = (ShellExecute, terminal);"
        " \"F9\" = (ShellExecute, terminal);"
        " \"XF86AudioMedia\" = (ShellExecute, sound);"
        " \"Logo+Escape\" = LockScreen;"
        " \"Shift+Ctrl+Logo+Right\" = WorkspaceNext;"
        " \"Ctrl+WheelUp\" = ZoomIn;"
        " \"Ctrl+plus\" = ZoomIn; }";
    bspl_object_t *obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)c, strlen(c));
    wlmaker_action_handle_t *handle_ptr = wlmaker_action_bind_keys(
        &server, bspl_dict_from_object(obj_ptr), false);
    bspl_object_unref(obj_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, handle_ptr);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char *text_ptr = wlmaker_action_shortcut(
            handle_ptr, cases[i].action, cases[i].arg_ptr);
        if (NULL == cases[i].expected_ptr) {
            BS_TEST_VERIFY_EQ(test_ptr, NULL, text_ptr);
        } else {
            BS_TEST_VERIFY_STREQ(
                test_ptr, cases[i].expected_ptr, text_ptr);
        }
        free(text_ptr);
    }
    wlmaker_action_unbind_keys(handle_ptr);
    wlmim_input_manager_destroy(server.input_manager_ptr);
}

/* ------------------------------------------------------------------------- */
/** Tests wheel bindings: Matching of modifiers, direction and amounts. */
void test_wheel_bindings(bs_test_t *test_ptr)
{
    wlmaker_server_t server = {
        .input_manager_ptr = wlmim_input_manager_create(
            NULL, NULL, NULL, NULL, NULL, NULL, NULL)
    };
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, server.input_manager_ptr);
    const char *c = "{ \"Ctrl+Alt+WheelUp\" = None; \"Ctrl+Alt+0\" = None; }";
    bspl_object_t *obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)c, strlen(c));
    wlmaker_action_handle_t *handle_ptr = wlmaker_action_bind_keys(
        &server, bspl_dict_from_object(obj_ptr), false);
    bspl_object_unref(obj_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, handle_ptr);

    const uint32_t ca = WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT;
    struct wlr_pointer_axis_event up = {
        .orientation = WL_POINTER_AXIS_VERTICAL_SCROLL,
        .delta = -15, .delta_discrete = -WLR_POINTER_AXIS_DISCRETE_STEP };
    struct wlr_pointer_axis_event down = up;
    down.delta = 15;
    down.delta_discrete = WLR_POINTER_AXIS_DISCRETE_STEP;
    struct wlr_pointer_axis_event left = up;
    left.orientation = WL_POINTER_AXIS_HORIZONTAL_SCROLL;
    struct wlr_pointer_axis_event stop = up;
    stop.delta = 0;
    stop.delta_discrete = 0;

    // Without the modifiers, or other ones: Passed on to the clients.
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_action_process_axis(
                             handle_ptr, &up, 0));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_action_process_axis(
                             handle_ptr, &up, WLR_MODIFIER_CTRL));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_action_process_axis(
                             handle_ptr, &up, ca | WLR_MODIFIER_SHIFT));
    // Bound: Taken. Num Lock and Caps Lock do not matter.
    BS_TEST_VERIFY_TRUE(test_ptr, wlmaker_action_process_axis(
                            handle_ptr, &up, ca));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmaker_action_process_axis(
                            handle_ptr, &up,
                            ca | WLR_MODIFIER_MOD2 | WLR_MODIFIER_CAPS));
    // Unbound direction, other axis: Passed on. Scroll stop: Taken.
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_action_process_axis(
                             handle_ptr, &down, ca));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_action_process_axis(
                             handle_ptr, &left, ca));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmaker_action_process_axis(
                            handle_ptr, &stop, ca));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_action_process_axis(
                             NULL, &up, ca));

    // While locked: Passed on, to the lock screen.
    struct wl_display *display_ptr = wl_display_create();
    struct wlr_scene *wlr_scene_ptr = wlr_scene_create();
    struct wlr_output_layout *wlr_output_layout_ptr =
        wlr_output_layout_create(display_ptr);
    static const struct wlmtk_desktop_style desktop_style = {};
    static const struct wlmtk_tile_style tile_style = {};
    server.desktop_ptr = wlmtk_desktop_create(
        wlr_scene_ptr, &desktop_style, wlr_output_layout_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, server.desktop_ptr);
    wlmtk_workspace_t *workspace_ptr = wlmtk_workspace_create(
        wlr_output_layout_ptr, "w", &tile_style);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, workspace_ptr);
    wlmtk_desktop_add_workspace(server.desktop_ptr, workspace_ptr);
    wlmtk_container_t lock;
    BS_TEST_VERIFY_TRUE_OR_RETURN(test_ptr, wlmtk_container_init(&lock));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmaker_action_process_axis(
                            handle_ptr, &up, ca));
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmtk_desktop_lock(server.desktop_ptr, &lock.super_element));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmaker_action_process_axis(
                             handle_ptr, &up, ca));
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmtk_desktop_unlock(server.desktop_ptr, &lock.super_element));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmaker_action_process_axis(
                            handle_ptr, &up, ca));
    wlmtk_container_fini(&lock);
    wlmtk_desktop_destroy(server.desktop_ptr);
    server.desktop_ptr = NULL;
    wlr_output_layout_destroy(wlr_output_layout_ptr);
    wlr_scene_node_destroy(&wlr_scene_ptr->tree.node);
    wl_display_destroy(display_ptr);

    // Amounts: Notches, high-resolution parts, touchpad units.
    _wlmaker_action_axis_t axis;
    BS_TEST_VERIFY_EQ(test_ptr, 1.0, _wlmaker_action_axis_value(&up, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_WHEEL_UP, axis);
    BS_TEST_VERIFY_EQ(test_ptr, 1.0, _wlmaker_action_axis_value(&left, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_WHEEL_LEFT, axis);
    struct wlr_pointer_axis_event e = down;
    e.delta_discrete = WLR_POINTER_AXIS_DISCRETE_STEP / 4;
    BS_TEST_VERIFY_EQ(test_ptr, 0.25, _wlmaker_action_axis_value(&e, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_WHEEL_DOWN, axis);
    e.delta_discrete = 0;
    e.delta = -7.5;
    BS_TEST_VERIFY_EQ(test_ptr, 0.5, _wlmaker_action_axis_value(&e, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_WHEEL_UP, axis);
    BS_TEST_VERIFY_EQ(test_ptr, 0.0, _wlmaker_action_axis_value(&stop, &axis));
    BS_TEST_VERIFY_EQ(test_ptr, _WLMAKER_ACTION_AXIS_NONE, axis);

    wlmaker_action_unbind_keys(handle_ptr);
    wlmim_input_manager_destroy(server.input_manager_ptr);
}

/* == End of action.c ====================================================== */
