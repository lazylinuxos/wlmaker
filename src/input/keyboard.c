/* ========================================================================= */
/**
 * @file keyboard.c
 *
 * @copyright
 * Copyright (c) 2026 Philipp Kaeser (kaeser@gubbe.ch)
 * Copyright 2023 Google LLC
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

#include "keyboard.h"

#include <ctype.h>
#include <fnmatch.h>
#include <ini.h>
#include <inttypes.h>
#include <libbase/libbase.h>
#include <libbase/plist.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#define WLR_USE_UNSTABLE
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#undef WLR_USE_UNSTABLE
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>
#include <linux/input-event-codes.h>

#include "key_send.h"
#include "toolkit/toolkit.h"

/* == Declarations ========================================================= */

/** Least time between two runs of a repeating key binding. Milliseconds. */
#define _WLMIM_KEYBOARD_REPEAT_MIN_MSEC 100
/** Most keys held back at a time, see @ref _wlmim_keyboard_t::held_back. */
#define _WLMIM_KEYBOARD_HELD_BACK_MAX 4

/** Keyboard handle. */
struct _wlmim_keyboard_t {
    /** Listener for the `modifiers` signal of `wl_keyboard`. */
    struct wl_listener        modifiers_listener;
    /** Listener for the `key` signal of `wl_keyboard`. */
    struct wl_listener        key_listener;
    /** Listener for `keyboard_state.events.focus_change` of the seat. */
    struct wl_listener        focus_change_listener;

    /** Back-link to the input manager. */
    wlmim_t                   *input_manager_ptr;
    /** The wlroots keyboard structure. */
    struct wlr_keyboard       *wlr_keyboard_ptr;
    /** The wlroots seat. */
    struct wlr_seat           *wlr_seat_ptr;
    /** desktop element, for forwarding events. */
    wlmtk_element_t           *root_element_ptr;

    /** Points to the keymap, or NULL if not configured. */
    struct xkb_keymap         *xkb_keymap_ptr;

    /** Repeats a key binding, while its key is held. */
    struct wl_event_source    *repeat_timer_ptr;
    /** The key that repeats. */
    uint32_t                  repeat_keycode;

    /**
     * Keys whose press the client did not get, as typed: The accent held
     * back, the C that gave a cedilla. Their release is not sent, either.
     */
    uint32_t                  held_back[_WLMIM_KEYBOARD_HELD_BACK_MAX];
    /** Number of keys in @ref _wlmim_keyboard_t::held_back. */
    size_t                    num_held_back;
};

static bspl_dict_t *_wlmim_keyboard_populate_rules(
    bspl_dict_t *dict_ptr,
    struct xkb_rule_names *rules_ptr);
static int _wlmim_keyboard_config_ini_handler(
    void *user_ptr,
    const char *section_ptr,
    const char *name_ptr,
    const char *value_ptr);
static struct xkb_keymap *_wlmim_keyboard_keymap_from_rules(
    const struct xkb_rule_names *rules_ptr);

static int _wlmim_keyboard_handle_repeat(void *data_ptr);
static void _wlmim_keyboard_repeat_begin(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t keycode);
static void _wlmim_keyboard_repeat_end(wlmim_keyboard_t *keyboard_ptr);
static bool _wlmim_keyboard_process_acute(
    wlmim_keyboard_t *keyboard_ptr,
    const struct wlr_keyboard_key_event *wlr_keyboard_key_event_ptr,
    xkb_keysym_t keysym,
    uint32_t modifiers);
static void _wlmim_keyboard_flush_acute(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t time_msec);
static void _wlmim_keyboard_hold_back(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t keycode);
static bool _wlmim_keyboard_release_held_back(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t keycode);

static void handle_key(struct wl_listener *listener_ptr, void *data_ptr);
static void _wlmim_keyboard_handle_focus_change(
    struct wl_listener *listener_ptr,
    void *data_ptr);
static void handle_modifiers(struct wl_listener *listener_ptr,
                             void *data_ptr);

/* == Data ================================================================= */

const bspl_enum_desc_t wlmim_keyboard_modifiers[] = {
    BSPL_ENUM("Shift", WLR_MODIFIER_SHIFT),
    // Caps? Maybe not: BSPL_ENUM("Caps", WLR_MODIFIER_CAPS),
    BSPL_ENUM("Ctrl", WLR_MODIFIER_CTRL),
    BSPL_ENUM("Alt", WLR_MODIFIER_ALT),
    BSPL_ENUM("Mod2", WLR_MODIFIER_MOD2),
    BSPL_ENUM("Mod3", WLR_MODIFIER_MOD3),
    BSPL_ENUM("Logo", WLR_MODIFIER_LOGO),
    BSPL_ENUM("Mod5", WLR_MODIFIER_MOD5),
    BSPL_ENUM_SENTINEL(),
};

/** Plist descriptor for the "Repat" dict within the "Keyboard" dict. */
static const bspl_desc_t _wlmim_keyboard_repeat_options_desc[] = {
    BSPL_DESC_UINT64(
        "Delay", true, struct wlmim_keyboard_options,
        repeat.delay, repeat.delay, 300),
    BSPL_DESC_UINT64(
        "Rate", true, struct wlmim_keyboard_options,
        repeat.rate, repeat.rate, 25),
    BSPL_DESC_SENTINEL()
};

/** Values of "AcuteCedilla". */
static const bspl_enum_desc_t _wlmim_keyboard_acute_cedilla_desc[] = {
    BSPL_ENUM("Never", WLMIM_ACUTE_CEDILLA_NEVER),
    BSPL_ENUM("Chromium", WLMIM_ACUTE_CEDILLA_CHROMIUM),
    BSPL_ENUM("Always", WLMIM_ACUTE_CEDILLA_ALWAYS),
    BSPL_ENUM_SENTINEL(),
};

const bspl_desc_t wlmim_keyboard_options_desc[] = {
    BSPL_DESC_ENUM("AcuteCedilla", false,
                   struct wlmim_keyboard_options, acute_cedilla, acute_cedilla,
                   WLMIM_ACUTE_CEDILLA_NEVER,
                   _wlmim_keyboard_acute_cedilla_desc),
    BSPL_DESC_DICT("Repeat", false,
                   struct wlmim_keyboard_options, repeat, repeat,
                   _wlmim_keyboard_repeat_options_desc),
    BSPL_DESC_SENTINEL()
 };


