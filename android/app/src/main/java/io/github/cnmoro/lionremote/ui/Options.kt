/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.res.stringResource
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.Row
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import io.github.cnmoro.lionremote.R
import io.github.cnmoro.lionremote.core.Codec
import io.github.cnmoro.lionremote.core.Connection
import io.github.cnmoro.lionremote.core.ResizeMode
import io.github.cnmoro.lionremote.core.Settings
import io.github.cnmoro.lionremote.core.TouchMode
import kotlin.math.roundToInt

// The same options are in the settings, in a new connection, and in the menu of a session

@Composable
fun PictureOptions(c: Connection, change: (Connection) -> Unit) {
    Section(stringResource(R.string.section_picture)) {
        ChoiceRow(stringResource(R.string.desktop_size), listOf(
            ResizeMode.COMFORTABLE to stringResource(R.string.size_comfortable),
            ResizeMode.SPACIOUS to stringResource(R.string.size_spacious),
            ResizeMode.NATIVE to stringResource(R.string.size_native),
            ResizeMode.KEEP to stringResource(R.string.size_keep)), c.resize,
            stringResource(when (c.resize) {
                ResizeMode.COMFORTABLE -> R.string.size_comfortable_help
                ResizeMode.SPACIOUS -> R.string.size_spacious_help
                ResizeMode.NATIVE -> R.string.size_native_help
                ResizeMode.KEEP -> R.string.size_keep_help
            })) { change(c.copy(resize = it)) }
        Quality(c.quality) { change(c.copy(quality = it)) }
        SwitchRow(stringResource(R.string.video), c.video, stringResource(R.string.video_help)) {
            change(c.copy(video = it))
        }
        if (c.video) {
            ChoiceRow(stringResource(R.string.codec), listOf(
                Codec.AUTO to stringResource(R.string.automatic), Codec.H264 to "H.264",
                Codec.HEVC to "HEVC",
                Codec.LCEVC to stringResource(R.string.codec_lcevc)), c.codec) {
                change(c.copy(codec = it))
            }
            SwitchRow(stringResource(R.string.udp), c.udp, stringResource(R.string.udp_help)) {
                change(c.copy(udp = it))
            }
        }
    }
}

/** Only tells when the finger is gone, as every change means to connect again */
@Composable
private fun Quality(quality: Int, change: (Int) -> Unit) {
    var value by remember(quality) { mutableFloatStateOf(quality.toFloat()) }
    Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 4.dp)) {
        Row {
            Text(stringResource(R.string.quality), Modifier.weight(1f),
                 style = MaterialTheme.typography.bodyLarge)
            Text("${value.roundToInt()}", style = MaterialTheme.typography.bodyMedium,
                 color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Slider(value, { value = it }, valueRange = 0f..9f, steps = 8,
               onValueChangeFinished = { change(value.roundToInt()) })
    }
}

@Composable
fun ControlOptions(c: Connection, change: (Connection) -> Unit) {
    Section(stringResource(R.string.section_control)) {
        SwitchRow(stringResource(R.string.sound), c.audio) { change(c.copy(audio = it)) }
        SwitchRow(stringResource(R.string.clipboard), c.clipboard) {
            change(c.copy(clipboard = it))
        }
        SwitchRow(stringResource(R.string.view_only), c.viewOnly) { change(c.copy(viewOnly = it)) }
        SwitchRow(stringResource(R.string.shared), c.shared) { change(c.copy(shared = it)) }
    }
}

private fun percent(value: Float) = "${(value * 100).roundToInt()}%"

@Composable
fun TouchOptions() {
    Section(stringResource(R.string.section_touch)) {
        ChoiceRow(stringResource(R.string.touch_mode), listOf(
            TouchMode.TOUCHPAD to stringResource(R.string.mode_touchpad),
            TouchMode.DIRECT to stringResource(R.string.mode_direct)), Settings.touchMode,
            stringResource(if (Settings.touchMode == TouchMode.TOUCHPAD)
                R.string.mode_touchpad_help else R.string.mode_direct_help)) {
            Settings.touchMode = it
        }
        SliderRow(stringResource(R.string.pointer_speed), Settings.pointerSpeed, 0.3f..3f,
                  label = ::percent) { Settings.pointerSpeed = it }
        SliderRow(stringResource(R.string.scroll_speed), Settings.scrollSpeed, 0.3f..3f,
                  label = ::percent) { Settings.scrollSpeed = it }
        SwitchRow(stringResource(R.string.natural_scroll), Settings.naturalScroll) {
            Settings.naturalScroll = it
        }
        SwitchRow(stringResource(R.string.swipe_scrolls), Settings.swipeScrolls,
                  stringResource(R.string.swipe_scrolls_help)) { Settings.swipeScrolls = it }
        SwitchRow(stringResource(R.string.haptics), Settings.haptics) { Settings.haptics = it }
    }
}

@Composable
fun KeyboardOptions() {
    Section(stringResource(R.string.section_keyboard)) {
        SwitchRow(stringResource(R.string.key_row_always), Settings.keyRow) {
            Settings.keyRow = it
        }
        SwitchRow(stringResource(R.string.suggestions), Settings.suggestions,
                  stringResource(R.string.suggestions_help)) { Settings.suggestions = it }
    }
}

@Composable
fun AppOptions() {
    Section(stringResource(R.string.section_app)) {
        SwitchRow(stringResource(R.string.start_full), Settings.fullScreen) {
            Settings.fullScreen = it
        }
        SwitchRow(stringResource(R.string.keep_awake), Settings.keepAwake) {
            Settings.keepAwake = it
        }
    }
}
