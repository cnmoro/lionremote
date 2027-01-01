/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import android.view.KeyCharacterMap
import android.view.KeyEvent

/** X11 keysyms, which is what VNC has for keys */
object Keys {
    const val BACKSPACE = 0xff08
    const val TAB = 0xff09
    const val ENTER = 0xff0d
    const val ESCAPE = 0xff1b
    const val HOME = 0xff50
    const val LEFT = 0xff51
    const val UP = 0xff52
    const val RIGHT = 0xff53
    const val DOWN = 0xff54
    const val PAGE_UP = 0xff55
    const val PAGE_DOWN = 0xff56
    const val END = 0xff57
    const val PRINT = 0xff61
    const val INSERT = 0xff63
    const val MENU = 0xff67
    const val F1 = 0xffbe
    const val SHIFT = 0xffe1
    const val CTRL = 0xffe3
    const val ALT = 0xffe9
    const val SUPER = 0xffeb
    const val DELETE = 0xffff

    fun ofChar(codePoint: Int): Int = when (codePoint) {
        '\n'.code, '\r'.code -> ENTER
        '\t'.code -> TAB
        '\b'.code -> BACKSPACE
        in 0x20..0x7e, in 0xa0..0xff -> codePoint
        else -> 0x01000000 or codePoint
    }

    private val special = mapOf(
        KeyEvent.KEYCODE_DEL to BACKSPACE,
        KeyEvent.KEYCODE_TAB to TAB,
        KeyEvent.KEYCODE_ENTER to ENTER,
        KeyEvent.KEYCODE_ESCAPE to ESCAPE,
        KeyEvent.KEYCODE_FORWARD_DEL to DELETE,
        KeyEvent.KEYCODE_INSERT to INSERT,
        KeyEvent.KEYCODE_MOVE_HOME to HOME,
        KeyEvent.KEYCODE_MOVE_END to END,
        KeyEvent.KEYCODE_PAGE_UP to PAGE_UP,
        KeyEvent.KEYCODE_PAGE_DOWN to PAGE_DOWN,
        KeyEvent.KEYCODE_DPAD_LEFT to LEFT,
        KeyEvent.KEYCODE_DPAD_RIGHT to RIGHT,
        KeyEvent.KEYCODE_DPAD_UP to UP,
        KeyEvent.KEYCODE_DPAD_DOWN to DOWN,
        KeyEvent.KEYCODE_DPAD_CENTER to ENTER,
        KeyEvent.KEYCODE_SHIFT_LEFT to SHIFT,
        KeyEvent.KEYCODE_SHIFT_RIGHT to 0xffe2,
        KeyEvent.KEYCODE_CTRL_LEFT to CTRL,
        KeyEvent.KEYCODE_CTRL_RIGHT to 0xffe4,
        KeyEvent.KEYCODE_ALT_LEFT to ALT,
        KeyEvent.KEYCODE_ALT_RIGHT to 0xfe03,       // AltGr
        KeyEvent.KEYCODE_META_LEFT to SUPER,
        KeyEvent.KEYCODE_META_RIGHT to 0xffec,
        KeyEvent.KEYCODE_CAPS_LOCK to 0xffe5,
        KeyEvent.KEYCODE_NUM_LOCK to 0xff7f,
        KeyEvent.KEYCODE_SCROLL_LOCK to 0xff14,
        KeyEvent.KEYCODE_BREAK to 0xff13,
        KeyEvent.KEYCODE_SYSRQ to PRINT,
        KeyEvent.KEYCODE_MENU to MENU,
        KeyEvent.KEYCODE_NUMPAD_ENTER to 0xff8d,
        KeyEvent.KEYCODE_NUMPAD_ADD to 0xffab,
        KeyEvent.KEYCODE_NUMPAD_SUBTRACT to 0xffad,
        KeyEvent.KEYCODE_NUMPAD_MULTIPLY to 0xffaa,
        KeyEvent.KEYCODE_NUMPAD_DIVIDE to 0xffaf,
        KeyEvent.KEYCODE_HENKAN to 0xff23,
        KeyEvent.KEYCODE_MUHENKAN to 0xff22,
        KeyEvent.KEYCODE_KATAKANA_HIRAGANA to 0xff27,
        KeyEvent.KEYCODE_ZENKAKU_HANKAKU to 0xff2a,
    )