/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
wlmim_keyboard_t *wlmim_keyboard_create(
    wlmim_t *input_manager_ptr,
    struct xkb_keymap *xkb_keymap_ptr,
    const struct wlmim_keyboard_options *options_ptr,
    struct wlr_keyboard *wlr_keyboard_ptr,
    struct wlr_seat *wlr_seat_ptr,
    wlmtk_element_t *root_element_ptr)
{
    wlmim_keyboard_t *keyboard_ptr = logged_calloc(
        1, sizeof(wlmim_keyboard_t));
    if (NULL == keyboard_ptr) return NULL;
    keyboard_ptr->input_manager_ptr = input_manager_ptr;
    keyboard_ptr->wlr_keyboard_ptr = wlr_keyboard_ptr;
    keyboard_ptr->wlr_seat_ptr = wlr_seat_ptr;
    keyboard_ptr->root_element_ptr = root_element_ptr;

    wlmim_keyboard_configure(keyboard_ptr, xkb_keymap_ptr, options_ptr);

    wlmtk_util_connect_listener_signal(
        &keyboard_ptr->wlr_keyboard_ptr->events.key,
        &keyboard_ptr->key_listener,
        handle_key);
    wlmtk_util_connect_listener_signal(
        &keyboard_ptr->wlr_keyboard_ptr->events.modifiers,
        &keyboard_ptr->modifiers_listener,
        handle_modifiers);
    if (NULL != wlr_seat_ptr) {
        wlmtk_util_connect_listener_signal(
            &wlr_seat_ptr->keyboard_state.events.focus_change,
            &keyboard_ptr->focus_change_listener,
            _wlmim_keyboard_handle_focus_change);
    }

    if (NULL != keyboard_ptr->xkb_keymap_ptr) {
        // Set (or restore) keyboard layout group in XKB state and update
        // modifiers. This won't work if no keymap is given.
        xkb_state_update_mask(
            keyboard_ptr->wlr_keyboard_ptr->xkb_state,
            0,  // depressed_mods
            0,  // latched_mods
            0,  // locked_mods
            0,  // depressed_layout
            0,  // latched_layout
            // locked_layout
            wlmim_get_keyboard_group_index(keyboard_ptr->input_manager_ptr));
        wlr_keyboard_ptr->modifiers.group = wlmim_get_keyboard_group_index(
            keyboard_ptr->input_manager_ptr);
        wlr_seat_keyboard_notify_modifiers(
            wlr_seat_ptr,
            &wlr_keyboard_ptr->modifiers);
        // Also, re-trigger client's XKB state machine by an explicit "Enter".
        if (NULL != wlr_seat_ptr->keyboard_state.focused_surface) {
            wlr_seat_keyboard_enter(
                wlr_seat_ptr,
                wlr_seat_ptr->keyboard_state.focused_surface,
                wlr_keyboard_ptr->keycodes,
                wlr_keyboard_ptr->num_keycodes,
                &wlr_keyboard_ptr->modifiers);
        }
    }

    // A virtual keyboard has no keymap until the client sends one. Don't
    // make it the seat's keyboard before, that would clear clients' keymap.
    if (NULL != keyboard_ptr->wlr_keyboard_ptr->keymap) {
        wlr_seat_set_keyboard(wlr_seat_ptr, keyboard_ptr->wlr_keyboard_ptr);
    }
    return keyboard_ptr;
}

/* ------------------------------------------------------------------------- */
/**
 * inih parser callback. Fills XKB config file values into the dict.
 *
 * @param user_ptr            Points to a `bspl_dict_t`.
 * @param section_ptr
 * @param name_ptr
 * @param value_ptr
 *
 * @return 0 on success.
 */
int _wlmim_keyboard_config_ini_handler(
    void *user_ptr,
    __UNUSED__ const char *section_ptr,
    const char *name_ptr,
    const char *value_ptr)
{
    bspl_dict_t *rmlvo_dict_ptr = user_ptr;

    struct field_definition { const char *n; const char *k; };
    struct field_definition definitions[] = {
        { .n = "XKBMODEL", .k = "Model" },
        { .n = "XKBLAYOUT", .k = "Layout" },
        { .n = "XKBVARIANT", .k = "Variant" },
        { .n = "XKBOPTIONS", .k = "Options" },
        { .n = "BACKSPACE", .k = NULL },
        { .n = NULL }
    };

    for (const struct field_definition *def_ptr = &definitions[0];
         NULL != def_ptr->n;
         ++def_ptr) {
        if (0 != strcmp(def_ptr->n, name_ptr)) continue;
        if (NULL == def_ptr->k) return 1;

        // Trim from left, and remove double-quote.
        while ('\0' != *value_ptr && isblank(*value_ptr)) ++value_ptr;
        if ('"' == *value_ptr) ++value_ptr;

        // Trim from right, and also remove double-quote.
        size_t l = strlen(value_ptr);
        while (0 < l && isblank(value_ptr[l-1])) --l;
        if (0 < l && '"' == value_ptr[l-1]) --l;

        char *copied = logged_malloc(l+1);
        if (NULL == copied) return 1;
        memcpy(copied, value_ptr, l);
        copied[l] = '\0';
        bspl_string_t *s = bspl_string_create(copied);
        free(copied);
        if (NULL == s) return 0;

        bspl_dict_add(rmlvo_dict_ptr, def_ptr->k, bspl_object_from_string(s));
        bspl_string_unref(s);
        return 1;
    }

    bs_log(BS_WARNING, "Unknown name: \"%s\"", name_ptr);
    return 1;
}

/* ------------------------------------------------------------------------- */
void wlmim_keyboard_destroy(wlmim_keyboard_t *keyboard_ptr)
{
    wlmtk_util_disconnect_listener(&keyboard_ptr->key_listener);
    wlmtk_util_disconnect_listener(&keyboard_ptr->modifiers_listener);
    wlmtk_util_disconnect_listener(&keyboard_ptr->focus_change_listener);

    _wlmim_keyboard_repeat_end(keyboard_ptr);
    if (NULL != keyboard_ptr->repeat_timer_ptr) {
        wl_event_source_remove(keyboard_ptr->repeat_timer_ptr);
        keyboard_ptr->repeat_timer_ptr = NULL;
    }

    // An accent of this keyboard, held back: It can't be typed any more.
    struct wlmim_acute *acute_ptr = wlmim_acute_state(
        keyboard_ptr->input_manager_ptr);
    if (keyboard_ptr == acute_ptr->keyboard_ptr) {
        acute_ptr->keyboard_ptr = NULL;
        acute_ptr->wlr_surface_ptr = NULL;
    }

    if (NULL != keyboard_ptr->xkb_keymap_ptr) {
        xkb_keymap_unref(keyboard_ptr->xkb_keymap_ptr);
        keyboard_ptr->xkb_keymap_ptr = NULL;
    }

    free(keyboard_ptr);
}

