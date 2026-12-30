/* ========================================================================= */
/**
 * @file key_send.c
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

#include "key_send.h"

#include <linux/input-event-codes.h>
#include <stddef.h>
#include <wayland-server-protocol.h>
#define WLR_USE_UNSTABLE
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_seat.h>
#undef WLR_USE_UNSTABLE
#include <xkbcommon/xkbcommon-keysyms.h>

/* == Declarations ========================================================= */

/** A modifier, and the key to press for it. */
struct _wlmim_key_send_modifier {
    /** The modifier. */
    uint32_t                  modifier;
    /** Its usual key: For keymaps without @ref keysym. 0 if none. */
    uint32_t                  keycode;
    /** Keysym to look up, for the key that the keymap has for it. */
    xkb_keysym_t              keysym;
};

static bool _wlmim_key_send_modifier_key(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    const struct _wlmim_key_send_modifier *m_ptr,
    uint32_t *keycode_ptr);

static xkb_mod_mask_t _wlmim_key_send_modifier_of(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    uint32_t keycode);
static void _wlmim_key_send_modifiers(
    struct wlr_seat *wlr_seat_ptr,
    struct wlr_keyboard *wlr_keyboard_ptr,
    xkb_mod_mask_t depressed,
    xkb_layout_index_t layout);

/* == Data ================================================================= */

/** Modifiers that can be sent. The order in which they are pressed. */
static const struct _wlmim_key_send_modifier _wlmim_key_send_modifiers_[] = {
    { WLR_MODIFIER_CTRL, KEY_LEFTCTRL, XKB_KEY_Control_L },
    { WLR_MODIFIER_ALT, KEY_LEFTALT, XKB_KEY_Alt_L },
    { WLR_MODIFIER_LOGO, KEY_LEFTMETA, XKB_KEY_Super_L },
    { WLR_MODIFIER_SHIFT, KEY_LEFTSHIFT, XKB_KEY_Shift_L },
    { WLR_MODIFIER_MOD5, 0, XKB_KEY_ISO_Level3_Shift },
};

/* == Exported methods ===================================================== */

/* ------------------------------------------------------------------------- */
bool wlmim_key_lookup(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    xkb_mod_mask_t locked,
    xkb_keysym_t keysym,
    struct wlmim_key *key_ptr)
{
    if (NULL == xkb_keymap_ptr || XKB_KEY_NoSymbol == keysym) return false;

    xkb_keycode_t min = xkb_keymap_min_keycode(xkb_keymap_ptr);
    xkb_keycode_t max = xkb_keymap_max_keycode(xkb_keymap_ptr);
    if (min < 8) min = 8;
    xkb_level_index_t best_level = XKB_LEVEL_INVALID;
    // What the key gives, with the locks in effect.
    struct xkb_state *xkb_state_ptr = xkb_state_new(xkb_keymap_ptr);
    if (NULL == xkb_state_ptr) return false;

    for (xkb_keycode_t kc = min; kc <= max; ++kc) {
        xkb_level_index_t levels = xkb_keymap_num_levels_for_key(
            xkb_keymap_ptr, kc, layout);
        for (xkb_level_index_t l = 0; l < levels && l < best_level; ++l) {
            const xkb_keysym_t *syms;
            if (1 != xkb_keymap_key_get_syms_by_level(
                    xkb_keymap_ptr, kc, layout, l, &syms) ||
                syms[0] != keysym) continue;

            xkb_mod_mask_t masks[16];
            size_t n = xkb_keymap_key_get_mods_for_level(
                xkb_keymap_ptr, kc, layout, l,
                masks, sizeof(masks) / sizeof(masks[0]));
            for (size_t i = 0; i < n; ++i) {
                // Locks are states, not to be held.
                if (masks[i] & ~locked &
                    (WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2)) continue;
                masks[i] &= ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
                xkb_state_update_mask(
                    xkb_state_ptr, masks[i], 0, locked, 0, 0, layout);
                if (keysym != xkb_state_key_get_one_sym(
                        xkb_state_ptr, kc)) continue;
                key_ptr->keycode = kc - 8;
                key_ptr->modifiers = masks[i];
                key_ptr->layout = layout;
                best_level = l;
                break;
            }
        }
        if (0 == best_level) break;
    }
    xkb_state_unref(xkb_state_ptr);
    return XKB_LEVEL_INVALID != best_level;
}

