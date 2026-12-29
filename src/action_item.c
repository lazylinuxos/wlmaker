/* ========================================================================= */
/**
 * @file action_item.c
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

#include "action_item.h"

#include <libbase/libbase.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>

#include "input/manager.h"
#include "root_menu.h"

/* == Declarations ========================================================= */

/** State of an action item that triggers a @ref wlmaker_action_t. */
struct _wlmaker_action_item_t {
    /** Composed from a menu item. */
    wlmtk_menu_item_t         *menu_item_ptr;

    /** Action to execute when triggered. */
    wlmaker_action_t          action;
    /** Argument for the action. May be NULL. */
    char                      *action_arg_ptr;
    /** Back-link to @ref wlmaker_server_t, for executing the action. */
    wlmaker_server_t          *server_ptr;

    /** Listener for @ref wlmtk_menu_item_events_t::triggered. */
    struct wl_listener        triggered_listener;
    /** Listener for @ref wlmtk_menu_item_events_t::destroy. */
    struct wl_listener        destroy_listener;
    /** Node of @ref _wlmaker_action_items. */
    bs_dllist_node_t          dlnode;
};

/** All action items of menu items, to update the shortcuts they show. */
static bs_dllist_t _wlmaker_action_items;

static void _wlmaker_action_item_attach(
    wlmaker_action_item_t *action_item_ptr);
static void _wlmaker_action_item_detach(
    wlmaker_action_item_t *action_item_ptr);
static void _wlmaker_action_item_update_shortcut(
    wlmaker_action_item_t *action_item_ptr);

static void _wlmaker_action_item_destroy(
    wlmaker_action_item_t *action_item_ptr);