/* ------------------------------------------------------------------------- */
void wlmim_keyboard_configure(
    wlmim_keyboard_t *keyboard_ptr,
    struct xkb_keymap *xkb_keymap_ptr,
    const struct wlmim_keyboard_options *options_ptr)
{
    // Virtual keyboards come with the keymap provided by their client.
    bool is_virtual = NULL != wlr_input_device_get_virtual_keyboard(
        &keyboard_ptr->wlr_keyboard_ptr->base);
    if (!is_virtual && keyboard_ptr->xkb_keymap_ptr != xkb_keymap_ptr) {
        if (NULL != keyboard_ptr->xkb_keymap_ptr) {
            xkb_keymap_unref(keyboard_ptr->xkb_keymap_ptr);
        }
        keyboard_ptr->xkb_keymap_ptr = xkb_keymap_ptr;
        xkb_keymap_ref(keyboard_ptr->xkb_keymap_ptr);
        wlr_keyboard_set_keymap(
            keyboard_ptr->wlr_keyboard_ptr,
            keyboard_ptr->xkb_keymap_ptr);
    }

    wlr_keyboard_set_repeat_info(
        keyboard_ptr->wlr_keyboard_ptr,
        options_ptr->repeat.rate,
        options_ptr->repeat.delay);
}

/* ------------------------------------------------------------------------- */
struct xkb_keymap *wlmim_keyboard_xkb_from_config(bspl_dict_t *dict_ptr)
{
    if (NULL == dict_ptr) return NULL;
    bspl_dict_t *config_dict_ptr = bspl_dict_get_dict(dict_ptr, "Keyboard");
    if (NULL == config_dict_ptr) {
        bs_log(BS_ERROR, "Failed to retrieve \"Keyboard\" dict from config.");
        return NULL;
    }

    struct xkb_rule_names xkb_rule;
    bspl_dict_t *rmlvo_dict_ptr = _wlmim_keyboard_populate_rules(
        config_dict_ptr, &xkb_rule);
    if (NULL == rmlvo_dict_ptr) {
        bs_log(BS_ERROR, "No rule data found in \"Keyboard\" dict.");
        return NULL;
    }

    struct xkb_keymap *xkb_keymap_ptr = _wlmim_keyboard_keymap_from_rules(
        &xkb_rule);
    bspl_dict_unref(rmlvo_dict_ptr);
    return xkb_keymap_ptr;
}

/* ------------------------------------------------------------------------- */
bool wlmim_keyboard_device_matches(
    bspl_dict_t *device_dict_ptr,
    uint32_t vendor,
    uint32_t product,
    const char *name_ptr)
{
    const char *match_ptr = bspl_dict_get_string_value(
        device_dict_ptr, "Match");
    if (NULL == match_ptr) return false;

    unsigned v, p;
    int len = 0;
    if (2 == sscanf(match_ptr, "%4x:%4x%n", &v, &p, &len) &&
        '\0' == match_ptr[len]) {
        return v == vendor && p == product;
    }
    return NULL != name_ptr && 0 == fnmatch(match_ptr, name_ptr, 0);
}

