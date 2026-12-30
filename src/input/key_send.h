/* ========================================================================= */
/**
 * @file key_send.h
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
#ifndef __WLMAKER_INPUT_KEY_SEND_H__
#define __WLMAKER_INPUT_KEY_SEND_H__

#include <libbase/libbase.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

struct wlr_keyboard;
struct wlr_seat;

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

/** A key of a keymap, and the modifiers to hold for getting a keysym. */
struct wlmim_key {
    /** Keycode, as libinput and Wayland count: XKB's minus 8. */
    uint32_t                  keycode;
    /** Real modifiers to hold for the keysym's shift level. */
    xkb_mod_mask_t            modifiers;
    /** The layout (group) that has the key. */
    xkb_layout_index_t        layout;
};

/**
 * Looks up the key that produces `keysym`. The lowest shift level wins.
 *
 * @param xkb_keymap_ptr
 * @param layout              Index of the layout to search.
 * @param locked              Locked modifiers (Caps, Num) that are in effect,
 *                            for typing a character. 0 for a key combo.
 * @param keysym
 * @param key_ptr
 *
 * @return true if found.
 */
bool wlmim_key_lookup(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    xkb_mod_mask_t locked,
    xkb_keysym_t keysym,
    struct wlmim_key *key_ptr);

/**
 * Looks up the key that produces `keysym`, as @ref wlmim_key_lookup does. If
 * the layout has no such key, the other layouts are searched: A shortcut like
 * Ctrl+C works also while the layout in effect has no Latin letters.
 *
 * @return true if found.
 */
bool wlmim_key_lookup_any_layout(
    struct xkb_keymap *xkb_keymap_ptr,
    xkb_layout_index_t layout,
    xkb_mod_mask_t locked,
    xkb_keysym_t keysym,
    struct wlmim_key *key_ptr);

/**
 * Types one key into the focused surface: Press, release, and before and
 * after that the modifiers. Modifiers the user holds, but not wanted for the
 * key are released for it, and pressed again at the end.
 *
 * The modifiers are also pressed as keys: XWayland follows the keys, not the
 * modifier state it gets from the compositor. Their keys are looked up in the
 * keymap: With options like ctrl:swapcaps, Control is not on its usual key.
 * The key's layout is in effect for it, the keyboard's again after it.
 *
 * @param wlr_seat_ptr
 * @param wlr_keyboard_ptr    The keyboard whose keymap `key_ptr` is from.
 * @param time_msec
 * @param key_ptr
 * @param extra_modifiers     Added to the key's own, see
 *                            `enum wlr_keyboard_modifiers`.
 *
 * @return false if there is no focused surface.
 */
bool wlmim_key_send(
    struct wlr_seat *wlr_seat_ptr,
    struct wlr_keyboard *wlr_keyboard_ptr,
    uint32_t time_msec,
    const struct wlmim_key *key_ptr,
    uint32_t extra_modifiers);

/** Unit test set. */
extern const bs_test_set_t    wlmim_key_send_test_set;

#ifdef __cplusplus
}  // extern "C"
#endif  // __cplusplus

#endif /* __WLMAKER_INPUT_KEY_SEND_H__ */
/* == End of key_send.h ==================================================== */
