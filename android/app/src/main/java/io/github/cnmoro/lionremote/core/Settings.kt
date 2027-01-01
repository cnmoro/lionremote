/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.core

import android.content.Context
import android.content.SharedPreferences
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlin.properties.ReadWriteProperty
import kotlin.reflect.KProperty

enum class TouchMode { TOUCHPAD, DIRECT }

/** How the app behaves, for all connections. */
object Settings {
    private var store: SharedPreferences? = null

    private class Value<T>(val key: String, default: T, val read: SharedPreferences.(String, T) -> T,
                           val write: SharedPreferences.Editor.(String, T) -> Unit) :
        ReadWriteProperty<Any?, T> {
        var state by mutableStateOf(default)
        fun load(from: SharedPreferences) { state = from.read(key, state) }
        override fun getValue(thisRef: Any?, property: KProperty<*>) = state
        override fun setValue(thisRef: Any?, property: KProperty<*>, value: T) {
            state = value
            store?.edit()?.apply { write(key, value) }?.apply()
        }
    }

    private val values = mutableListOf<Value<*>>()

    private fun flag(key: String, default: Boolean) =
        Value(key, default, { k, d -> getBoolean(k, d) }, { k, v -> putBoolean(k, v) })
            .also { values += it }

    private fun number(key: String, default: Float) =
        Value(key, default, { k, d -> getFloat(k, d) }, { k, v -> putFloat(k, v) })
            .also { values += it }

    private val modeName = Value("touchMode", TouchMode.TOUCHPAD.name,
                                 { k, d -> getString(k, d) ?: d }, { k, v -> putString(k, v) })
        .also { values += it }

    var touchMode: TouchMode
        get() = enumOr(modeName.state, TouchMode.TOUCHPAD)
        set(value) = modeName.setValue(this, ::touchMode, value.name)

    var pointerSpeed by number("pointerSpeed", 1f)
    var scrollSpeed by number("scrollSpeed", 1f)
    var naturalScroll by flag("naturalScroll", true)
    var swipeScrolls by flag("swipeScrolls", false)
    var haptics by flag("haptics", true)
    var keyRow by flag("keyRow", false)
    var suggestions by flag("suggestions", false)
    var fullScreen by flag("fullScreen", true)
    var keepAwake by flag("keepAwake", true)
    var gesturesShown by flag("gesturesShown", false)
    /** The floating button: which side, and how far down from 0 to 1 */
    var buttonRight by flag("buttonRight", true)
    var buttonY by number("buttonY", 0.35f)

    fun load(context: Context) {
        val s = context.getSharedPreferences("settings", Context.MODE_PRIVATE)
        store = s
        values.forEach { it.load(s) }
    }
}