/* ------------------------------------------------------------------------- */
bool wlmim_key_lookup_any_layout(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    xkb_mod_mask_t locked,
    xkb_keysym_t keysym,
    struct wlmim_key *key_ptr)
{
    if (wlmim_key_lookup(xkb_keymap_ptr, layout, locked, keysym, key_ptr)) {
        return true;
    }
    if (NULL == xkb_keymap_ptr) return false;
    xkb_layout_index_t n = xkb_keymap_num_layouts(xkb_keymap_ptr);
    for (xkb_layout_index_t l = 0; l < n; ++l) {
        if (l != layout &&
            wlmim_key_lookup(xkb_keymap_ptr, l, locked, keysym, key_ptr)) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------------- */
bool wlmim_key_send(
    struct wlr_seat *wlr_seat_ptr,
    struct wlr_keyboard *wlr_keyboard_ptr,
    uint32_t time_msec,
    const struct wlmim_key *key_ptr,
    uint32_t extra_modifiers)
{
    if (NULL == wlr_seat_ptr || NULL == wlr_keyboard_ptr ||
        NULL == wlr_seat_ptr->keyboard_state.focused_surface) return false;

    static const size_t count =
        sizeof(_wlmim_key_send_modifiers_) /
        sizeof(_wlmim_key_send_modifiers_[0]);
    uint32_t pressed[sizeof(_wlmim_key_send_modifiers_) /
                     sizeof(_wlmim_key_send_modifiers_[0])] = {};
    xkb_mod_mask_t target = key_ptr->modifiers | extra_modifiers;

    wlr_seat_set_keyboard(wlr_seat_ptr, wlr_keyboard_ptr);

    // The held keys of other modifiers are released for the while. Those of
    // the combo's stay down.
    uint32_t released[WLR_KEYBOARD_KEYS_CAP];
    size_t num_released = 0;
    xkb_mod_mask_t kept = 0;
    for (size_t i = 0; i < wlr_keyboard_ptr->num_keycodes; ++i) {
        uint32_t keycode = wlr_keyboard_ptr->keycodes[i];
        xkb_mod_mask_t modifiers = _wlmim_key_send_modifier_of(
            wlr_keyboard_ptr->keymap, wlr_keyboard_ptr->modifiers.group,
            keycode);
        if (0 == modifiers) continue;
        if (0 == (modifiers & ~target)) {
            kept |= modifiers;
            continue;
        }
        released[num_released++] = keycode;
        wlr_seat_keyboard_notify_key(
            wlr_seat_ptr, time_msec, keycode,
            WL_KEYBOARD_KEY_STATE_RELEASED);
    }

    for (size_t i = 0; i < count; ++i) {
        const struct _wlmim_key_send_modifier *m_ptr =
            &_wlmim_key_send_modifiers_[i];
        // Held by the user already: It is down for the client, too.
        if (!(target & m_ptr->modifier) || (kept & m_ptr->modifier)) {
            continue;
        }
        if (!_wlmim_key_send_modifier_key(
                wlr_keyboard_ptr->keymap, key_ptr->layout, m_ptr,
                &pressed[i])) continue;
        wlr_seat_keyboard_notify_key(
            wlr_seat_ptr, time_msec, pressed[i],
            WL_KEYBOARD_KEY_STATE_PRESSED);
    }

    _wlmim_key_send_modifiers(
        wlr_seat_ptr, wlr_keyboard_ptr, target, key_ptr->layout);
    wlr_seat_keyboard_notify_key(
        wlr_seat_ptr, time_msec, key_ptr->keycode,
        WL_KEYBOARD_KEY_STATE_PRESSED);
    wlr_seat_keyboard_notify_key(
        wlr_seat_ptr, time_msec, key_ptr->keycode,
        WL_KEYBOARD_KEY_STATE_RELEASED);

    for (size_t i = count; i > 0; --i) {
        if (0 == pressed[i - 1]) continue;
        wlr_seat_keyboard_notify_key(
            wlr_seat_ptr, time_msec, pressed[i - 1],
            WL_KEYBOARD_KEY_STATE_RELEASED);
    }
    for (size_t i = 0; i < num_released; ++i) {
        wlr_seat_keyboard_notify_key(
            wlr_seat_ptr, time_msec, released[i],
            WL_KEYBOARD_KEY_STATE_PRESSED);
    }
    wlr_seat_keyboard_notify_modifiers(
        wlr_seat_ptr, &wlr_keyboard_ptr->modifiers);
    return true;
}

/* == Local (static) methods =============================================== */

/* ------------------------------------------------------------------------- */
/**
 * @return The modifiers that holding the key sets, by the keymap: Also Hyper,
 *     Meta or Level5, wherever the options put them. 0 if it sets none. The
 *     locks (Caps Lock, Num Lock) are states, and do not count.
 */
xkb_mod_mask_t _wlmim_key_send_modifier_of(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    uint32_t keycode)
{
    if (NULL == xkb_keymap_ptr) return 0;
    struct xkb_state *xkb_state_ptr = xkb_state_new(xkb_keymap_ptr);
    if (NULL == xkb_state_ptr) return 0;
    xkb_state_update_mask(xkb_state_ptr, 0, 0, 0, 0, 0, layout);
    xkb_state_update_key(xkb_state_ptr, keycode + 8, XKB_KEY_DOWN);
    xkb_mod_mask_t modifiers = xkb_state_serialize_mods(
        xkb_state_ptr, XKB_STATE_MODS_DEPRESSED);
    xkb_state_unref(xkb_state_ptr);
    return modifiers & ~(xkb_mod_mask_t)(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
}

/* ------------------------------------------------------------------------- */
/**
 * Finds the key to press for a modifier: The one the keymap has for its
 * keysym, else the usual one.
 *
 * @return false if there's none.
 */
bool _wlmim_key_send_modifier_key(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    const struct _wlmim_key_send_modifier *m_ptr,
    uint32_t *keycode_ptr)
{
    struct wlmim_key key;
    if (wlmim_key_lookup(xkb_keymap_ptr, layout, 0, m_ptr->keysym, &key) &&
        0 == key.modifiers) {
        *keycode_ptr = key.keycode;
        return true;
    }
    *keycode_ptr = m_ptr->keycode;
    return 0 != *keycode_ptr;
}

/* ------------------------------------------------------------------------- */
/** Sends `depressed` as modifiers, in `layout`. The locks stay as they are. */
void _wlmim_key_send_modifiers(
    struct wlr_seat *wlr_seat_ptr,
    struct wlr_keyboard *wlr_keyboard_ptr,
    xkb_mod_mask_t depressed,
    xkb_layout_index_t layout)
{
    struct wlr_keyboard_modifiers modifiers = wlr_keyboard_ptr->modifiers;
    modifiers.depressed = depressed;
    modifiers.latched = 0;
    modifiers.group = layout;
    wlr_seat_keyboard_notify_modifiers(wlr_seat_ptr, &modifiers);
}

/* == Unit tests =========================================================== */

static void _wlmim_key_send_test_lookup(bs_test_t *test_ptr);
static void _wlmim_key_send_test_layouts(bs_test_t *test_ptr);
static void _wlmim_key_send_test_modifiers(bs_test_t *test_ptr);
static void _wlmim_key_send_test_held(bs_test_t *test_ptr);
static void _wlmim_key_send_test_send(bs_test_t *test_ptr);

/** Test cases. */
static const bs_test_case_t   _wlmim_key_send_test_cases[] = {
    { true, "lookup", _wlmim_key_send_test_lookup },
    { true, "layouts", _wlmim_key_send_test_layouts },
    { true, "modifiers", _wlmim_key_send_test_modifiers },
    { true, "held", _wlmim_key_send_test_held },
    { true, "send", _wlmim_key_send_test_send },
    BS_TEST_CASE_SENTINEL()
};

const bs_test_set_t wlmim_key_send_test_set = BS_TEST_SET(
    true, "key_send", _wlmim_key_send_test_cases);

/* ------------------------------------------------------------------------- */
/** Finds keys on the Sun Type 6's layout, and on one with a key for C. */
void _wlmim_key_send_test_lookup(bs_test_t *test_ptr)
{
    struct xkb_context *c = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, c);
    struct xkb_rule_names r = {
        .rules = "evdev", .model = "pc105", .layout = "us", .variant = "intl" };
    struct xkb_keymap *k = xkb_keymap_new_from_names(
        c, &r, XKB_KEYMAP_COMPILE_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);

    struct wlmim_key key;
    BS_TEST_VERIFY_TRUE(test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_z, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_Z, key.keycode);
    BS_TEST_VERIFY_EQ(test_ptr, 0, key.modifiers);

    BS_TEST_VERIFY_TRUE(test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_F1, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_F1, key.keycode);
    BS_TEST_VERIFY_EQ(test_ptr, 0, key.modifiers);

    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_ccedilla, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_COMMA, key.keycode);
    BS_TEST_VERIFY_EQ(test_ptr, WLR_MODIFIER_MOD5, key.modifiers);
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_Ccedilla, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_COMMA, key.keycode);
    BS_TEST_VERIFY_EQ(
        test_ptr, WLR_MODIFIER_MOD5 | WLR_MODIFIER_SHIFT, key.modifiers);
    BS_TEST_VERIFY_FALSE(
        test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_Cyrillic_a, &key));
    // With Caps Lock, the key gives the capital without Shift.
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup(
            k, 0, WLR_MODIFIER_CAPS, XKB_KEY_Ccedilla, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_COMMA, key.keycode);
    struct xkb_state *state = xkb_state_new(k);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, state);
    xkb_state_update_mask(
        state, key.modifiers, 0, WLR_MODIFIER_CAPS, 0, 0, 0);
    BS_TEST_VERIFY_EQ(
        test_ptr, XKB_KEY_Ccedilla,
        xkb_state_key_get_one_sym(state, KEY_COMMA + 8));
    xkb_state_unref(state);
    xkb_keymap_unref(k);

    r.layout = "br";
    r.variant = "";
    k = xkb_keymap_new_from_names(c, &r, XKB_KEYMAP_COMPILE_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_ccedilla, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_SEMICOLON, key.keycode);
    BS_TEST_VERIFY_EQ(test_ptr, 0, key.modifiers);
    xkb_keymap_unref(k);
    xkb_context_unref(c);
}

