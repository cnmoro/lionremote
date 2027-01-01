/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.ContentPaste
import androidx.compose.material.icons.filled.FitScreen
import androidx.compose.material.icons.filled.Folder
import androidx.compose.material.icons.filled.Fullscreen
import androidx.compose.material.icons.filled.FullscreenExit
import androidx.compose.material.icons.filled.Gesture
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.KeyboardCommandKey
import androidx.compose.material.icons.filled.LockReset
import androidx.compose.material.icons.filled.Mouse
import androidx.compose.material.icons.filled.PowerSettingsNew
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.TouchApp
import androidx.compose.material.icons.filled.Usb
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.SegmentedButton
import androidx.compose.material3.SegmentedButtonDefaults
import androidx.compose.material3.SingleChoiceSegmentedButtonRow
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import io.github.cnmoro.lionremote.R
import io.github.cnmoro.lionremote.core.Settings
import io.github.cnmoro.lionremote.core.TouchMode
import io.github.cnmoro.lionremote.devices.DevicesScreen
import io.github.cnmoro.lionremote.files.FilesScreen
import io.github.cnmoro.lionremote.ui.ControlOptions
import io.github.cnmoro.lionremote.ui.KeyboardOptions as KeyboardSection
import io.github.cnmoro.lionremote.ui.PictureOptions
import io.github.cnmoro.lionremote.ui.TouchOptions
import kotlinx.coroutines.delay

@Composable
fun Overlay(activity: SessionActivity, session: Session) {
    Box(Modifier.fillMaxSize()) {
        when (val status = session.status) {
            Status.Connecting -> Waiting(
                stringResource(R.string.connecting, session.connection.title), true,
                session.question == null) { session.end() }
            Status.Reconnecting -> Waiting(stringResource(R.string.reconnecting), false,
                                           session.question == null) {
                session.end()
            }
            is Status.Failed -> Failed(status, { session.end() }, { session.reconnect() })
            Status.Connected, Status.Ended -> {}
        }
        if (session.status == Status.Connected) when (activity.panel) {
            Panel.NONE -> {}
            Panel.MENU, Panel.OPTIONS -> Menu(activity, session)
            Panel.GESTURES -> GestureHelp {
                Settings.gesturesShown = true
                activity.panel = Panel.NONE
            }
            Panel.FILES -> FilesScreen(session.transfers, activity::pickFiles) {
                activity.panel = Panel.NONE
            }
            Panel.DEVICES -> DevicesScreen(session.devices) { activity.panel = Panel.NONE }
        }
    }
    when (val q = session.question) {
        is Question.Password -> PasswordDialog(q, session.connection.title)
        is Question.Trust -> TrustDialog(q)
        null -> {}
    }
}

@Composable
private fun Waiting(text: String, opaque: Boolean, visible: Boolean, cancel: () -> Unit) {
    Box(Modifier.fillMaxSize().background(
            if (opaque) MaterialTheme.colorScheme.background else Color(0x88000000)),
        contentAlignment = Alignment.Center) {
        if (visible) Surface(shape = MaterialTheme.shapes.extraLarge,
                             color = MaterialTheme.colorScheme.surfaceContainerHigh) {
            Column(Modifier.padding(horizontal = 32.dp, vertical = 24.dp).widthIn(max = 320.dp),
                   horizontalAlignment = Alignment.CenterHorizontally) {
                CircularProgressIndicator()
                Spacer(Modifier.height(18.dp))
                Text(text, textAlign = TextAlign.Center)
                Spacer(Modifier.height(8.dp))
                TextButton(cancel) { Text(stringResource(R.string.cancel)) }
            }
        }
    }
}

@Composable
private fun Failed(status: Status.Failed, close: () -> Unit, again: () -> Unit) {
    Box(Modifier.fillMaxSize().background(Color(0xCC14100F)).safeDrawingPadding(),
        contentAlignment = Alignment.Center) {
        Surface(Modifier.padding(24.dp).widthIn(max = 420.dp),
                shape = MaterialTheme.shapes.extraLarge,
                color = MaterialTheme.colorScheme.surfaceContainerHigh) {
            Column(Modifier.verticalScroll(rememberScrollState()).padding(24.dp)) {
                Text(stringResource(when (status.reason) {
                    Session.NOT_REACHED -> R.string.failed_reach
                    Session.REFUSED -> R.string.failed_refused
                    Session.LOST -> R.string.failed_lost
                    else -> R.string.failed_other
                }), style = MaterialTheme.typography.headlineSmall)
                Spacer(Modifier.height(10.dp))
                if (status.reason == Session.NOT_REACHED) {
                    Text(stringResource(R.string.failed_reach_help))
                    Spacer(Modifier.height(8.dp))
                }
                Text(status.text, style = MaterialTheme.typography.bodySmall,
                     color = MaterialTheme.colorScheme.onSurfaceVariant)
                Spacer(Modifier.height(18.dp))
                Row(Modifier.align(Alignment.End),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    TextButton(close) { Text(stringResource(R.string.close)) }
                    Button(again) { Text(stringResource(R.string.try_again)) }
                }
            }
        }
    }
}

