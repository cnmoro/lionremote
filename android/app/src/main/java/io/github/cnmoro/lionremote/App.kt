/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote

import android.app.Application
import io.github.cnmoro.lionremote.core.Connections
import io.github.cnmoro.lionremote.core.Native
import io.github.cnmoro.lionremote.core.Settings
import io.github.cnmoro.lionremote.core.VideoDecoders

class App : Application() {
    override fun onCreate() {
        super.onCreate()
        Native.setup(filesDir.path, VideoDecoders.hardware("video/avc"),
                     VideoDecoders.hardware("video/hevc"))
        Settings.load(this)
        Connections.load(this)
    }
}