/* ------------------------------------------------------------------------- */
struct xkb_keymap *wlmim_keyboard_xkb_for_device(
    bspl_dict_t *config_dict_ptr,
    bspl_dict_t *device_dict_ptr)
{
    bspl_dict_t *keyboard_dict_ptr = bspl_dict_get_dict(
        config_dict_ptr, "Keyboard");
    if (NULL == keyboard_dict_ptr) return NULL;
    struct xkb_rule_names r;
    bspl_dict_t *rmlvo_dict_ptr = _wlmim_keyboard_populate_rules(
        keyboard_dict_ptr, &r);
    if (NULL == rmlvo_dict_ptr) return NULL;

    const char *v_ptr;
    v_ptr = bspl_dict_get_string_value(device_dict_ptr, "Model");
    if (NULL != v_ptr) r.model = v_ptr;
    v_ptr = bspl_dict_get_string_value(device_dict_ptr, "Layout");
    if (NULL != v_ptr) {
        r.layout = v_ptr;
        r.variant = NULL;
    }
    v_ptr = bspl_dict_get_string_value(device_dict_ptr, "Variant");
    if (NULL != v_ptr) r.variant = v_ptr;

    // The options of the other keyboards stay: Eg. the one to switch layouts.
    char *options_ptr = NULL;
    v_ptr = bspl_dict_get_string_value(device_dict_ptr, "AddOptions");
    if (NULL != v_ptr && '\0' != *v_ptr) {
        bool has_options = NULL != r.options && '\0' != *r.options;
        options_ptr = bs_strdupf(
            "%s%s%s",
            has_options ? r.options : "", has_options ? "," : "", v_ptr);
        if (NULL != options_ptr) r.options = options_ptr;
    }

    struct xkb_keymap *xkb_keymap_ptr = _wlmim_keyboard_keymap_from_rules(&r);
    free(options_ptr);
    bspl_dict_unref(rmlvo_dict_ptr);
    return xkb_keymap_ptr;
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/** @return A keymap from the rules, or NULL on error. */
struct xkb_keymap *_wlmim_keyboard_keymap_from_rules(
    const struct xkb_rule_names *rules_ptr)
{
    struct xkb_keymap *xkb_keymap_ptr = NULL;
    struct xkb_context *xkb_context_ptr = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (NULL == xkb_context_ptr) {
        bs_log(BS_ERROR, "Failed xkb_context_new(XKB_CONTEXT_NO_FLAGS)");
    } else {
        xkb_keymap_ptr = xkb_keymap_new_from_names(
            xkb_context_ptr, rules_ptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (NULL == xkb_keymap_ptr) {
            bs_log(BS_ERROR, "Failed xkb_keymap_new_from_names(%p, { .rules = %s, "
                   ".model = %s, .layout = %s, variant = %s, .options = %s }, "
                   "XKB_KEYMAP_COMPILE_NO_NO_FLAGS)",
                   xkb_context_ptr,
                   rules_ptr->rules,
                   rules_ptr->model,
                   rules_ptr->layout,
                   rules_ptr->variant,
                   rules_ptr->options);
        }
        xkb_context_unref(xkb_context_ptr);
    }
    return xkb_keymap_ptr;
}

/* ------------------------------------------------------------------------- */
/** Starts repeating the key binding that just ran. */
void _wlmim_keyboard_repeat_begin(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t keycode)
{
    int32_t delay = keyboard_ptr->wlr_keyboard_ptr->repeat_info.delay;
    if (0 >= keyboard_ptr->wlr_keyboard_ptr->repeat_info.rate) return;
    if (NULL == keyboard_ptr->repeat_timer_ptr) {
        keyboard_ptr->repeat_timer_ptr = wl_event_loop_add_timer(
            wl_display_get_event_loop(keyboard_ptr->wlr_seat_ptr->display),
            _wlmim_keyboard_handle_repeat,
            keyboard_ptr);
        if (NULL == keyboard_ptr->repeat_timer_ptr) return;
    }
    keyboard_ptr->repeat_keycode = keycode;
    wl_event_source_timer_update(
        keyboard_ptr->repeat_timer_ptr,
        BS_MAX(delay, _WLMIM_KEYBOARD_REPEAT_MIN_MSEC));
}

/* ------------------------------------------------------------------------- */
/** Ends repeating, if this keyboard does. */
void _wlmim_keyboard_repeat_end(wlmim_keyboard_t *keyboard_ptr)
{
    if (0 == keyboard_ptr->repeat_keycode) return;
    keyboard_ptr->repeat_keycode = 0;
    wl_event_source_timer_update(keyboard_ptr->repeat_timer_ptr, 0);
    wlmim_end_key_repeat(
        keyboard_ptr->input_manager_ptr, keyboard_ptr->wlr_keyboard_ptr);
}

/* ------------------------------------------------------------------------- */
/** Timer callback: Runs the repeating key binding. */
int _wlmim_keyboard_handle_repeat(void *data_ptr)
{
    wlmim_keyboard_t *keyboard_ptr = data_ptr;
    if (0 == keyboard_ptr->repeat_keycode) return 0;
    if (!wlmim_repeat_key(keyboard_ptr->input_manager_ptr,
                          keyboard_ptr->wlr_keyboard_ptr)) {
        keyboard_ptr->repeat_keycode = 0;
        return 0;
    }
    int32_t rate = BS_MAX(1, keyboard_ptr->wlr_keyboard_ptr->repeat_info.rate);
    wl_event_source_timer_update(
        keyboard_ptr->repeat_timer_ptr,
        BS_MAX(1000 / rate, _WLMIM_KEYBOARD_REPEAT_MIN_MSEC));
    return 0;
}

/* ------------------------------------------------------------------------- */
/**
 * Gives a cedilla for an acute accent followed by C, where configured.
 *
 * The accent is held back. With C, the cedilla's key is typed instead. With
 * any other key, the accent is typed just before it. The accent is the
 * seat's: The C may be another keyboard's, as the client would compose them.
 *
 * @param keyboard_ptr
 * @param wlr_keyboard_key_event_ptr
 * @param keysym
 * @param modifiers
 *
 * @return true if the key was used.
 */
bool _wlmim_keyboard_process_acute(
    wlmim_keyboard_t *keyboard_ptr,
    const struct wlr_keyboard_key_event *wlr_keyboard_key_event_ptr,
    xkb_keysym_t keysym,
    uint32_t modifiers)
{
    if (WL_KEYBOARD_KEY_STATE_PRESSED != wlr_keyboard_key_event_ptr->state) {
        return false;
    }
    // Shift, AltGr and the likes come in between the accent and the letter.
    if (XKB_KEY_Shift_L <= keysym && XKB_KEY_Hyper_R >= keysym) return false;
    if (XKB_KEY_ISO_Lock <= keysym && XKB_KEY_ISO_Level5_Lock >= keysym) {
        return false;
    }

    struct wlmim_acute *acute_ptr = wlmim_acute_state(
        keyboard_ptr->input_manager_ptr);
    struct wlr_keyboard *wlr_keyboard_ptr = keyboard_ptr->wlr_keyboard_ptr;
    uint32_t time_msec = wlr_keyboard_key_event_ptr->time_msec;
    bool shortcut = 0 != (
        modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO));

    if (NULL != acute_ptr->wlr_surface_ptr) {
        struct wlmim_key key;
        if (!shortcut &&
            (XKB_KEY_c == keysym || XKB_KEY_C == keysym) &&
            (acute_ptr->wlr_surface_ptr ==
             keyboard_ptr->wlr_seat_ptr->keyboard_state.focused_surface) &&
            wlmim_key_lookup(
                wlr_keyboard_ptr->keymap,
                wlr_keyboard_ptr->modifiers.group,
                wlr_keyboard_ptr->modifiers.locked,
                XKB_KEY_c == keysym ? XKB_KEY_ccedilla : XKB_KEY_Ccedilla,
                &key)) {
            acute_ptr->wlr_surface_ptr = NULL;
            acute_ptr->keyboard_ptr = NULL;
            if (!wlmim_key_send(
                    keyboard_ptr->wlr_seat_ptr, wlr_keyboard_ptr,
                    time_msec, &key, 0)) return false;
            _wlmim_keyboard_hold_back(
                keyboard_ptr, wlr_keyboard_key_event_ptr->keycode);
            return true;
        }
        _wlmim_keyboard_flush_acute(keyboard_ptr, time_msec);
        return false;
    }

    bool composing = acute_ptr->composing;
    acute_ptr->composing = XKB_KEY_Multi_key == keysym;
    if (XKB_KEY_dead_acute != keysym || composing || shortcut ||
        NULL == keyboard_ptr->wlr_seat_ptr->keyboard_state.focused_surface ||
        !wlmim_acute_cedilla(keyboard_ptr->input_manager_ptr)) return false;

    acute_ptr->key = (struct wlmim_key){
        .keycode = wlr_keyboard_key_event_ptr->keycode,
        .modifiers = wlr_keyboard_ptr->modifiers.depressed,
        .layout = wlr_keyboard_ptr->modifiers.group
    };
    acute_ptr->keyboard_ptr = keyboard_ptr;
    acute_ptr->wlr_surface_ptr =
        keyboard_ptr->wlr_seat_ptr->keyboard_state.focused_surface;
    _wlmim_keyboard_hold_back(
        keyboard_ptr, wlr_keyboard_key_event_ptr->keycode);
    return true;
}

/* ------------------------------------------------------------------------- */
/**
 * Types the accent held back, by the keyboard whose key it is. Drops it, if
 * the focus changed since.
 *
 * @param keyboard_ptr        The keyboard whose key comes next.
 * @param time_msec
 */
void _wlmim_keyboard_flush_acute(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t time_msec)
{
    struct wlmim_acute *acute_ptr = wlmim_acute_state(
        keyboard_ptr->input_manager_ptr);
    struct wlr_surface *wlr_surface_ptr = acute_ptr->wlr_surface_ptr;
    wlmim_keyboard_t *acute_keyboard_ptr = acute_ptr->keyboard_ptr;
    acute_ptr->wlr_surface_ptr = NULL;
    acute_ptr->keyboard_ptr = NULL;
    if (NULL == wlr_surface_ptr || NULL == acute_keyboard_ptr ||
        wlr_surface_ptr !=
        keyboard_ptr->wlr_seat_ptr->keyboard_state.focused_surface) return;
    wlmim_key_send(
        acute_keyboard_ptr->wlr_seat_ptr, acute_keyboard_ptr->wlr_keyboard_ptr,
        time_msec, &acute_ptr->key, 0);
}

/* ------------------------------------------------------------------------- */
/**
 * Notes that the client did not get the key's press: Its release is not to
 * be sent. If there's no room, the release is sent: The client ignores a
 * release of a key it does not know as pressed. A key it knows as pressed and
 * never released would be stuck.
 */
void _wlmim_keyboard_hold_back(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t keycode)
{
    if (_WLMIM_KEYBOARD_HELD_BACK_MAX <= keyboard_ptr->num_held_back) return;
    keyboard_ptr->held_back[keyboard_ptr->num_held_back++] = keycode;
}

/* ------------------------------------------------------------------------- */
/** @return Whether the key's press was held back: Then, forgets it. */
bool _wlmim_keyboard_release_held_back(
    wlmim_keyboard_t *keyboard_ptr,
    uint32_t keycode)
{
    for (size_t i = 0; i < keyboard_ptr->num_held_back; ++i) {
        if (keycode != keyboard_ptr->held_back[i]) continue;
        keyboard_ptr->held_back[i] =
            keyboard_ptr->held_back[--keyboard_ptr->num_held_back];
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/**
 * Populates the XKB rules struct from the config dict.
 *
 * @param dict_ptr
 * @param rules_ptr
 *
 * @return A referenced bspl_dict_t holding rules details, or NULL on error.
 */
bspl_dict_t *_wlmim_keyboard_populate_rules(
    bspl_dict_t *dict_ptr,
    struct xkb_rule_names *rules_ptr)
{
    bspl_dict_t *rmlvo = NULL;

    const char *fname_ptr = bspl_dict_get_string_value(
        dict_ptr, "XkbConfigurationFile");
    if (NULL != fname_ptr) {
        rmlvo = bspl_dict_create();
        if (0 != ini_parse(
                fname_ptr,
                _wlmim_keyboard_config_ini_handler,
                rmlvo)) {
            bs_log(BS_WARNING, "Failed to parse \"XkbConfigurationFile\" at "
                   "%s, falling back to \"XkbRMLVO\" section.", fname_ptr);
            bspl_dict_unref(rmlvo);
            rmlvo = NULL;
        }
    }
    if (NULL == rmlvo) {
        rmlvo = bspl_dict_ref(bspl_dict_get_dict(dict_ptr, "XkbRMLVO"));
    }

    if (NULL == rmlvo) {
        bs_log(BS_ERROR, "No \"XkbConfigurationFile\" nor \"XkbRMLVO\" dict "
               "found in \"Keyboard\" dict.");
        return NULL;
    }

    rules_ptr->rules = bspl_dict_get_string_value(rmlvo, "Rules");
    rules_ptr->model = bspl_dict_get_string_value(rmlvo, "Model");
    rules_ptr->layout = bspl_dict_get_string_value(rmlvo, "Layout");
    rules_ptr->variant = bspl_dict_get_string_value(rmlvo, "Variant");
    rules_ptr->options = bspl_dict_get_string_value(rmlvo, "Options");
    return rmlvo;
}

/* ------------------------------------------------------------------------- */
/**
 * Handles `key` signals, ie. key presses.
 *
 * @param listener_ptr
 * @param data_ptr            Points to a `wlr_keyboard_key_event`.
 */
void handle_key(struct wl_listener *listener_ptr, void *data_ptr)
{
    wlmim_keyboard_t *keyboard_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmim_keyboard_t, key_listener);
    struct wlr_keyboard_key_event *wlr_keyboard_key_event_ptr = data_ptr;

    wlmim_report_activity(keyboard_ptr->input_manager_ptr);

    // TODO(kaeser@gubbe.ch): Omit consumed modifiers, see xkbcommon.h.
    uint32_t modifiers = wlr_keyboard_get_modifiers(
        keyboard_ptr->wlr_keyboard_ptr);

    // TODO(kaeser@gubbe.ch): Handle this better -- should respect the
    // modifiers of the task list actions, and be more generalized.
    if ((modifiers & WLR_MODIFIER_ALT) != WLR_MODIFIER_ALT) {
        wl_signal_emit(
            &wlmim_events(keyboard_ptr->input_manager_ptr)->deactivate_task_list,
            NULL);
    }

    // Translates libinput keycode -> xkbcommon.
    uint32_t keycode = wlr_keyboard_key_event_ptr->keycode + 8;

    // Any other key ends the repeat, as it does for clients.
    if (WL_KEYBOARD_KEY_STATE_PRESSED == wlr_keyboard_key_event_ptr->state ||
        wlr_keyboard_key_event_ptr->keycode == keyboard_ptr->repeat_keycode) {
        _wlmim_keyboard_repeat_end(keyboard_ptr);
    }
    if (WL_KEYBOARD_KEY_STATE_PRESSED == wlr_keyboard_key_event_ptr->state) {
        // Also the one of another keyboard.
        wlmim_end_key_repeat(keyboard_ptr->input_manager_ptr, NULL);
    }
    wlmim_set_event_keyboard(
        keyboard_ptr->input_manager_ptr,
        keyboard_ptr->wlr_keyboard_ptr,
        wlr_keyboard_key_event_ptr->time_msec);

    // For key presses: Pass them on to the server, for potential key bindings.
    bool processed = false;
    const xkb_keysym_t *key_syms;
    int key_syms_count = xkb_state_key_get_syms(
        keyboard_ptr->wlr_keyboard_ptr->xkb_state, keycode, &key_syms);
    // The array may change, when updating the state below.
    xkb_keysym_t key_sym = 0 < key_syms_count ? key_syms[0] : XKB_KEY_NoSymbol;
    for (int i = 0; i < key_syms_count; ++i) {
        enum xkb_key_direction direction =
            wlr_keyboard_key_event_ptr->state == WL_KEYBOARD_KEY_STATE_RELEASED ?
            XKB_KEY_UP : XKB_KEY_DOWN;
        xkb_state_update_key(
            keyboard_ptr->wlr_keyboard_ptr->xkb_state,
            keycode,
            direction);

        if (WL_KEYBOARD_KEY_STATE_PRESSED == wlr_keyboard_key_event_ptr->state &&
            wlmim_process_key(keyboard_ptr->input_manager_ptr,
                              key_syms[i],
                              modifiers)) {
            processed |= true;
        } else {
            processed |= wlmtk_element_keyboard_sym(
                keyboard_ptr->root_element_ptr,
                key_syms[i],
                direction,
                modifiers);
        }
    }

    // A key binding names the key's plain keysym, eg. "Ctrl+Alt+Backspace".
    // With some XKB options, the modifiers translate the key to another
    // keysym: terminate:ctrl_alt_bksp makes Ctrl+Alt+BackSpace the
    // Terminate_Server keysym. If no binding matched the translated keysyms,
    // try the key's keysyms at the first shift level, as other compositors do.
    if (!processed &&
        WL_KEYBOARD_KEY_STATE_PRESSED == wlr_keyboard_key_event_ptr->state) {
        struct xkb_state *xkb_state_ptr =
            keyboard_ptr->wlr_keyboard_ptr->xkb_state;
        const xkb_keysym_t *raw_syms;
        int raw_count = xkb_keymap_key_get_syms_by_level(
            xkb_state_get_keymap(xkb_state_ptr),
            keycode,
            xkb_state_key_get_layout(xkb_state_ptr, keycode),
            0,
            &raw_syms);
        for (int i = 0; i < raw_count && !processed; ++i) {
            bool translated = false;
            for (int j = 0; j < key_syms_count; ++j) {
                if (key_syms[j] == raw_syms[i]) translated = true;
            }
            if (translated) continue;
            processed = wlmim_process_key(keyboard_ptr->input_manager_ptr,
                                          raw_syms[i],
                                          modifiers);
        }
    }

    bool repeats = wlmim_key_repeats(keyboard_ptr->input_manager_ptr);
    if (processed && repeats &&
        WL_KEYBOARD_KEY_STATE_PRESSED == wlr_keyboard_key_event_ptr->state) {
        _wlmim_keyboard_repeat_begin(
            keyboard_ptr, wlr_keyboard_key_event_ptr->keycode);
    }
    if (!processed && 1 == key_syms_count) {
        processed = _wlmim_keyboard_process_acute(
            keyboard_ptr, wlr_keyboard_key_event_ptr, key_sym, modifiers);
    }
    // The client did not get the press: Nor the release.
    if (WL_KEYBOARD_KEY_STATE_RELEASED == wlr_keyboard_key_event_ptr->state &&
        _wlmim_keyboard_release_held_back(
            keyboard_ptr, wlr_keyboard_key_event_ptr->keycode)) {
        processed = true;
    }
    wlmim_set_event_keyboard(keyboard_ptr->input_manager_ptr, NULL, 0);
    if (processed) return;

    // Events are interpreted by the seat's keyboard keymap: With multiple
    // keyboards (eg. virtual keyboards), use the keyboard of this event.
    wlr_seat_set_keyboard(
        keyboard_ptr->wlr_seat_ptr,
        keyboard_ptr->wlr_keyboard_ptr);
    wlmtk_element_keyboard_event(
        keyboard_ptr->root_element_ptr,
        wlr_keyboard_key_event_ptr);
}

/* ------------------------------------------------------------------------- */
/**
 * Handles the seat's keyboard focus changing: An accent held back is for the
 * surface that had the focus. It is dropped, as the application's own
 * composing is not carried over to another one, either. The surface may also
 * be gone: Its address is not kept for later.
 *
 * The surface getting the focus is told the keys held on the seat's keyboard:
 * Also those held back. Their release is sent, then.
 *
 * @param listener_ptr
 * @param data_ptr            Points to wlr_seat_keyboard_focus_change_event.
 */
void _wlmim_keyboard_handle_focus_change(
    struct wl_listener *listener_ptr,
    void *data_ptr)
{
    wlmim_keyboard_t *keyboard_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmim_keyboard_t, focus_change_listener);
    struct wlr_seat_keyboard_focus_change_event *event_ptr = data_ptr;
    struct wlmim_acute *acute_ptr = wlmim_acute_state(
        keyboard_ptr->input_manager_ptr);
    acute_ptr->wlr_surface_ptr = NULL;
    acute_ptr->keyboard_ptr = NULL;
    acute_ptr->composing = false;
    if (NULL != event_ptr->new_surface &&
        keyboard_ptr->wlr_keyboard_ptr ==
        wlr_seat_get_keyboard(keyboard_ptr->wlr_seat_ptr)) {
        keyboard_ptr->num_held_back = 0;
    }
}

/* ------------------------------------------------------------------------- */
/**
 * Handles `modifiers` signals, ie. updates to the modifiers.
 *
 * @param listener_ptr
 * @param data_ptr            Points to wlr_keyboard.
 */
void handle_modifiers(struct wl_listener *listener_ptr,
                      __UNUSED__ void *data_ptr)
{
    wlmim_keyboard_t *keyboard_ptr = BS_CONTAINER_OF(
        listener_ptr, wlmim_keyboard_t, modifiers_listener);

    // With another modifier, it is another key binding.
    _wlmim_keyboard_repeat_end(keyboard_ptr);

    wlmim_report_activity(keyboard_ptr->input_manager_ptr);
    wlmim_set_keyboard_group_index(
        keyboard_ptr->input_manager_ptr,
        xkb_state_serialize_layout(
            keyboard_ptr->wlr_keyboard_ptr->xkb_state,
            XKB_STATE_LAYOUT_EFFECTIVE));

    uint32_t modifiers = wlr_keyboard_get_modifiers(
        keyboard_ptr->wlr_keyboard_ptr);
    if ((modifiers & WLR_MODIFIER_ALT) != WLR_MODIFIER_ALT) {
        wl_signal_emit(
            &wlmim_events(keyboard_ptr->input_manager_ptr)->deactivate_task_list,
            NULL);
    }

    wlr_seat_set_keyboard(
        keyboard_ptr->wlr_seat_ptr,
        keyboard_ptr->wlr_keyboard_ptr);
    wlr_seat_keyboard_notify_modifiers(
        keyboard_ptr->wlr_seat_ptr,
        &keyboard_ptr->wlr_keyboard_ptr->modifiers);
}

/* == Unit tests =========================================================== */

static void _wlmim_keyboard_test_parse(bs_test_t *test_ptr);
static void _wlmim_keyboard_test_rmlvo(bs_test_t *test_ptr);
static void _wlmim_keyboard_test_file(bs_test_t *test_ptr);
static void _wlmim_keyboard_test_devices(bs_test_t *test_ptr);
static void _wlmim_keyboard_test_acute(bs_test_t *test_ptr);

/** Test cases for the keyboard. */
static const bs_test_case_t   _wlmim_keyboard_test_cases[] = {
    { true, "parse", _wlmim_keyboard_test_parse },
    { true, "rmlvo", _wlmim_keyboard_test_rmlvo },
    { true, "file", _wlmim_keyboard_test_file },
    { true, "devices", _wlmim_keyboard_test_devices },
    { true, "acute", _wlmim_keyboard_test_acute },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmim_keyboard_test_set = BS_TEST_SET(
    true, "keyboard", _wlmim_keyboard_test_cases);

/* ------------------------------------------------------------------------- */
/** Tests parsing the dict. */
void _wlmim_keyboard_test_parse(bs_test_t *test_ptr)
{
    bspl_dict_t *d = bspl_dict_from_object(
        bspl_create_object_from_plist_string(
            "{Repeat={Delay=123;Rate=45;};AcuteCedilla=Chromium;}"));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);

    struct wlmim_keyboard_options o = {};
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        bspl_decode_dict(d, wlmim_keyboard_options_desc, &o));

    BS_TEST_VERIFY_EQ(test_ptr, 123, o.repeat.delay);
    BS_TEST_VERIFY_EQ(test_ptr, 45, o.repeat.rate);
    BS_TEST_VERIFY_EQ(
        test_ptr, WLMIM_ACUTE_CEDILLA_CHROMIUM, o.acute_cedilla);
    bspl_dict_unref(d);
}