    /** With and without Num Lock */
    private val numberPad = mapOf(
        KeyEvent.KEYCODE_NUMPAD_0 to Pair(0xffb0, 0xff9e),
        KeyEvent.KEYCODE_NUMPAD_1 to Pair(0xffb1, 0xff9c),
        KeyEvent.KEYCODE_NUMPAD_2 to Pair(0xffb2, 0xff99),
        KeyEvent.KEYCODE_NUMPAD_3 to Pair(0xffb3, 0xff9b),
        KeyEvent.KEYCODE_NUMPAD_4 to Pair(0xffb4, 0xff96),
        KeyEvent.KEYCODE_NUMPAD_5 to Pair(0xffb5, 0xff9d),
        KeyEvent.KEYCODE_NUMPAD_6 to Pair(0xffb6, 0xff98),
        KeyEvent.KEYCODE_NUMPAD_7 to Pair(0xffb7, 0xff95),
        KeyEvent.KEYCODE_NUMPAD_8 to Pair(0xffb8, 0xff97),
        KeyEvent.KEYCODE_NUMPAD_9 to Pair(0xffb9, 0xff9a),
        KeyEvent.KEYCODE_NUMPAD_DOT to Pair(0xffae, 0xff9f),
    )

    private val dead = mapOf(
        '\u0060'.code to 0xfe50, '\u00b4'.code to 0xfe51, '\u02c6'.code to 0xfe52,
        '^'.code to 0xfe52, '\u02dc'.code to 0xfe53, '~'.code to 0xfe53,
        '\u00a8'.code to 0xfe57, '\u00b8'.code to 0xfe5b, '\u02da'.code to 0xfe58,
    )

    /** Returns 0 for a key that isn't ours, like those for the volume */
    fun ofEvent(event: KeyEvent): Int {
        special[event.keyCode]?.let { return it }
        numberPad[event.keyCode]?.let { return if (event.isNumLockOn) it.first else it.second }
        if (event.keyCode in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12)
            return F1 + event.keyCode - KeyEvent.KEYCODE_F1
        // Ctrl and Alt are keys of their own here, what we want is the letter
        val meta = event.metaState and (KeyEvent.META_CTRL_MASK or KeyEvent.META_META_MASK or
                                        KeyEvent.META_ALT_LEFT_ON).inv()
        val altGr = event.metaState and KeyEvent.META_ALT_RIGHT_ON != 0
        val char = event.getUnicodeChar(if (altGr) meta else meta and KeyEvent.META_ALT_MASK.inv())
        if (char == 0) return 0
        if (char and KeyCharacterMap.COMBINING_ACCENT != 0) {
            val accent = char and KeyCharacterMap.COMBINING_ACCENT_MASK
            return dead[accent] ?: ofChar(accent)
        }
        return ofChar(char)
    }

    /** From Linux to the codes of a PC keyboard, which are the same up to F12 */
    private val extended = mapOf(
        96 to 0x9c, 97 to 0x9d, 98 to 0xb5, 99 to 0x54, 100 to 0xb8, 102 to 0xc7, 103 to 0xc8,
        104 to 0xc9, 105 to 0xcb, 106 to 0xcd, 107 to 0xcf, 108 to 0xd0, 109 to 0xd1,
        110 to 0xd2, 111 to 0xd3, 119 to 0xc6, 125 to 0xdb, 126 to 0xdc, 127 to 0xdd,
        89 to 0x73, 92 to 0x79, 93 to 0x70, 94 to 0x7b, 124 to 0x7d,
    )

    /** 0 is for what isn't known, then the server goes by the keysym */
    fun pcCode(scanCode: Int): Int = if (scanCode in 1..88) scanCode else extended[scanCode] ?: 0
}
