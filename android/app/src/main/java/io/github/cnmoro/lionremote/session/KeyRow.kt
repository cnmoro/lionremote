/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.waitForUpOrCancellation
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.KeyboardArrowLeft
import androidx.compose.material.icons.automirrored.filled.KeyboardArrowRight
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.KeyboardArrowUp
import androidx.compose.material.icons.filled.KeyboardHide
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import io.github.cnmoro.lionremote.R
import io.github.cnmoro.lionremote.core.Settings
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/** The keys that a keyboard on the screen doesn't have, in one row that scrolls */
@Composable
fun KeyRow(session: Session, keyboardShown: Boolean, toggleKeyboard: () -> Unit) {
    val colors = MaterialTheme.colorScheme
    Row(Modifier.fillMaxWidth().background(colors.surfaceContainer).height(KEY_ROW_DP.dp),
        verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.padding(start = 6.dp, end = 2.dp)) {
            Key(stringResource(if (keyboardShown) R.string.k_hide else R.string.keyboard),
                icon = if (keyboardShown) Icons.Default.KeyboardHide else Icons.Default.Keyboard,
                strong = true, onTap = toggleKeyboard)
        }
        Row(Modifier.weight(1f).horizontalScroll(rememberScrollState()).padding(horizontal = 4.dp),
            horizontalArrangement = Arrangement.spacedBy(5.dp),
            verticalAlignment = Alignment.CenterVertically) {
            Key("Esc") { session.tapKey(Keys.ESCAPE) }
            Key("Tab") { session.tapKey(Keys.TAB) }
            ModifierKey(session, ModKey.CTRL, "Ctrl")
            ModifierKey(session, ModKey.ALT, "Alt")
            ModifierKey(session, ModKey.SHIFT, "Shift")
            WindowsKey(session)
            Key("←", icon = Icons.AutoMirrored.Filled.KeyboardArrowLeft, repeat = true) {
                session.tapKey(Keys.LEFT)
            }
            Key("↑", icon = Icons.Default.KeyboardArrowUp, repeat = true) { session.tapKey(Keys.UP) }
            Key("↓", icon = Icons.Default.KeyboardArrowDown, repeat = true) {
                session.tapKey(Keys.DOWN)
            }
            Key("→", icon = Icons.AutoMirrored.Filled.KeyboardArrowRight, repeat = true) {
                session.tapKey(Keys.RIGHT)
            }
            Key("Del", repeat = true) { session.tapKey(Keys.DELETE) }
            Key("Home") { session.tapKey(Keys.HOME) }
            Key("End") { session.tapKey(Keys.END) }
            Key("PgUp", repeat = true) { session.tapKey(Keys.PAGE_UP) }
            Key("PgDn", repeat = true) { session.tapKey(Keys.PAGE_DOWN) }
            for (c in listOf("/", "|", "\\", "-", "~", "$", "*")) Key(c) { session.type(c) }
            Key("Ctrl+C") { session.tapKeys(Keys.CTRL, 'c'.code) }
            Key("Ctrl+V") { session.tapKeys(Keys.CTRL, 'v'.code) }
            Key("Ctrl+Z") { session.tapKeys(Keys.CTRL, 'z'.code) }
            Key("Alt+Tab") { session.tapKeys(Keys.ALT, Keys.TAB) }
            Key("Alt+F4") { session.tapKeys(Keys.ALT, Keys.F1 + 3) }
            Key("Win+D") { session.tapKeys(Keys.SUPER, 'd'.code) }
            for (i in 1..12) Key("F" + i) { session.tapKey(Keys.F1 + i - 1) }
            Key("Ins") { session.tapKey(Keys.INSERT) }
            Key("PrtSc") { session.tapKey(Keys.PRINT) }
            Key("Menu") { session.tapKey(Keys.MENU) }
            Key("Ctrl+Alt+Del") { session.tapKeys(Keys.CTRL, Keys.ALT, Keys.DELETE) }
        }
    }
}

const val KEY_ROW_DP = 50

/** A tap holds it until the next key or click, and holding it locks it */
@Composable
private fun ModifierKey(session: Session, modifier: ModKey, name: String) {
    val hold = session.modifiers[modifier]
    Key(name, active = hold != null, locked = hold == Hold.LOCKED,
        onHold = { session.holdModifier(modifier, Hold.LOCKED) }) {
        session.holdModifier(modifier, if (hold == null) Hold.ONCE else null)
    }
}

/** On its own it opens the menu of the system, so a tap has to do that, and at once */
@Composable
private fun WindowsKey(session: Session) {
    val hold = session.modifiers[ModKey.SUPER]
    Key("Win", active = hold != null, locked = hold == Hold.LOCKED,
        onHold = { session.holdModifier(ModKey.SUPER, Hold.ONCE) }) {
        if (hold != null) session.holdModifier(ModKey.SUPER, null)
        else session.tapKey(Keys.SUPER)
    }
}

@Composable
private fun Key(name: String, icon: ImageVector? = null, active: Boolean = false,
                locked: Boolean = false, strong: Boolean = false, repeat: Boolean = false,
                onHold: (() -> Unit)? = null, onTap: () -> Unit) {
    val colors = MaterialTheme.colorScheme
    val haptic = LocalHapticFeedback.current
    val scope = rememberCoroutineScope()
    val tap by rememberUpdatedState(onTap)
    val held by rememberUpdatedState(onHold)
    var pressed by remember { mutableStateOf(false) }
    val content = if (active) colors.onPrimary else if (strong) colors.primary else colors.onSurface

    Box(Modifier.defaultMinSize(minWidth = 44.dp).height(40.dp).clip(RoundedCornerShape(9.dp))
            .background(when {
                active -> colors.primary
                pressed -> colors.outlineVariant
                else -> colors.surfaceContainerHighest
            })
            .semantics {
                contentDescription = name
                role = Role.Button
                onClick { tap(); true }
            }
            .pointerInput(repeat) {
                awaitEachGesture {
                    awaitFirstDown()
                    pressed = true
                    var used = false
                    val job = scope.launch {
                        if (repeat) {
                            delay(380)
                            while (true) {
                                used = true
                                tap()
                                delay(45)
                            }
                        } else if (held != null) {
                            delay(380)
                            used = true
                            if (Settings.haptics)
                                haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                            held?.invoke()
                        }
                    }
                    // The row takes it away when it scrolls
                    val up = waitForUpOrCancellation()
                    job.cancel()
                    pressed = false
                    if (up != null && !used) {
                        up.consume()
                        if (Settings.haptics)
                            haptic.performHapticFeedback(HapticFeedbackType.TextHandleMove)
                        tap()
                    }
                }
            }
            .padding(horizontal = 11.dp),
        contentAlignment = Alignment.Center) {
        if (icon != null) {
            Icon(icon, null, Modifier.size(22.dp), tint = content)
        } else {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(name, color = content, fontSize = 14.sp, fontWeight = FontWeight.Medium,
                     maxLines = 1, softWrap = false)
                if (locked) Icon(Icons.Default.Lock, null, Modifier.padding(start = 4.dp).size(13.dp),
                                 tint = content)
            }
        }
    }
}