/* ------------------------------------------------------------------------- */
/** Tests keyboard rules are loaded from a given RMLVO dict. */
void _wlmim_keyboard_test_rmlvo(bs_test_t *test_ptr)
{
    struct xkb_rule_names r = {};
    bspl_dict_t *d = bspl_dict_from_object(
        bspl_create_object_from_plist_string(
            "{XkbRMLVO={Rules=R;Model=M;Layout=L;Variant=V;Options=O}}"));

    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);
    bspl_dict_t *rmlvo = _wlmim_keyboard_populate_rules(d, &r);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, rmlvo);
    BS_TEST_VERIFY_STREQ(test_ptr, "R", r.rules);
    BS_TEST_VERIFY_STREQ(test_ptr, "M", r.model);
    BS_TEST_VERIFY_STREQ(test_ptr, "L", r.layout);
    BS_TEST_VERIFY_STREQ(test_ptr, "V", r.variant);
    BS_TEST_VERIFY_STREQ(test_ptr, "O", r.options);
    bspl_dict_unref(rmlvo);
    bspl_dict_unref(d);
}

/* ------------------------------------------------------------------------- */
/** Tests keyboard rules are loaded from XKB configuration file. */
void _wlmim_keyboard_test_file(bs_test_t *test_ptr)
{
    struct xkb_rule_names r = {};
    bspl_dict_t *d = bspl_dict_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);

    bspl_object_t *o = bspl_object_from_string(
        bspl_string_create(bs_test_data_path(test_ptr, "keyboard")));
    BS_TEST_VERIFY_TRUE_OR_RETURN(
        test_ptr,
        bspl_dict_add(d, "XkbConfigurationFile", o));
    bspl_object_unref(o);

    bspl_dict_t *rmlvo = _wlmim_keyboard_populate_rules(d, &r);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, rmlvo);

    BS_TEST_VERIFY_STREQ(test_ptr, "pc105", r.model);
    BS_TEST_VERIFY_STREQ(test_ptr, "us,ch", r.layout);
    BS_TEST_VERIFY_STREQ(test_ptr, "intl,", r.variant);
    BS_TEST_VERIFY_STREQ(test_ptr, "grp:shift_caps_toggle", r.options);

    bspl_dict_unref(rmlvo);
    bspl_dict_unref(d);
}