/* ------------------------------------------------------------------------- */
/** A letter not in the layout in effect is found in another one. */
void _wlmim_key_send_test_layouts(bs_test_t *test_ptr)
{
    struct xkb_context *c = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, c);
    struct xkb_rule_names r = {
        .rules = "evdev", .model = "pc105", .layout = "ru,us" };
    struct xkb_keymap *k = xkb_keymap_new_from_names(
        c, &r, XKB_KEYMAP_COMPILE_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);

    struct wlmim_key key;
    BS_TEST_VERIFY_FALSE(test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_c, &key));
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup_any_layout(k, 0, 0, XKB_KEY_c, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_C, key.keycode);
    BS_TEST_VERIFY_EQ(test_ptr, 1, key.layout);
    // The layout in effect goes first.
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_lookup_any_layout(
            k, 0, 0, XKB_KEY_Cyrillic_es, &key));
    BS_TEST_VERIFY_EQ(test_ptr, KEY_C, key.keycode);
    BS_TEST_VERIFY_EQ(test_ptr, 0, key.layout);
    BS_TEST_VERIFY_FALSE(
        test_ptr, wlmim_key_lookup_any_layout(
            k, 1, 0, XKB_KEY_Greek_alpha, &key));
    xkb_keymap_unref(k);
    xkb_context_unref(c);
}