static void _wlmaker_action_item_handle_triggered(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void _wlmaker_action_item_handle_destroy(
    struct wl_listener *listener_ptr,
    void *data_ptr);

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmaker_action_item_t *wlmaker_action_item_create(
    const char *text_ptr,
    wlmtk_menu_style_ref_t *style_ref_ptr,
    wlmaker_action_t action,
    const char *action_arg_ptr,
    wlmaker_server_t *server_ptr)
{
    wlmaker_action_item_t *action_item_ptr = logged_calloc(
        1, sizeof(wlmaker_action_item_t));
    if (NULL == action_item_ptr) return NULL;
    action_item_ptr->action = action;
    if (NULL != action_arg_ptr) {
        action_item_ptr->action_arg_ptr = logged_strdup(action_arg_ptr);
        if (NULL == action_item_ptr->action_arg_ptr) {
            _wlmaker_action_item_destroy(action_item_ptr);
            return NULL;
        }
    }
    action_item_ptr->server_ptr = server_ptr;

    action_item_ptr->menu_item_ptr = wlmtk_menu_item_create(style_ref_ptr);
    if (NULL == action_item_ptr->menu_item_ptr) {
        _wlmaker_action_item_destroy(action_item_ptr);
        return NULL;
    }
    _wlmaker_action_item_attach(action_item_ptr);

    if (!wlmtk_menu_item_set_text(action_item_ptr->menu_item_ptr, text_ptr)) {
        _wlmaker_action_item_destroy(action_item_ptr);
        return NULL;
    }

    return action_item_ptr;
}

/* ------------------------------------------------------------------------- */
wlmaker_action_item_t *wlmaker_action_item_create_from_desc(
    const wlmaker_action_item_desc_t *desc_ptr,
    void *dest_ptr,
    wlmtk_menu_style_ref_t *style_ref_ptr,
    wlmaker_server_t *server_ptr)
{
    wlmaker_action_item_t *action_item_ptr = wlmaker_action_item_create(
        desc_ptr->text_ptr,
        style_ref_ptr,
        desc_ptr->action,
        NULL,
        server_ptr);
    if (NULL == action_item_ptr) return NULL;

    *(wlmaker_action_item_t**)(
        (uint8_t*)dest_ptr + desc_ptr->destination_ofs) = action_item_ptr;
    return action_item_ptr;
}

/* ------------------------------------------------------------------------- */
wlmtk_menu_item_t *wlmaker_action_item_menu_item(
    wlmaker_action_item_t *action_item_ptr)
{
    return action_item_ptr->menu_item_ptr;
}

/* ------------------------------------------------------------------------- */
bool wlmaker_menu_item_bind_action(
    wlmtk_menu_item_t* menu_item_ptr,
    wlmaker_action_t action,
    const char *action_arg_ptr,
    wlmaker_server_t *server_ptr)
{
    wlmaker_action_item_t *action_item_ptr = logged_calloc(
        1, sizeof(wlmaker_action_item_t));
    if (NULL == action_item_ptr) return false;

    action_item_ptr->action = action;
    if (NULL != action_arg_ptr) {
        action_item_ptr->action_arg_ptr = logged_strdup(action_arg_ptr);
        if (NULL == action_item_ptr->action_arg_ptr) {
            _wlmaker_action_item_destroy(action_item_ptr);
            return false;
        }
    }
    action_item_ptr->server_ptr = server_ptr;

    action_item_ptr->menu_item_ptr = BS_ASSERT_NOTNULL(menu_item_ptr);
    _wlmaker_action_item_attach(action_item_ptr);

    return true;
}

/* ------------------------------------------------------------------------- */
void wlmaker_action_items_update_shortcuts(void)
{
    for (bs_dllist_node_t *dlnode_ptr = _wlmaker_action_items.head_ptr;
         NULL != dlnode_ptr;
         dlnode_ptr = dlnode_ptr->next_ptr) {
        _wlmaker_action_item_update_shortcut(
            BS_CONTAINER_OF(dlnode_ptr, wlmaker_action_item_t, dlnode));
    }
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** Follows the menu item, and shows the shortcut with it. */
void _wlmaker_action_item_attach(wlmaker_action_item_t *action_item_ptr)
{
    wlmtk_util_connect_listener_signal(
        &wlmtk_menu_item_events(action_item_ptr->menu_item_ptr)->triggered,
        &action_item_ptr->triggered_listener,
        _wlmaker_action_item_handle_triggered);
    wlmtk_util_connect_listener_signal(
        &wlmtk_menu_item_events(action_item_ptr->menu_item_ptr)->destroy,
        &action_item_ptr->destroy_listener,
        _wlmaker_action_item_handle_destroy);
    bs_dllist_push_back(&_wlmaker_action_items, &action_item_ptr->dlnode);
    _wlmaker_action_item_update_shortcut(action_item_ptr);
}

/* ------------------------------------------------------------------------- */
/** Undoes @ref _wlmaker_action_item_attach. */
void _wlmaker_action_item_detach(wlmaker_action_item_t *action_item_ptr)
{
    bs_dllist_remove(&_wlmaker_action_items, &action_item_ptr->dlnode);
    wlmtk_util_disconnect_listener(&action_item_ptr->destroy_listener);
    wlmtk_util_disconnect_listener(&action_item_ptr->triggered_listener);
}

/* ------------------------------------------------------------------------- */
/** Shows the keys bound to the item's action, or none before keys are bound. */
void _wlmaker_action_item_update_shortcut(
    wlmaker_action_item_t *action_item_ptr)
{
    if (NULL == action_item_ptr->server_ptr ||
        NULL == action_item_ptr->server_ptr->action_handle_ptr) return;
    char *shortcut_ptr = wlmaker_action_shortcut(
        action_item_ptr->server_ptr->action_handle_ptr,
        action_item_ptr->action,
        action_item_ptr->action_arg_ptr);
    wlmtk_menu_item_set_shortcut(action_item_ptr->menu_item_ptr, shortcut_ptr);
    free(shortcut_ptr);
}

/* ------------------------------------------------------------------------- */
/** dtor for @ref wlmaker_action_item_t. */
void _wlmaker_action_item_destroy(wlmaker_action_item_t *action_item_ptr)
{
    if (NULL != action_item_ptr->menu_item_ptr) {
        _wlmaker_action_item_detach(action_item_ptr);

        wlmtk_menu_item_destroy(action_item_ptr->menu_item_ptr);
        action_item_ptr->menu_item_ptr = NULL;
    }

    if (NULL != action_item_ptr->action_arg_ptr) {
        free(action_item_ptr->action_arg_ptr);
        action_item_ptr->action_arg_ptr = NULL;
    }
    free(action_item_ptr);
}

/* ------------------------------------------------------------------------- */
/** Handles @ref wlmtk_menu_item_events_t::triggered. Triggers the action */
void _wlmaker_action_item_handle_triggered(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_action_item_t *action_item_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_action_item_t, triggered_listener);

    wlmaker_action_execute(
        action_item_ptr->server_ptr,
        action_item_ptr->action,
        action_item_ptr->action_arg_ptr);

    if (NULL != action_item_ptr->server_ptr->root_menu_ptr &&
        !wlmaker_root_menu_pinned(action_item_ptr->server_ptr->root_menu_ptr)) {
        wlmtk_menu_set_open(
            wlmaker_root_menu_menu(action_item_ptr->server_ptr->root_menu_ptr),
            false);
    }
}

/* ------------------------------------------------------------------------- */
/** Handles @ref wlmtk_menu_item_events_t::destroy. Destroy the action item. */
void _wlmaker_action_item_handle_destroy(
    struct wl_listener *listener_ptr,
    __UNUSED__ void *data_ptr)
{
    wlmaker_action_item_t *action_item_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmaker_action_item_t, destroy_listener);

    // Clear the reference to the menu item. It is already being destroyed.
    _wlmaker_action_item_detach(action_item_ptr);
    action_item_ptr->menu_item_ptr = NULL;
    _wlmaker_action_item_destroy(action_item_ptr);
}

