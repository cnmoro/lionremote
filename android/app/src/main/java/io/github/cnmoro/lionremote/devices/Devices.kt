/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.devices

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import androidx.core.content.IntentCompat
import io.github.cnmoro.lionremote.core.Native
import io.github.cnmoro.lionremote.session.Session

enum class DeviceState { IDLE, STARTING, ACTIVE }

/** The values of DeviceClient::State */
enum class LinkState { UNAVAILABLE, IDLE, CONNECTING, CONNECTED, FAILED }

data class PhoneDevice(val id: String, val name: String, val usbClass: Int,
                       val state: DeviceState = DeviceState.IDLE, val error: String = "")

/** What is plugged into the phone, for use on the server. Only for the main thread. */
class Devices(private val context: Context, private val session: Session) {
    val list = mutableStateListOf<PhoneDevice>()
    var link by mutableStateOf(LinkState.UNAVAILABLE)
        private set
    /** Why there is no connection, or why the server can't use devices */
    var problem by mutableStateOf("")
        private set
    val active get() = list.any { it.state != DeviceState.IDLE }

    private val usb = context.getSystemService(UsbManager::class.java)
    private var watching = false
    /** The one that Android asks the user about */
    private var asked: String? = null
    private val states = mutableMapOf<String, Pair<DeviceState, String>>()

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action == PERMISSION) {
                val device = asked?.let { find(it) }
                asked = null
                if (device != null && usb.hasPermission(device)) begin(device)
            } else {
                IntentCompat.getParcelableExtra(intent, UsbManager.EXTRA_DEVICE,
                                                UsbDevice::class.java)
                    ?.takeIf { intent.action == UsbManager.ACTION_USB_DEVICE_DETACHED }
                    ?.let { states.remove(it.deviceName) }
                look()
            }
        }
    }

    /** From when the user wants to see them, until the end of the session */
    fun open() {
        if (usb == null) return
        if (!watching) {
            watching = true
            ContextCompat.registerReceiver(context, receiver, IntentFilter().apply {
                addAction(PERMISSION)
                addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED)
                addAction(UsbManager.ACTION_USB_DEVICE_DETACHED)
            }, ContextCompat.RECEIVER_NOT_EXPORTED)
        }
        look()
        retry()
    }

    fun retry() {
        if (session.client != 0) Native.connectDevices(session.client)
    }

    fun end() {
        if (watching) context.unregisterReceiver(receiver)
        watching = false
    }

    fun disconnected() {
        states.clear()
        link = LinkState.UNAVAILABLE
        problem = ""
        publish()
    }

    private fun find(id: String) = usb?.deviceList?.values?.firstOrNull { it.deviceName == id }

    private fun look() {
        publish()
        Native.setUsbDevices(list.map { it.id }.toTypedArray(), list.map { it.name }.toTypedArray(),
            list.flatMap { d ->
                val device = find(d.id)
                listOf(device?.vendorId ?: 0, device?.productId ?: 0, d.usbClass)
            }.toIntArray())
    }

    private fun publish() {
        val now = usb?.deviceList?.values.orEmpty()
            .filter { it.deviceClass != UsbConstants.USB_CLASS_HUB }
            .sortedBy { it.deviceName }
            .map { d ->
                val (state, error) = states[d.deviceName] ?: Pair(DeviceState.IDLE, "")
                PhoneDevice(d.deviceName, nameOf(d), classOf(d), state, error)
            }
        if (now != list.toList()) {
            list.clear()
            list += now
        }
    }

    private fun nameOf(d: UsbDevice): String {
        val product = d.productName?.trim().orEmpty()
        val maker = d.manufacturerName?.trim().orEmpty()
        return when {
            product.isEmpty() && maker.isEmpty() -> "%04x:%04x".format(d.vendorId, d.productId)
            maker.isEmpty() || product.startsWith(maker, ignoreCase = true) -> product
            else -> "$maker $product".trim()
        }
    }

    /** That of the device, or of its most telling interface */
    private fun classOf(d: UsbDevice): Int {
        val classes = (0 until d.interfaceCount).map { d.getInterface(it).interfaceClass }
        return TELLING.firstOrNull { it in classes } ?: classes.firstOrNull() ?: d.deviceClass
    }

    /** Android only gives a camera to an app that may use cameras */
    fun needsCamera(device: PhoneDevice) = device.usbClass == UsbConstants.USB_CLASS_VIDEO

    fun start(id: String) {
        val device = find(id) ?: return
        if (usb.hasPermission(device)) {
            begin(device)
            return
        }
        asked = id
        usb.requestPermission(device, PendingIntent.getBroadcast(
            context, 0, Intent(PERMISSION).setPackage(context.packageName),
            PendingIntent.FLAG_MUTABLE or PendingIntent.FLAG_UPDATE_CURRENT))
    }

    private fun begin(device: UsbDevice) {
        val opened = try {
            usb.openDevice(device)
        } catch (e: SecurityException) {
            null
        }
        if (opened == null) {
            states[device.deviceName] = Pair(DeviceState.IDLE, "Android")
            publish()
            return
        }
        Native.startDevice(session.client, device.deviceName, opened.fileDescriptor)
        opened.close()
    }

    fun stop(id: String) = Native.stopDevice(session.client, id)

    fun changed(state: Int, text: String, ids: Array<String>, values: IntArray,
                errors: Array<String>) {
        link = LinkState.entries.getOrElse(state) { LinkState.FAILED }
        problem = text
        states.clear()
        for (i in ids.indices)
            states[ids[i]] = Pair(DeviceState.entries.getOrElse(values[i]) { DeviceState.IDLE },
                                  errors[i])
        publish()
    }

    private companion object {
        const val PERMISSION = "io.github.cnmoro.lionremote.USB_PERMISSION"
        val TELLING = listOf(
            UsbConstants.USB_CLASS_VIDEO, UsbConstants.USB_CLASS_AUDIO,
            UsbConstants.USB_CLASS_MASS_STORAGE, UsbConstants.USB_CLASS_PRINTER,
            UsbConstants.USB_CLASS_STILL_IMAGE, UsbConstants.USB_CLASS_CSCID,
            UsbConstants.USB_CLASS_COMM, UsbConstants.USB_CLASS_HID)
    }
}