@Composable
private fun PasswordDialog(q: Question.Password, server: String) {
    var user by remember(q) { mutableStateOf(q.user) }
    var password by remember(q) { mutableStateOf("") }
    var save by remember(q) { mutableStateOf(true) }
    var visible by remember(q) { mutableStateOf(false) }
    val focus = remember { FocusRequester() }
    val ready = password.isNotEmpty() && (!q.needUser || user.isNotEmpty())
    fun done() {
        if (ready) q.answer(user, password, save)
    }

    AlertDialog({}, confirmButton = {
        TextButton(::done, enabled = ready) { Text(stringResource(R.string.connect)) }
    }, dismissButton = {
        TextButton(q.cancel) { Text(stringResource(R.string.cancel)) }
    }, title = {
        Text(stringResource(R.string.password_title, server), maxLines = 2,
             overflow = TextOverflow.Ellipsis, style = MaterialTheme.typography.titleLarge)
    }, text = {
        Column(Modifier.verticalScroll(rememberScrollState())) {
            if (q.wrong)
                Text(stringResource(R.string.password_wrong), Modifier.padding(bottom = 8.dp),
                     color = MaterialTheme.colorScheme.error)
            val first = Modifier.fillMaxWidth().focusRequester(focus)
            if (q.needUser)
                OutlinedTextField(user, { user = it }, first, singleLine = true,
                    label = { Text(stringResource(R.string.user_name)) },
                    keyboardOptions = KeyboardOptions(KeyboardCapitalization.None, autoCorrectEnabled = false,
                                                      imeAction = ImeAction.Next))
            OutlinedTextField(password, { password = it },
                (if (q.needUser) Modifier.fillMaxWidth() else first).testTag("password"),
                singleLine = true, label = { Text(stringResource(R.string.field_password)) },
                trailingIcon = {
                    IconButton({ visible = !visible }) {
                        Icon(if (visible) Icons.Default.VisibilityOff else Icons.Default.Visibility,
                             stringResource(R.string.show_password))
                    }
                },
                visualTransformation = if (visible) VisualTransformation.None
                                       else PasswordVisualTransformation(),
                keyboardOptions = KeyboardOptions(KeyboardCapitalization.None, autoCorrectEnabled = false,
                                                  keyboardType = KeyboardType.Password,
                                                  imeAction = ImeAction.Go),
                keyboardActions = KeyboardActions(onGo = { done() }))
            Row(Modifier.fillMaxWidth().clickable(role = Role.Checkbox) { save = !save }
                    .padding(vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically) {
                Checkbox(save, { save = it })
                Text(stringResource(R.string.save_password))
            }
        }
    })
    LaunchedEffect(q) {
        delay(150)
        focus.requestFocus()
    }
}

@Composable
private fun TrustDialog(q: Question.Trust) {
    val changed = q.kind == Session.CHANGED_CERTIFICATE || q.kind == Session.CHANGED_KEY
    AlertDialog({}, confirmButton = {
        TextButton({ q.answer(true) }) {
            Text(stringResource(if (changed) R.string.trust_anyway else R.string.trust),
                 color = if (changed) MaterialTheme.colorScheme.error
                         else MaterialTheme.colorScheme.primary)
        }
    }, dismissButton = {
        TextButton({ q.answer(false) }) { Text(stringResource(R.string.cancel)) }
    }, title = {
        Text(stringResource(if (changed) R.string.trust_changed else R.string.trust_new))
    }, text = {
        Column(Modifier.verticalScroll(rememberScrollState()),
               verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Text(stringResource(when (q.kind) {
                Session.HOST_KEY -> R.string.trust_key_text
                Session.NEW_CERTIFICATE -> R.string.trust_certificate_text
                else -> R.string.trust_changed_text
            }))
            if (q.problems and EXPIRED != 0) Text(stringResource(R.string.trust_expired))
            Text(q.text, style = MaterialTheme.typography.bodySmall,
                 fontFamily = FontFamily.Monospace,
                 color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    })
}

/** GNUTLS_CERT_EXPIRED */
private const val EXPIRED = 1 shl 10

@Composable
private fun Menu(activity: SessionActivity, session: Session) {
    val side = if (Settings.buttonRight) Alignment.CenterEnd else Alignment.CenterStart
    Box(Modifier.fillMaxSize().background(Color(0x55000000))
            .clickable(remember { MutableInteractionSource() }, null) {
                activity.panel = Panel.NONE
            }.safeDrawingPadding().padding(12.dp),
        contentAlignment = side) {
        Surface(Modifier.width(344.dp)
                    // So that a click on it isn't one on what is behind it
                    .clickable(remember { MutableInteractionSource() }, null) {},
                shape = MaterialTheme.shapes.extraLarge, shadowElevation = 12.dp,
                color = MaterialTheme.colorScheme.surfaceContainerLow) {
            if (activity.panel == Panel.OPTIONS) SessionOptions(activity, session)
            else Actions(activity, session)
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun Actions(activity: SessionActivity, session: Session) {
    LaunchedEffect(Unit) {
        while (true) {
            session.askInfo()
            delay(1000)
        }
    }
    fun then(action: () -> Unit): () -> Unit = {
        activity.panel = Panel.NONE
        action()
    }

    Column(Modifier.verticalScroll(rememberScrollState()).padding(16.dp),
           verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text(session.connection.title, maxLines = 1, overflow = TextOverflow.Ellipsis,
                     style = MaterialTheme.typography.titleMedium)
                session.info?.let {
                    val speed = if (it.kbits >= 1000) "%.1f Mbit/s".format(it.kbits / 1000f)
                                else "${it.kbits} kbit/s"
                    Text("${it.size} · " + stringResource(R.string.info_speed, it.fps, speed),
                         maxLines = 1, style = MaterialTheme.typography.bodySmall,
                         color = MaterialTheme.colorScheme.onSurfaceVariant)
                    Text("${it.encoding} · ${it.transport} · ${it.security}", maxLines = 1,
                         overflow = TextOverflow.Ellipsis,
                         style = MaterialTheme.typography.bodySmall,
                         color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
            IconButton({ activity.panel = Panel.NONE }) {
                Icon(Icons.Default.Close, stringResource(R.string.close))
            }
        }

        SingleChoiceSegmentedButtonRow(Modifier.fillMaxWidth()) {
            val modes = listOf(
                Triple(TouchMode.TOUCHPAD, R.string.mode_touchpad, Icons.Default.Mouse),
                Triple(TouchMode.DIRECT, R.string.mode_direct, Icons.Default.TouchApp))
            modes.forEachIndexed { i, (mode, name, icon) ->
                SegmentedButton(Settings.touchMode == mode, { Settings.touchMode = mode },
                                SegmentedButtonDefaults.itemShape(i, modes.size),
                                icon = { Icon(icon, null, Modifier.size(18.dp)) }) {
                    Text(stringResource(name))
                }
            }
        }

        FlowRow(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp), maxItemsInEachRow = 3) {
            val m = Modifier.weight(1f)
            Tile(m, Icons.Default.Keyboard, R.string.keyboard, activity.keyboardShown,
                 then { activity.keyboard(!activity.keyboardShown) })
            Tile(m, Icons.Default.KeyboardCommandKey, R.string.keys, Settings.keyRow) {
                Settings.keyRow = !Settings.keyRow
            }
            Tile(m, if (activity.full) Icons.Default.FullscreenExit else Icons.Default.Fullscreen,
                 R.string.full_screen, activity.full,
                 then { activity.fullScreen(!activity.full) })
            Tile(m, Icons.Default.Folder, R.string.files) { activity.panel = Panel.FILES }
            Tile(m, Icons.Default.Usb, R.string.devices) { activity.panel = Panel.DEVICES }
            Tile(m, Icons.Default.ContentPaste, R.string.paste, onClick = then(session::typeClipboard))
            Tile(m, Icons.Default.LockReset, R.string.ctrl_alt_del,
                 onClick = then { session.tapKeys(Keys.CTRL, Keys.ALT, Keys.DELETE) })
            Tile(m, Icons.Default.FitScreen, R.string.zoom_reset, onClick = then(activity::resetZoom))
            Tile(m, Icons.Default.Gesture, R.string.gestures) { activity.panel = Panel.GESTURES }
            Tile(m, Icons.Default.Settings, R.string.settings) { activity.panel = Panel.OPTIONS }
        }
        if (activity.hasMouse)
            TextButton(activity::captureMouse, Modifier.fillMaxWidth()) {
                Icon(Icons.Default.Mouse, null, Modifier.size(18.dp))
                Spacer(Modifier.width(8.dp))
                Text(stringResource(R.string.capture_mouse) + " (Ctrl+Alt+Home)")
            }

        Button({ session.end() }, Modifier.fillMaxWidth(), colors = ButtonDefaults.buttonColors(
            MaterialTheme.colorScheme.errorContainer, MaterialTheme.colorScheme.onErrorContainer)) {
            Icon(Icons.Default.PowerSettingsNew, null, Modifier.size(18.dp))
            Spacer(Modifier.width(8.dp))
            Text(stringResource(R.string.disconnect))
        }
    }
}

@Composable
private fun Tile(modifier: Modifier, icon: ImageVector, name: Int, on: Boolean = false,
                 onClick: () -> Unit) {
    val colors = MaterialTheme.colorScheme
    Surface(onClick, modifier.height(76.dp), shape = MaterialTheme.shapes.large,
            color = if (on) colors.primaryContainer else colors.surfaceContainerHigh,
            contentColor = if (on) colors.onPrimaryContainer else colors.onSurface) {
        Column(Modifier.padding(horizontal = 4.dp, vertical = 8.dp),
               verticalArrangement = Arrangement.Center,
               horizontalAlignment = Alignment.CenterHorizontally) {
            Icon(icon, null, Modifier.size(24.dp))
            Spacer(Modifier.height(4.dp))
            Text(stringResource(name), style = MaterialTheme.typography.labelSmall, maxLines = 2,
                 textAlign = TextAlign.Center, overflow = TextOverflow.Ellipsis)
        }
    }
}

@Composable
private fun SessionOptions(activity: SessionActivity, session: Session) {
    Column {
        Row(Modifier.padding(4.dp), verticalAlignment = Alignment.CenterVertically) {
            IconButton({ activity.panel = Panel.MENU }) {
                Icon(Icons.AutoMirrored.Filled.ArrowBack, stringResource(R.string.back))
            }
            Text(stringResource(R.string.settings), style = MaterialTheme.typography.titleMedium)
        }
        Column(Modifier.verticalScroll(rememberScrollState()).padding(horizontal = 12.dp)
                   .padding(bottom = 16.dp),
               verticalArrangement = Arrangement.spacedBy(18.dp)) {
            TouchOptions()
            KeyboardSection()
            PictureOptions(session.connection, session::change)
            ControlOptions(session.connection, session::change)
        }
    }
}

@Composable
private fun GestureHelp(close: () -> Unit) {
    val touchpad = Settings.touchMode == TouchMode.TOUCHPAD
    Box(Modifier.fillMaxSize().background(Color(0xB0000000)).safeDrawingPadding().padding(16.dp),
        contentAlignment = Alignment.Center) {
        Surface(Modifier.widthIn(max = 460.dp), shape = MaterialTheme.shapes.extraLarge,
                color = MaterialTheme.colorScheme.surfaceContainerLow) {
            Column(Modifier.verticalScroll(rememberScrollState()).padding(20.dp),
                   verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text(stringResource(R.string.gestures) + ": " + stringResource(
                         if (touchpad) R.string.mode_touchpad else R.string.mode_direct),
                     style = MaterialTheme.typography.titleLarge)
                val one = if (touchpad)
                    listOf(R.string.g_move, R.string.g_tap, R.string.g_hold, R.string.g_hold_drag)
                else
                    listOf(R.string.g_tap, if (Settings.swipeScrolls) R.string.g_scroll
                                           else R.string.g_drag, R.string.g_hold)
                Fingers(R.string.fingers_1, one)
                Fingers(R.string.fingers_2, listOf(R.string.g_tap2, R.string.g_scroll,
                                                   R.string.g_pinch))
                Fingers(R.string.fingers_3, listOf(R.string.g_tap3, R.string.g_pan))
                Text(stringResource(R.string.g_button),
                     style = MaterialTheme.typography.bodySmall,
                     color = MaterialTheme.colorScheme.onSurfaceVariant)
                Button(close, Modifier.align(Alignment.End)) {
                    Text(stringResource(R.string.got_it))
                }
            }
        }
    }
}

@Composable
private fun Fingers(title: Int, what: List<Int>) {
    Row {
        Text(stringResource(title), Modifier.width(84.dp),
             style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary)
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
            for (w in what) Text(stringResource(w), style = MaterialTheme.typography.bodyMedium)
        }
    }
}