/* ------------------------------------------------------------------------- */
/** The modifiers' keys are the keymap's: Also with the options moving them. */
void _wlmim_key_send_test_modifiers(bs_test_t *test_ptr)
{
    static const struct {
        const char *options_ptr; uint32_t modifier; uint32_t keycode;
    } cases[] = {
        { "", WLR_MODIFIER_CTRL, KEY_LEFTCTRL },
        { "", WLR_MODIFIER_ALT, KEY_LEFTALT },
        { "", WLR_MODIFIER_LOGO, KEY_LEFTMETA },
        { "", WLR_MODIFIER_SHIFT, KEY_LEFTSHIFT },
        { "ctrl:swapcaps", WLR_MODIFIER_CTRL, KEY_CAPSLOCK },
        { "altwin:swap_lalt_lwin", WLR_MODIFIER_ALT, KEY_LEFTMETA },
        { "altwin:swap_lalt_lwin", WLR_MODIFIER_LOGO, KEY_LEFTALT },
    };
    struct xkb_context *c = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, c);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct xkb_rule_names r = {
            .rules = "evdev", .model = "pc105", .layout = "us",
            .options = cases[i].options_ptr };
        struct xkb_keymap *k = xkb_keymap_new_from_names(
            c, &r, XKB_KEYMAP_COMPILE_NO_FLAGS);
        BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
        const struct _wlmim_key_send_modifier *m_ptr = NULL;
        for (size_t j = 0;
             j < sizeof(_wlmim_key_send_modifiers_) /
                 sizeof(_wlmim_key_send_modifiers_[0]); ++j) {
            if (_wlmim_key_send_modifiers_[j].modifier == cases[i].modifier) {
                m_ptr = &_wlmim_key_send_modifiers_[j];
            }
        }
        BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, m_ptr);
        uint32_t keycode = 0;
        BS_TEST_VERIFY_TRUE(
            test_ptr, _wlmim_key_send_modifier_key(k, 0, m_ptr, &keycode));
        BS_TEST_VERIFY_EQ(test_ptr, cases[i].keycode, keycode);
        xkb_keymap_unref(k);
    }
    xkb_context_unref(c);
}