/* ------------------------------------------------------------------------- */
/** Verifies the keymaps for particular devices. */
void _wlmim_keyboard_test_devices(bs_test_t *test_ptr)
{
    bspl_dict_t *d = bspl_dict_from_object(
        bspl_create_object_from_plist_string(
            "{Keyboard={XkbRMLVO={Rules=evdev;Model=pc105;Layout=us;"
            "Variant=intl;Options=\"eurosign:e\"}};"
            "Sun={Match=\"0430:0005\";AddOptions=\"compose:menu\"};"
            "Name={Match=\"ACME *\";Layout=br};"
            "None={}}"));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);
    bspl_dict_t *sun = bspl_dict_get_dict(d, "Sun");
    bspl_dict_t *name = bspl_dict_get_dict(d, "Name");
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, sun);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, name);

    BS_TEST_VERIFY_TRUE(test_ptr, wlmim_keyboard_device_matches(
                            sun, 0x0430, 0x0005, "x"));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmim_keyboard_device_matches(
                             sun, 0x0430, 0x0006, "x"));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmim_keyboard_device_matches(
                             sun, 0, 0, NULL));
    BS_TEST_VERIFY_TRUE(test_ptr, wlmim_keyboard_device_matches(
                            name, 0x1234, 1, "ACME Keyboard"));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmim_keyboard_device_matches(
                             name, 0x1234, 1, "Other"));
    BS_TEST_VERIFY_FALSE(test_ptr, wlmim_keyboard_device_matches(
                             bspl_dict_get_dict(d, "None"), 0, 0, "Other"));

    // Menu (the Compose key) composes, and the options before are still there.
    struct xkb_keymap *k = wlmim_keyboard_xkb_for_device(d, sun);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
    struct wlmim_key key;
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_Multi_key, &key));
    BS_TEST_VERIFY_EQ(test_ptr, 127, key.keycode);  // KEY_COMPOSE.
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_dead_acute, &key));
    xkb_keymap_unref(k);

    // Another layout: The variant of the former is not for it.
    k = wlmim_keyboard_xkb_for_device(d, name);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_ccedilla, &key));
    BS_TEST_VERIFY_EQ(test_ptr, 0, key.modifiers);
    xkb_keymap_unref(k);
    bspl_dict_unref(d);
}

