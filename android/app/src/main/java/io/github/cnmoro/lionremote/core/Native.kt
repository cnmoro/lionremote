/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.core

import android.graphics.Bitmap
import android.media.MediaCodecList

/** Called on the thread of the connection. See Client.h for what they mean. */
interface NativeEvents {
    fun onConnected(name: String, width: Int, height: Int, secure: Boolean)
    fun onResized(width: Int, height: Int)
    fun onFrame()
    fun onCursorMoved(x: Int, y: Int)
    fun onCursorShape(pixels: IntArray, width: Int, height: Int, hotX: Int, hotY: Int)
    fun onBell()
    fun onClosed(reason: Int, text: String)
    fun askPassword(needUser: Boolean): Array<String>?
    fun verify(kind: Int, problems: Int, text: String): Boolean
    fun onClipboardRequested()
    fun onClipboard(text: String)
    fun onInfo(text: String)
    fun onFilesAllowed(windows: Boolean)
    fun onFileList(request: Int, error: String, path: String, names: Array<String>,
                   modes: IntArray, sizes: LongArray)
    fun onFileDone(request: Int, error: String)
    fun onFileChanged(path: String)
    fun onFileJobs(numbers: LongArray, texts: Array<String>)
    fun onDevices(state: Int, problem: String, ids: Array<String>, states: IntArray,
                  errors: Array<String>)
}

/** android/native/jni.cxx */
object Native {
    init {
        System.loadLibrary("lionremote")
    }

    external fun setup(home: String, avcDecoder: String, hevcDecoder: String)

    external fun createDisplay(): Int
    external fun destroyDisplay(display: Int)
    /** False if the desktop has to be sent again */
    external fun contextCreated(display: Int): Boolean
    external fun render(display: Int, width: Int, height: Int, x: Float, y: Float, scale: Float,
                        cursor: Boolean, cursorX: Float, cursorY: Float, cursorScale: Float)
    /** Only on the thread that renders */
    external fun snapshot(display: Int, bitmap: Bitmap): Boolean

    external fun connect(display: Int, events: NativeEvents, host: String, port: Int,
                         serverName: String, shared: Boolean, viewOnly: Boolean, video: Boolean,
                         udp: Boolean, audio: Boolean, codec: Int, quality: Int,
                         compression: Int, frameRate: Int): Int
    external fun disconnect(client: Int)
    /**
     * When the screen was drawn, the time until the next one, and how much earlier it has to be
     * ready. All in ns.
     */
    external fun screen(client: Int, refresh: Long, period: Long, lead: Long)
    external fun pointer(client: Int, x: Int, y: Int, mask: Int)
    external fun key(client: Int, down: Boolean, systemCode: Int, keyCode: Int, keySym: Int)
    external fun releaseKeys(client: Int)
    external fun resize(client: Int, width: Int, height: Int)
    external fun refresh(client: Int)
    external fun askInfo(client: Int)
    external fun announceClipboard(client: Int, available: Boolean)
    external fun sendClipboard(client: Int, text: String)

    external fun listFiles(client: Int, request: Int, path: String)
    external fun makeDirectory(client: Int, request: Int, path: String)
    external fun removeFile(client: Int, request: Int, path: String)
    external fun renameFile(client: Int, request: Int, from: String, to: String)
    external fun transfer(client: Int, upload: Boolean, from: String, directory: String,
                          name: String, type: Int, mode: Int, size: Long, mtime: Long)
    external fun cancelJob(client: Int, job: Long)
    external fun answerJob(client: Int, job: Long, overwrite: Boolean, always: Boolean)
    external fun clearJobs(client: Int)

    /** Three numbers for each: vendor, product and class */
    external fun setUsbDevices(ids: Array<String>, names: Array<String>, numbers: IntArray)
    external fun connectDevices(client: Int)
    /** The descriptor still belongs to the caller */
    external fun startDevice(client: Int, device: String, fd: Int)
    external fun stopDevice(client: Int, device: String)
}

object VideoDecoders {
    /** The name of a decoder in hardware, or nothing. Those in software are slower than FFmpeg. */
    fun hardware(mime: String): String = try {
        MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.firstOrNull { info ->
            !info.isEncoder && info.isHardwareAccelerated &&
                !info.name.endsWith(".secure") && !info.isAlias &&
                info.supportedTypes.any { it.equals(mime, ignoreCase = true) }
        }?.name ?: ""
    } catch (e: RuntimeException) {
        ""
    }
}