/* ------------------------------------------------------------------------- */
/** The modifiers of a held key are the keymap's: Also Hyper, Meta, Level5. */
void _wlmim_key_send_test_held(bs_test_t *test_ptr)
{
    static const struct {
        const char *options_ptr; uint32_t keycode; bool modifier;
    } cases[] = {
        { "", KEY_LEFTSHIFT, true },
        { "", KEY_RIGHTALT, true },
        { "", KEY_A, false },
        // The locks are states: Released and pressed again, they'd toggle.
        { "", KEY_CAPSLOCK, false },
        { "", KEY_NUMLOCK, false },
        { "ctrl:swapcaps", KEY_CAPSLOCK, true },
        { "caps:hyper", KEY_CAPSLOCK, true },
        { "altwin:meta_win", KEY_LEFTMETA, true },
        { "altwin:meta_alt", KEY_LEFTALT, true },
        { "lv5:ralt_switch", KEY_RIGHTALT, true },
    };
    struct xkb_context *c = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, c);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        struct xkb_rule_names r = {
            .rules = "evdev", .model = "pc105", .layout = "us",
            .options = cases[i].options_ptr };
        struct xkb_keymap *k = xkb_keymap_new_from_names(
            c, &r, XKB_KEYMAP_COMPILE_NO_FLAGS);
        BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
        xkb_mod_mask_t m = _wlmim_key_send_modifier_of(k, 0, cases[i].keycode);
        BS_TEST_VERIFY_EQ(test_ptr, cases[i].modifier, 0 != m);
        BS_TEST_VERIFY_EQ(
            test_ptr, 0, m & (WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2));
        xkb_keymap_unref(k);
    }
    xkb_context_unref(c);
}

/** Keys that the client got, in @ref _wlmim_key_send_test_send. */
static struct { uint32_t keycode; uint32_t state; } _wlmim_key_send_test_keys[32];
/** Number of @ref _wlmim_key_send_test_keys. */
static size_t _wlmim_key_send_test_num_keys;

/** Grab's key method: Records the key. */
static void _wlmim_key_send_test_grab_key(
    __UNUSED__ struct wlr_seat_keyboard_grab *grab_ptr,
    __UNUSED__ uint32_t time_msec,
    uint32_t keycode,
    uint32_t state)
{
    if (_wlmim_key_send_test_num_keys >=
        sizeof(_wlmim_key_send_test_keys) /
        sizeof(_wlmim_key_send_test_keys[0])) return;
    _wlmim_key_send_test_keys[_wlmim_key_send_test_num_keys].keycode = keycode;
    _wlmim_key_send_test_keys[_wlmim_key_send_test_num_keys].state = state;
    ++_wlmim_key_send_test_num_keys;
}

/** Grab's modifiers method: Nothing to do. */
static void _wlmim_key_send_test_grab_modifiers(
    __UNUSED__ struct wlr_seat_keyboard_grab *grab_ptr,
    __UNUSED__ const struct wlr_keyboard_modifiers *modifiers_ptr) {}