/** The seat, for @ref _wlmim_keyboard_test_forward. */
static struct wlr_seat *_wlmim_keyboard_test_seat_ptr;
/** Keys the client got: Keycode, and 'P' or 'R'. */
static char _wlmim_keyboard_test_keys[64];

/** Root element's keyboard_event: To the seat, as to a surface. */
static bool _wlmim_keyboard_test_forward(
    __UNUSED__ wlmtk_element_t *element_ptr,
    struct wlr_keyboard_key_event *event_ptr)
{
    wlr_seat_keyboard_notify_key(
        _wlmim_keyboard_test_seat_ptr, event_ptr->time_msec,
        event_ptr->keycode, event_ptr->state);
    return true;
}

/** Root element's keyboard_sym: Not used. */
static bool _wlmim_keyboard_test_sym(
    __UNUSED__ wlmtk_element_t *element_ptr,
    __UNUSED__ xkb_keysym_t keysym,
    __UNUSED__ enum xkb_key_direction direction,
    __UNUSED__ uint32_t modifiers)
{
    return false;
}

/** Seat grab's key: Records, eg. "40P 40R ". */
static void _wlmim_keyboard_test_grab_key(
    __UNUSED__ struct wlr_seat_keyboard_grab *grab_ptr,
    __UNUSED__ uint32_t time_msec,
    uint32_t keycode,
    uint32_t state)
{
    size_t len = strlen(_wlmim_keyboard_test_keys);
    snprintf(_wlmim_keyboard_test_keys + len,
             sizeof(_wlmim_keyboard_test_keys) - len, "%"PRIu32"%c ",
             keycode, WL_KEYBOARD_KEY_STATE_PRESSED == state ? 'P' : 'R');
}

/** Seat grab's modifiers: Nothing to do. */
static void _wlmim_keyboard_test_grab_modifiers(
    __UNUSED__ struct wlr_seat_keyboard_grab *grab_ptr,
    __UNUSED__ const struct wlr_keyboard_modifiers *modifiers_ptr) {}

/** A key of the user. */
static void _wlmim_keyboard_test_key(
    struct wlr_keyboard *wlr_keyboard_ptr,
    uint32_t keycode,
    bool pressed)
{
    struct wlr_keyboard_key_event e = {
        .time_msec = 1, .keycode = keycode, .update_state = true,
        .state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED :
        WL_KEYBOARD_KEY_STATE_RELEASED };
    wlr_keyboard_notify_key(wlr_keyboard_ptr, &e);
}

