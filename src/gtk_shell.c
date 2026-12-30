/* ========================================================================= */
/**
 * @file gtk_shell.c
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
#include "gtk_shell.h"

#include <libbase/libbase.h>
#include <stdint.h>
#include <stdlib.h>
#include <wayland-server-protocol.h>
#define WLR_USE_UNSTABLE
#include <wlr/types/wlr_compositor.h>
#undef WLR_USE_UNSTABLE

#include "gtk-shell-server-protocol.h"
#include "toolkit/toolkit.h"
#include "xdg_toplevel.h"

/* == Declarations ========================================================= */

/** State of a `gtk_surface1`. */
typedef struct {
    /** The surface. NULL once that one is destroyed. */
    struct wlr_surface        *wlr_surface_ptr;
    /** Listener for the `destroy` signal of the surface. */
    struct wl_listener        surface_destroy_listener;
} wlmaker_gtk_surface_t;

static void _wlmaker_gtk_shell_bind(
    struct wl_client *wl_client_ptr,
    void *data_ptr,
    uint32_t version,
    uint32_t id);
static void _wlmaker_gtk_shell_handle_get_gtk_surface(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    uint32_t id,
    struct wl_resource *surface_resource_ptr);
static void _wlmaker_gtk_shell_handle_set_startup_id(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    const char *startup_id_ptr);
static void _wlmaker_gtk_shell_handle_system_bell(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    struct wl_resource *gtk_surface_resource_ptr);

static void _wlmaker_gtk_surface_resource_destroy(
    struct wl_resource *wl_resource_ptr);