/* ------------------------------------------------------------------------- */
/** Caps Lock as Hyper, held: Released while Ctrl+C is typed, then again down. */
void _wlmim_key_send_test_send(bs_test_t *test_ptr)
{
    static const struct wlr_keyboard_grab_interface grab_interface = {
        .key = _wlmim_key_send_test_grab_key,
        .modifiers = _wlmim_key_send_test_grab_modifiers,
    };
    static const struct wlr_keyboard_impl keyboard_impl = { .name = "test" };
    struct wl_display *d = wl_display_create();
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, d);
    struct wlr_seat *seat_ptr = wlr_seat_create(d, "seat0");
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, seat_ptr);
    struct xkb_context *c = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, c);
    struct xkb_rule_names r = {
        .rules = "evdev", .model = "pc105", .layout = "us",
        .options = "caps:hyper" };
    struct xkb_keymap *k = xkb_keymap_new_from_names(
        c, &r, XKB_KEYMAP_COMPILE_NO_FLAGS);
    BS_TEST_VERIFY_NEQ_OR_RETURN(test_ptr, NULL, k);
    struct wlr_keyboard kb;
    wlr_keyboard_init(&kb, &keyboard_impl, "test");
    wlr_keyboard_set_keymap(&kb, k);
    wlr_seat_set_keyboard(seat_ptr, &kb);
    struct wlr_keyboard_key_event e = {
        .keycode = KEY_CAPSLOCK, .update_state = true,
        .state = WL_KEYBOARD_KEY_STATE_PRESSED };
    wlr_keyboard_notify_key(&kb, &e);
    BS_TEST_VERIFY_NEQ(test_ptr, 0, kb.modifiers.depressed);

    struct wlr_seat_keyboard_grab grab = { .interface = &grab_interface };
    wlr_seat_keyboard_start_grab(seat_ptr, &grab);
    // Not a surface: The grab gets the keys. Just for having a focus.
    seat_ptr->keyboard_state.focused_surface = (struct wlr_surface*)&grab;
    _wlmim_key_send_test_num_keys = 0;
    struct wlmim_key key;
    BS_TEST_VERIFY_TRUE(test_ptr, wlmim_key_lookup(k, 0, 0, XKB_KEY_c, &key));
    BS_TEST_VERIFY_TRUE(
        test_ptr, wlmim_key_send(seat_ptr, &kb, 1, &key, WLR_MODIFIER_CTRL));
    seat_ptr->keyboard_state.focused_surface = NULL;
    wlr_seat_keyboard_end_grab(seat_ptr);

    static const struct { uint32_t keycode; uint32_t state; } expected[] = {
        { KEY_CAPSLOCK, WL_KEYBOARD_KEY_STATE_RELEASED },
        { KEY_LEFTCTRL, WL_KEYBOARD_KEY_STATE_PRESSED },
        { KEY_C, WL_KEYBOARD_KEY_STATE_PRESSED },
        { KEY_C, WL_KEYBOARD_KEY_STATE_RELEASED },
        { KEY_LEFTCTRL, WL_KEYBOARD_KEY_STATE_RELEASED },
        { KEY_CAPSLOCK, WL_KEYBOARD_KEY_STATE_PRESSED },
    };
    size_t n = sizeof(expected) / sizeof(expected[0]);
    BS_TEST_VERIFY_EQ(test_ptr, n, _wlmim_key_send_test_num_keys);
    for (size_t i = 0; i < n && i < _wlmim_key_send_test_num_keys; ++i) {
        BS_TEST_VERIFY_EQ(test_ptr, expected[i].keycode,
                          _wlmim_key_send_test_keys[i].keycode);
        BS_TEST_VERIFY_EQ(test_ptr, expected[i].state,
                          _wlmim_key_send_test_keys[i].state);
    }

    wlr_seat_set_keyboard(seat_ptr, NULL);
    wlr_keyboard_finish(&kb);
    xkb_keymap_unref(k);
    xkb_context_unref(c);
    wlr_seat_destroy(seat_ptr);
    wl_display_destroy(d);
}

/* == End of key_send.c ==================================================== */