/* == Unit tests =========================================================== */

static void _wlmaker_action_item_test_create(bs_test_t *test_ptr);
static void _wlmaker_action_item_test_menu_dtor(bs_test_t *test_ptr);
static void _wlmaker_action_item_test_bind(bs_test_t *test_ptr);
static void _wlmaker_action_item_test_shortcut(bs_test_t *test_ptr);

/** Test cases for action items. */
static const bs_test_case_t   wlmaker_action_item_test_cases[] = {
    { true, "create", _wlmaker_action_item_test_create },
    { true, "menu_dtor", _wlmaker_action_item_test_menu_dtor },
    { true, "bind", _wlmaker_action_item_test_bind },
    { true, "shortcut", _wlmaker_action_item_test_shortcut },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmaker_action_item_test_set = BS_TEST_SET(
    true, "action_item", wlmaker_action_item_test_cases);

/** Test data: style for the menu item. */
static const struct wlmtk_menu_style _wlmaker_action_item_menu_style = {};
/** Test data: Descriptor for the action item used in tests. */
static const wlmaker_action_item_desc_t _wlmaker_action_item_desc = {
    "text", 42, NULL, 0
};

/* ------------------------------------------------------------------------- */
/** Tests creation the menu item. */
void _wlmaker_action_item_test_create(bs_test_t *test_ptr)
{
    wlmaker_action_item_t *ai_ptr = NULL;
    wlmaker_server_t server = {};

    struct wlmtk_menu_style *s = wlmtk_menu_style_create();
    *s = _wlmaker_action_item_menu_style;
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmaker_action_item_create_from_desc(
            &_wlmaker_action_item_desc,
            &ai_ptr,
            wlmtk_menu_style_to_ref(s),
            &server));
    BS_TEST_VERIFY_NEQ(test_ptr, NULL, ai_ptr);
    _wlmaker_action_item_destroy(ai_ptr);
    wlmtk_menu_style_ref_release(wlmtk_menu_style_to_ref(s));
}

/* ------------------------------------------------------------------------- */
/** Tests that dtors are called as deisred from the menu. */
void _wlmaker_action_item_test_menu_dtor(bs_test_t *test_ptr)
{
    wlmtk_menu_t *menu_ptr;
    wlmaker_action_item_t *ai_ptr;
    wlmaker_server_t server = {};

    struct wlmtk_menu_style *s = wlmtk_menu_style_create();
    *s = _wlmaker_action_item_menu_style;
    menu_ptr = wlmtk_menu_create(wlmtk_menu_style_to_ref(s));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, menu_ptr);

    ai_ptr = wlmaker_action_item_create_from_desc(
        &_wlmaker_action_item_desc,
        &ai_ptr,
        wlmtk_menu_style_to_ref(s),
        &server);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ai_ptr);
    wlmtk_menu_add_item(menu_ptr, wlmaker_action_item_menu_item(ai_ptr));

    wlmtk_menu_destroy(menu_ptr);
    wlmtk_menu_style_ref_release(wlmtk_menu_style_to_ref(s));
}

