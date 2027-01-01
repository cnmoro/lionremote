/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.devices

import android.Manifest
import android.content.pm.PackageManager
import android.hardware.usb.UsbConstants
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.selection.toggleable
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.Mic
import androidx.compose.material.icons.filled.Print
import androidx.compose.material.icons.filled.SdStorage
import androidx.compose.material.icons.filled.Usb
import androidx.compose.material.icons.filled.Videocam
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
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
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import androidx.core.content.ContextCompat
import io.github.cnmoro.lionremote.R

@Composable
fun DevicesScreen(devices: Devices, close: () -> Unit) {
    val context = LocalContext.current
    var waiting by remember { mutableStateOf<String?>(null) }
    val camera = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission()) { granted ->
        if (granted) waiting?.let { devices.start(it) }
        waiting = null
    }

    LaunchedEffect(Unit) { devices.open() }

    Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) {
        Column(Modifier.fillMaxSize().safeDrawingPadding()) {
            Row(Modifier.fillMaxWidth().padding(4.dp),
                verticalAlignment = Alignment.CenterVertically) {
                IconButton(close) { Icon(Icons.Default.Close, stringResource(R.string.close)) }
                Text(stringResource(R.string.devices), Modifier.weight(1f).padding(start = 4.dp),
                     style = MaterialTheme.typography.titleLarge)
            }
            if (devices.link == LinkState.CONNECTING) LinearProgressIndicator(Modifier.fillMaxWidth())
            val problem = when (devices.link) {
                LinkState.UNAVAILABLE -> stringResource(R.string.devices_none)
                else -> devices.problem
            }
            if (problem.isNotEmpty())
                Row(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.errorContainer)
                        .padding(horizontal = 16.dp, vertical = 8.dp),
                    verticalAlignment = Alignment.CenterVertically) {
                    Text(problem, Modifier.weight(1f),
                         color = MaterialTheme.colorScheme.onErrorContainer)
                    if (devices.link == LinkState.FAILED)
                        TextButton({ devices.retry() }) { Text(stringResource(R.string.try_again)) }
                }

            if (devices.list.isEmpty()) {
                Box(Modifier.fillMaxSize().padding(32.dp), Alignment.Center) {
                    Text(stringResource(R.string.devices_empty),
                         color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                return@Column
            }
            Text(stringResource(R.string.devices_help), Modifier.padding(16.dp, 8.dp),
                 style = MaterialTheme.typography.bodyMedium,
                 color = MaterialTheme.colorScheme.onSurfaceVariant)
            val possible = devices.link == LinkState.CONNECTED && devices.problem.isEmpty()
            LazyColumn(Modifier.fillMaxSize()) {
                items(devices.list, key = { it.id }) { device ->
                    Entry(device, possible || device.state != DeviceState.IDLE) { on ->
                        if (!on) {
                            devices.stop(device.id)
                        } else if (devices.needsCamera(device) &&
                                   ContextCompat.checkSelfPermission(
                                       context, Manifest.permission.CAMERA) !=
                                   PackageManager.PERMISSION_GRANTED) {
                            waiting = device.id
                            camera.launch(Manifest.permission.CAMERA)
                        } else {
                            devices.start(device.id)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun Entry(device: PhoneDevice, enabled: Boolean, change: (Boolean) -> Unit) {
    val on = device.state != DeviceState.IDLE
    Row(Modifier.fillMaxWidth()
            .toggleable(on, enabled = enabled, role = Role.Switch, onValueChange = change)
            .padding(16.dp, 10.dp),
        verticalAlignment = Alignment.CenterVertically) {
        Icon(iconOf(device.usbClass), null, tint = MaterialTheme.colorScheme.primary)
        Spacer(Modifier.width(16.dp))
        Column(Modifier.weight(1f)) {
            Text(device.name, style = MaterialTheme.typography.bodyLarge)
            val text = when {
                device.state == DeviceState.ACTIVE -> stringResource(R.string.device_used)
                device.state == DeviceState.STARTING -> stringResource(R.string.device_starting)
                else -> device.error
            }
            if (text.isNotEmpty())
                Text(text, style = MaterialTheme.typography.bodySmall,
                     color = if (on) MaterialTheme.colorScheme.onSurfaceVariant
                             else MaterialTheme.colorScheme.error)
        }
        Spacer(Modifier.width(12.dp))
        Switch(on, null, enabled = enabled)
    }
}

private fun iconOf(usbClass: Int): ImageVector = when (usbClass) {
    UsbConstants.USB_CLASS_VIDEO -> Icons.Default.Videocam
    UsbConstants.USB_CLASS_AUDIO -> Icons.Default.Mic
    UsbConstants.USB_CLASS_MASS_STORAGE -> Icons.Default.SdStorage
    UsbConstants.USB_CLASS_PRINTER -> Icons.Default.Print
    UsbConstants.USB_CLASS_HID -> Icons.Default.Keyboard
    else -> Icons.Default.Usb
}