/* ------------------------------------------------------------------------- */
/**
 * The accent held back is the seat's, and the client gets no release of a
 * key it did not get the press of. Two keyboards, US international: The
 * apostrophe is the dead acute, AltGr and comma give the cedilla.
 */
void _wlmim_keyboard_test_acute(bs_test_t *test_ptr)
{
    static const struct wlr_keyboard_grab_interface grab_interface = {
        .key = _wlmim_keyboard_test_grab_key,
        .modifiers = _wlmim_keyboard_test_grab_modifiers,
    };
    static const struct wlr_keyboard_impl keyboard_impl = { .name = "test" };
    struct wl_display *d = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);
    struct wlr_seat *seat_ptr = wlr_seat_create(d, "seat0");
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, seat_ptr);
    _wlmim_keyboard_test_seat_ptr = seat_ptr;
    bspl_dict_t *cfg = bspl_dict_from_object(
        bspl_create_object_from_plist_string(
            "{Keyboard={XkbRMLVO={Rules=evdev;Model=pc105;Layout=us;"
            "Variant=intl;};Repeat={Delay=300;Rate=25;};"
            "AcuteCedilla=Always;};}"));
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, cfg);
    wlmim_t *im_ptr = wlmim_input_manager_create(
        d, NULL, NULL, seat_ptr, cfg, NULL, NULL);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, im_ptr);
    struct xkb_keymap *k = wlmim_keyboard_xkb_from_config(cfg);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
    wlmtk_fake_element_t *fe_ptr = wlmtk_fake_element_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, fe_ptr);
    fe_ptr->element.vmt.keyboard_event = _wlmim_keyboard_test_forward;
    fe_ptr->element.vmt.keyboard_sym = _wlmim_keyboard_test_sym;
    struct wlmim_keyboard_options o = {
        .repeat = { 25, 300 }, .acute_cedilla = WLMIM_ACUTE_CEDILLA_ALWAYS };
    struct wlr_keyboard a, b;
    wlr_keyboard_init(&a, &keyboard_impl, "A");
    wlr_keyboard_init(&b, &keyboard_impl, "B");
    wlmim_keyboard_t *ka_ptr = wlmim_keyboard_create(
        im_ptr, k, &o, &a, seat_ptr, &fe_ptr->element);
    wlmim_keyboard_t *kb_ptr = wlmim_keyboard_create(
        im_ptr, k, &o, &b, seat_ptr, &fe_ptr->element);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, ka_ptr);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, kb_ptr);
    struct wlr_seat_keyboard_grab grab = { .interface = &grab_interface };
    wlr_seat_keyboard_start_grab(seat_ptr, &grab);
    // Not a surface: The grab gets the keys. Just for having a focus.
    seat_ptr->keyboard_state.focused_surface = (struct wlr_surface*)&grab;

    // The cedilla, as the key_send typing it: AltGr and comma.
    struct wlmim_key lv3;
    BS_TEST_VERIFY_TRUE(
        test_ptr,
        wlmim_key_lookup(k, 0, 0, XKB_KEY_ISO_Level3_Shift, &lv3));
    char cedilla[32];
    snprintf(cedilla, sizeof(cedilla), "%"PRIu32"P 51P 51R %"PRIu32"R ",
             lv3.keycode, lv3.keycode);
    char expected[64];

    // Accent and C: The cedilla, and no release of either key.
    _wlmim_keyboard_test_keys[0] = '\0';
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, true);
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, false);
    _wlmim_keyboard_test_key(&a, KEY_C, true);
    _wlmim_keyboard_test_key(&a, KEY_C, false);
    BS_TEST_VERIFY_STREQ(test_ptr, cedilla, _wlmim_keyboard_test_keys);

    // The accent on A, C on B: The cedilla, as the client would compose.
    // Then A on B and X on A, as typed.
    _wlmim_keyboard_test_keys[0] = '\0';
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, true);
    _wlmim_keyboard_test_key(&b, KEY_C, true);
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, false);
    _wlmim_keyboard_test_key(&b, KEY_C, false);
    _wlmim_keyboard_test_key(&b, KEY_A, true);
    _wlmim_keyboard_test_key(&b, KEY_A, false);
    _wlmim_keyboard_test_key(&a, KEY_X, true);
    _wlmim_keyboard_test_key(&a, KEY_X, false);
    snprintf(expected, sizeof(expected), "%s30P 30R 45P 45R ", cedilla);
    BS_TEST_VERIFY_STREQ(test_ptr, expected, _wlmim_keyboard_test_keys);

    // The accent on A, X on B: The accent is typed first, by A.
    _wlmim_keyboard_test_keys[0] = '\0';
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, true);
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, false);
    _wlmim_keyboard_test_key(&b, KEY_X, true);
    _wlmim_keyboard_test_key(&b, KEY_X, false);
    BS_TEST_VERIFY_STREQ(
        test_ptr, "40P 40R 45P 45R ", _wlmim_keyboard_test_keys);

    // Held back, then the focus changes: The new focus is told the key is
    // down. It gets the release, then. The accent is dropped.
    _wlmim_keyboard_test_keys[0] = '\0';
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, true);
    wlr_seat_set_keyboard(seat_ptr, &a);
    struct wlr_seat_keyboard_focus_change_event event = {
        .seat = seat_ptr,
        .old_surface = seat_ptr->keyboard_state.focused_surface,
        .new_surface = seat_ptr->keyboard_state.focused_surface };
    wl_signal_emit(&seat_ptr->keyboard_state.events.focus_change, &event);
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, false);
    _wlmim_keyboard_test_key(&a, KEY_C, true);
    _wlmim_keyboard_test_key(&a, KEY_C, false);
    BS_TEST_VERIFY_STREQ(
        test_ptr, "40R 46P 46R ", _wlmim_keyboard_test_keys);

    // The accent's keyboard is gone: Dropped.
    _wlmim_keyboard_test_keys[0] = '\0';
    _wlmim_keyboard_test_key(&a, KEY_APOSTROPHE, true);
    wlmim_keyboard_destroy(ka_ptr);
    _wlmim_keyboard_test_key(&b, KEY_X, true);
    _wlmim_keyboard_test_key(&b, KEY_X, false);
    BS_TEST_VERIFY_STREQ(test_ptr, "45P 45R ", _wlmim_keyboard_test_keys);

    seat_ptr->keyboard_state.focused_surface = NULL;
    wlr_seat_keyboard_end_grab(seat_ptr);
    wlmim_keyboard_destroy(kb_ptr);
    wlr_seat_set_keyboard(seat_ptr, NULL);
    wlr_keyboard_finish(&a);
    wlr_keyboard_finish(&b);
    wlmim_input_manager_destroy(im_ptr);
    xkb_keymap_unref(k);
    wlmtk_element_destroy(&fe_ptr->element);
    bspl_dict_unref(cfg);
    wlr_seat_destroy(seat_ptr);
    wl_display_destroy(d);
}

/* == End of keyboard.c ==================================================== */