static void _wlmaker_gtk_surface_handle_surface_destroy(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_gtk_surface_handle_set_dbus_properties(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    const char *application_id_ptr,
    const char *app_menu_path_ptr,
    const char *menubar_path_ptr,
    const char *window_object_path_ptr,
    const char *application_object_path_ptr,
    const char *unique_bus_name_ptr);
static void _wlmaker_gtk_surface_handle_set_modal(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr);
static void _wlmaker_gtk_surface_handle_unset_modal(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr);
static void _wlmaker_gtk_surface_handle_present(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    uint32_t time);

/* == Data ================================================================= */

/** Implementation of the requests of `gtk_shell1`. */
static const struct gtk_shell1_interface _wlmaker_gtk_shell_implementation = {
    .get_gtk_surface = _wlmaker_gtk_shell_handle_get_gtk_surface,
    .set_startup_id = _wlmaker_gtk_shell_handle_set_startup_id,
    .system_bell = _wlmaker_gtk_shell_handle_system_bell,
};

/** Implementation of the requests of `gtk_surface1`. */
static const struct gtk_surface1_interface
_wlmaker_gtk_surface_implementation = {
    .set_dbus_properties = _wlmaker_gtk_surface_handle_set_dbus_properties,
    .set_modal = _wlmaker_gtk_surface_handle_set_modal,
    .unset_modal = _wlmaker_gtk_surface_handle_unset_modal,
    .present = _wlmaker_gtk_surface_handle_present,
};

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
bool wlmaker_gtk_shell_create(struct wl_display *wl_display_ptr)
{
    return NULL != wl_global_create(
        wl_display_ptr,
        &gtk_shell1_interface,
        1,
        NULL,
        _wlmaker_gtk_shell_bind);
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Binds the global for the client. There are no menus outside the window. */
void _wlmaker_gtk_shell_bind(
    struct wl_client *wl_client_ptr,
    __UNUSED__ void *data_ptr,
    uint32_t version,
    uint32_t id)
{
    struct wl_resource *wl_resource_ptr = wl_resource_create(
        wl_client_ptr, &gtk_shell1_interface, version, id);
    if (NULL == wl_resource_ptr) {
        wl_client_post_no_memory(wl_client_ptr);
        return;
    }
    wl_resource_set_implementation(
        wl_resource_ptr, &_wlmaker_gtk_shell_implementation, NULL, NULL);
    gtk_shell1_send_capabilities(wl_resource_ptr, 0);
}

/* ------------------------------------------------------------------------- */
/** Implements `get_gtk_surface`. */
void _wlmaker_gtk_shell_handle_get_gtk_surface(
    struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr,
    uint32_t id,
    struct wl_resource *surface_resource_ptr)
{
    wlmaker_gtk_surface_t *gtk_surface_ptr = logged_calloc(
        1, sizeof(wlmaker_gtk_surface_t));
    if (NULL == gtk_surface_ptr) {
        wl_client_post_no_memory(wl_client_ptr);
        return;
    }
    struct wl_resource *gtk_surface_resource_ptr = wl_resource_create(
        wl_client_ptr, &gtk_surface1_interface,
        wl_resource_get_version(wl_resource_ptr), id);
    if (NULL == gtk_surface_resource_ptr) {
        free(gtk_surface_ptr);
        wl_client_post_no_memory(wl_client_ptr);
        return;
    }
    gtk_surface_ptr->wlr_surface_ptr = wlr_surface_from_resource(
        surface_resource_ptr);
    wlmtk_util_connect_listener_signal(
        &gtk_surface_ptr->wlr_surface_ptr->events.destroy,
        &gtk_surface_ptr->surface_destroy_listener,
        _wlmaker_gtk_surface_handle_surface_destroy);
    wl_resource_set_implementation(
        gtk_surface_resource_ptr,
        &_wlmaker_gtk_surface_implementation,
        gtk_surface_ptr,
        _wlmaker_gtk_surface_resource_destroy);
}

/* ------------------------------------------------------------------------- */
/** Implements `set_startup_id`. GTK uses `xdg_activation_v1`, if there. */
void _wlmaker_gtk_shell_handle_set_startup_id(
    __UNUSED__ struct wl_client *wl_client_ptr,
    __UNUSED__ struct wl_resource *wl_resource_ptr,
    __UNUSED__ const char *startup_id_ptr)
{
}

/* ------------------------------------------------------------------------- */
/** Implements `system_bell`: There is none. */
void _wlmaker_gtk_shell_handle_system_bell(
    __UNUSED__ struct wl_client *wl_client_ptr,
    __UNUSED__ struct wl_resource *wl_resource_ptr,
    __UNUSED__ struct wl_resource *gtk_surface_resource_ptr)
{
}

/* ------------------------------------------------------------------------- */
/** Destructor of the resource of a `gtk_surface1`. */
void _wlmaker_gtk_surface_resource_destroy(
    struct wl_resource *wl_resource_ptr)
{
    wlmaker_gtk_surface_t *gtk_surface_ptr = wl_resource_get_user_data(
        wl_resource_ptr);
    wlmtk_util_disconnect_listener(&gtk_surface_ptr->surface_destroy_listener);
    free(gtk_surface_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * The surface is destroyed. The `gtk_surface1` may stay until the client
 * disconnects: Version 1 has no request to destroy it.
 */
void _wlmaker_gtk_surface_handle_surface_destroy(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_gtk_surface_t *gtk_surface_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_gtk_surface_t, surface_destroy_listener);
    wlmtk_util_disconnect_listener(&gtk_surface_ptr->surface_destroy_listener);
    gtk_surface_ptr->wlr_surface_ptr = NULL;
}

/* ------------------------------------------------------------------------- */
/** Implements `set_dbus_properties`: For menus outside the window. */
void _wlmaker_gtk_surface_handle_set_dbus_properties(
    __UNUSED__ struct wl_client *wl_client_ptr,
    __UNUSED__ struct wl_resource *wl_resource_ptr,
    __UNUSED__ const char *application_id_ptr,
    __UNUSED__ const char *app_menu_path_ptr,
    __UNUSED__ const char *menubar_path_ptr,
    __UNUSED__ const char *window_object_path_ptr,
    __UNUSED__ const char *application_object_path_ptr,
    __UNUSED__ const char *unique_bus_name_ptr)
{
}

/* ------------------------------------------------------------------------- */
/**
 * Sets whether the window of the surface is modal. GTK creates the toplevel
 * before the `gtk_surface1`, so there is a window.
 */
static void _wlmaker_gtk_surface_set_modal(
    struct wl_resource *wl_resource_ptr,
    bool modal)
{
    wlmaker_gtk_surface_t *gtk_surface_ptr = wl_resource_get_user_data(
        wl_resource_ptr);
    wlmtk_window_t *window_ptr = wlmaker_xdg_toplevel_window_from_wlr_surface(
        gtk_surface_ptr->wlr_surface_ptr);
    if (NULL != window_ptr) wlmtk_window_set_modal(window_ptr, modal);
}

/* ------------------------------------------------------------------------- */
/** Implements `set_modal`. */
void _wlmaker_gtk_surface_handle_set_modal(
    __UNUSED__ struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr)
{
    _wlmaker_gtk_surface_set_modal(wl_resource_ptr, true);
}

/* ------------------------------------------------------------------------- */
/** Implements `unset_modal`. */
void _wlmaker_gtk_surface_handle_unset_modal(
    __UNUSED__ struct wl_client *wl_client_ptr,
    struct wl_resource *wl_resource_ptr)
{
    _wlmaker_gtk_surface_set_modal(wl_resource_ptr, false);
}

/* ------------------------------------------------------------------------- */
/** Implements `present`. GTK uses `xdg_activation_v1`, if there. */
void _wlmaker_gtk_surface_handle_present(
    __UNUSED__ struct wl_client *wl_client_ptr,
    __UNUSED__ struct wl_resource *wl_resource_ptr,
    __UNUSED__ uint32_t time)
{
}

/* == End of gtk_shell.c =================================================== */