/* ------------------------------------------------------------------------- */
/** Tests that binding works and cleanup leaves no leaks. */
void _wlmaker_action_item_test_bind(bs_test_t *test_ptr)
{
    struct wlmtk_menu_style *s = wlmtk_menu_style_create();
    *s = _wlmaker_action_item_menu_style;
    wlmtk_menu_item_t *menu_item_ptr = wlmtk_menu_item_create(
        wlmtk_menu_style_to_ref(s));

    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, menu_item_ptr);
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmaker_menu_item_bind_action(menu_item_ptr, 42, 0, NULL));
    wlmtk_menu_item_destroy(menu_item_ptr);
    wlmtk_menu_style_ref_release(wlmtk_menu_style_to_ref(s));
}

/* ------------------------------------------------------------------------- */
/** Binds `keys_ptr` as the server's keys, in place of the former ones. */
static void _test_bind_keys(wlmaker_server_t *server_ptr, const char *keys_ptr)
{
    bspl_object_t *obj_ptr = bspl_create_object_from_plist_data(
        (const uint8_t*)keys_ptr, strlen(keys_ptr));
    wlmaker_action_handle_t *handle_ptr = wlmaker_action_bind_keys(
        server_ptr, bspl_dict_from_object(obj_ptr), false);
    bspl_object_unref(obj_ptr);
    if (NULL != server_ptr->action_handle_ptr) {
        wlmaker_action_unbind_keys(server_ptr->action_handle_ptr);
    }
    server_ptr->action_handle_ptr = handle_ptr;
}

/** Tests that items show the keys, and follow a change of the bindings. */
void _wlmaker_action_item_test_shortcut(bs_test_t *test_ptr)
{
    struct wlmtk_menu_style *s = wlmtk_menu_style_create();
    *s = _wlmaker_action_item_menu_style;
    wlmaker_server_t server = {
        .input_manager_ptr = wlmim_input_manager_create(
            NULL, NULL, NULL, NULL, NULL, NULL, NULL)
    };
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, server.input_manager_ptr);

    // The root menu is created before the keys are bound.
    wlmaker_action_item_t *ai_ptr = wlmaker_action_item_create(
        "text", wlmtk_menu_style_to_ref(s),
        WLMAKER_ACTION_LOCK_SCREEN, NULL, &server);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ai_ptr);
    wlmtk_menu_item_t *item_ptr = wlmaker_action_item_menu_item(ai_ptr);
    BS_TEST_VERIFY_EQ(test_ptr, NULL, wlmtk_menu_item_get_shortcut(item_ptr));

    _test_bind_keys(&server, "{ \"Logo+L\" = LockScreen; }");
    wlmaker_action_items_update_shortcuts();
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Super+L", wlmtk_menu_item_get_shortcut(item_ptr));

    // A menu opened later shows them right away.
    wlmtk_menu_item_t *later_item_ptr = wlmtk_menu_item_create(
        wlmtk_menu_style_to_ref(s));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, later_item_ptr);
    BS_TEST_VERIFY_TRUE(test_ptr, wlmaker_menu_item_bind_action(
        later_item_ptr, WLMAKER_ACTION_LOCK_SCREEN, NULL, &server));
    BS_TEST_VERIFY_STREQ(
        test_ptr, "Super+L", wlmtk_menu_item_get_shortcut(later_item_ptr));
    wlmtk_menu_item_destroy(later_item_ptr);

    _test_bind_keys(&server, "{ \"Ctrl+q\" = Quit; }");
    wlmaker_action_items_update_shortcuts();
    BS_TEST_VERIFY_EQ(test_ptr, NULL, wlmtk_menu_item_get_shortcut(item_ptr));

    wlmaker_action_unbind_keys(server.action_handle_ptr);
    wlmim_input_manager_destroy(server.input_manager_ptr);
    _wlmaker_action_item_destroy(ai_ptr);
    wlmtk_menu_style_ref_release(wlmtk_menu_style_to_ref(s));
}

/* == End of action_item.c ================================================= */
