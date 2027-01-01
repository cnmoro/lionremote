/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.graphics.Bitmap
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import io.github.cnmoro.lionremote.core.Address
import io.github.cnmoro.lionremote.core.Connection
import io.github.cnmoro.lionremote.core.Connections
import io.github.cnmoro.lionremote.core.Native
import io.github.cnmoro.lionremote.core.NativeEvents
import io.github.cnmoro.lionremote.core.Secrets
import io.github.cnmoro.lionremote.devices.Devices
import io.github.cnmoro.lionremote.files.Transfers
import java.util.concurrent.CompletableFuture
import kotlin.math.abs

sealed interface Status {
    data object Connecting : Status
    data object Connected : Status
    data object Reconnecting : Status
    data class Failed(val reason: Int, val text: String) : Status
    data object Ended : Status
}

sealed interface Question {
    class Password(val needUser: Boolean, val user: String, val wrong: Boolean,
                   val answer: (user: String, password: String, save: Boolean) -> Unit,
                   val cancel: () -> Unit) : Question
    class Trust(val kind: Int, val problems: Int, val text: String,
                val answer: (Boolean) -> Unit) : Question
}

enum class ModKey(val keySym: Int) {
    CTRL(Keys.CTRL), ALT(Keys.ALT), SHIFT(Keys.SHIFT), SUPER(Keys.SUPER)
}

enum class Hold { ONCE, LOCKED }

class Info(val server: String, val size: String, val security: String, val encoding: String,
           val transport: String, val fps: Int, val kbits: Int)

/** A desktop on the screen, with as many connections as it takes. Only for the main thread. */
class Session(private val context: Context, connection: Connection) : TextOutput {
    var connection by mutableStateOf(connection)
        private set
    val address = Address.parse(connection.address) ?: Address("", 0)

    var status by mutableStateOf<Status>(Status.Connecting)
        private set
    var question by mutableStateOf<Question?>(null)
        private set
    var name by mutableStateOf("")
        private set
    var info by mutableStateOf<Info?>(null)
        private set
    val modifiers = mutableStateMapOf<ModKey, Hold>()

    val display = Native.createDisplay()
    val viewport = Viewport()
    val transfers = Transfers(context, this)
    val devices = Devices(context, this)
    /** The view has to be drawn again */
    var changed: () -> Unit = {}
    /** How often the screen can show something new, in a second */
    var frameRate = 60
    /** Draws everything into a small picture */
    var capture: (Bitmap) -> Boolean = { false }
    var cursorShape: (Bitmap?, Int, Int) -> Unit = { _, _, _ -> }

    private val main = Handler(Looper.getMainLooper())
    var client = 0
        private set
    private var generation = 0
    private var wasConnected = false
    private var attempts = 0
    private var wantedSize: Pair<Int, Int>? = null
    private var visible = true

    // What was typed, until the server has accepted it
    private var enteredUser = ""
    private var enteredPassword: String? = null
    private var saveEntered = false
    private var refused = false
    private var asked = false

    // The pointer, in pixels of the desktop
    var pointerX = 0f
        private set
    var pointerY = 0f
        private set
    private var buttons = 0
    private var sentAt = 0L

    fun start() {
        refused = false
        connect()
    }

    private fun connect() {
        val c = connection
        val mine = ++generation
        asked = false
        val listener = Listener(mine)
        client = Native.connect(
            display, listener, address.host, address.port, "${address.host}::${address.port}",
            c.shared, c.viewOnly, c.video, c.video && c.udp, c.audio, c.codec.id, c.quality, -1,
            frameRate)
        wantedSize?.let { (w, h) -> Native.resize(client, w, h) }
    }

    /** Connects again, with other settings or because the user wants it */
    fun reconnect() {
        drop()
        attempts = 0
        status = if (wasConnected) Status.Reconnecting else Status.Connecting
        connect()
    }

    private fun drop() {
        generation++
        main.removeCallbacksAndMessages(RETRY)
        question = null
        pending?.complete(null)
        pending = null
        modifiers.clear()
        buttons = 0
        transfers.disconnected()
        devices.disconnected()
        if (client != 0) Native.disconnect(client)
        client = 0
    }

    fun end() {
        if (status == Status.Ended) return
        savePicture()
        leaveClipboard()
        drop()
        devices.end()
        status = Status.Ended
        KeepAlive.stop()
        Native.destroyDisplay(display)
    }

    fun change(new: Connection) {
        val old = connection
        connection = new
        if (Connections.find(new.id) != null) Connections.save(new)
        val again = old.copy(resize = new.resize, clipboard = new.clipboard, name = new.name) !=
                    new
        if (again && status != Status.Ended) reconnect()
    }

    fun shown(now: Boolean) {
        visible = now
        main.removeCallbacksAndMessages(SLEEP)
        if (now) {
            KeepAlive.stop()
            if (status == Status.Reconnecting && client == 0) {
                attempts = 0
                connect()
            }
        } else {
            releaseEverything()
            // Android stops us at some point anyway. This way the server knows, and it is quick
            // to come back.
            if (status == Status.Connected)
                KeepAlive.start(context, connection.id, connection.title)
            sleepLater()
        }
    }

    private fun sleepLater() {
        main.postAtTime({
            if (transfers.active || devices.active) {
                sleepLater()
            } else if (status == Status.Connected || status == Status.Reconnecting) {
                drop()
                status = Status.Reconnecting
                KeepAlive.stop()
            }
        }, SLEEP, SystemClock.uptimeMillis() + SLEEP_MS)
    }

    // The desktop

    fun wantSize(size: Pair<Int, Int>?) {
        wantedSize = size
        if (size != null && client != 0) Native.resize(client, size.first, size.second)
    }

    fun screen(refresh: Long, period: Long, lead: Long) {
        if (client != 0) Native.screen(client, refresh, period, lead)
    }

    fun refresh() {
        if (client != 0) Native.refresh(client)
    }

    fun askInfo() {
        if (client != 0) Native.askInfo(client)
    }

    fun savePicture() {
        if (status == Status.Connected) picture()?.let { Connections.savePicture(connection.id, it) }
    }

    private fun picture(): Bitmap? {
        if (viewport.desktopWidth == 0) return null
        val w = 480
        val h = (w * viewport.desktopHeight / viewport.desktopWidth).coerceIn(1, 960)
        val bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        return if (capture(bitmap)) bitmap else null
    }

    // The pointer

    fun movePointer(x: Float, y: Float) {
        pointerX = x.coerceIn(0f, maxOf(0f, viewport.desktopWidth - 1f))
        pointerY = y.coerceIn(0f, maxOf(0f, viewport.desktopHeight - 1f))
        sendPointer()
        changed()
    }

    private fun sendPointer() {
        if (client == 0) return
        sentAt = SystemClock.uptimeMillis()
        Native.pointer(client, pointerX.toInt(), pointerY.toInt(), buttons)
    }

    fun press(mask: Int) {
        buttons = buttons or mask
        sendPointer()
    }

    fun release(mask: Int) {
        if (buttons and mask == 0) return
        buttons = buttons and mask.inv()
        sendPointer()
        if (buttons == 0) used()
    }

    /** All buttons at once, for a real mouse */
    fun setButtons(mask: Int) {
        if (mask == buttons) return
        val released = buttons and mask.inv() != 0
        buttons = mask
        sendPointer()
        if (released && mask == 0) used()
    }

    fun wheel(x: Int, y: Int) {
        if (client == 0) return
        val px = pointerX.toInt()
        val py = pointerY.toInt()
        fun turn(count: Int, back: Int, forward: Int) {
            val mask = if (count < 0) back else forward
            repeat(minOf(abs(count), 20)) {
                Native.pointer(client, px, py, buttons or mask)
                Native.pointer(client, px, py, buttons)
            }
        }
        turn(y, 8, 16)
        turn(x, 32, 64)
    }

    // The keyboard

    private fun sendKey(down: Boolean, code: Int, pcCode: Int, keySym: Int) {
        if (client != 0) Native.key(client, down, code, pcCode, keySym)
    }

    /** Presses and releases a key that exists only on the screen */
    fun tapKey(keySym: Int) {
        sendKey(true, VIRTUAL + keySym, 0, keySym)
        sendKey(false, VIRTUAL + keySym, 0, keySym)
        used()
    }

    /** Several at once, like Ctrl+Alt+Del */
    fun tapKeys(vararg keySyms: Int) {
        for (k in keySyms) sendKey(true, VIRTUAL + k, 0, k)
        for (k in keySyms.reversed()) sendKey(false, VIRTUAL + k, 0, k)
        used()
    }

    /** A modifier is really held down, so that it also works with clicks and the wheel */
    fun holdModifier(modifier: ModKey, hold: Hold?) {
        val before = modifiers[modifier]
        if (hold == null) modifiers.remove(modifier) else modifiers[modifier] = hold
        if ((before == null) != (hold == null))
            sendKey(hold != null, MODIFIER + modifier.keySym, 0, modifier.keySym)
    }

    /** Something was done with the modifiers */
    private fun used() {
        for (m in modifiers.filterValues { it == Hold.ONCE }.keys.toList()) holdModifier(m, null)
    }

    override fun type(text: String) {
        var i = 0
        while (i < text.length) {
            var c = text.codePointAt(i)
            i += Character.charCount(c)
            // The server looks for a way to get exactly this character, even if that means to
            // let go of Shift
            if (ModKey.SHIFT in modifiers) c = Character.toUpperCase(c)
            tapKey(Keys.ofChar(c))
        }
    }

    override fun backspace(count: Int) = repeat(minOf(count, 500)) { tapKey(Keys.BACKSPACE) }
    override fun delete(count: Int) = repeat(minOf(count, 500)) { tapKey(Keys.DELETE) }

    override fun hardwareKey(event: android.view.KeyEvent): Boolean {
        val keySym = Keys.ofEvent(event)
        if (keySym == 0) return false
        val code = if (event.scanCode != 0) event.scanCode else 1000 + event.keyCode
        when (event.action) {
            android.view.KeyEvent.ACTION_DOWN ->
                // The server repeats keys on its own
                if (event.repeatCount == 0 || event.scanCode == 0)
                    sendKey(true, code, Keys.pcCode(event.scanCode), keySym)
            android.view.KeyEvent.ACTION_UP -> {
                sendKey(false, code, 0, 0)
                if (!android.view.KeyEvent.isModifierKey(event.keyCode)) used()
            }
        }
        return true
    }

    fun releaseEverything() {
        modifiers.clear()
        if (client != 0) Native.releaseKeys(client)
        if (buttons != 0) {
            buttons = 0
            sendPointer()
        }
    }

    // The clipboard

    private val clipboard = context.getSystemService(ClipboardManager::class.java)
    private var seenClip = 0L

    private fun hasText() = clipboard.primaryClipDescription?.let {
        it.hasMimeType("text/*") && it.label != CLIP_LABEL
    } ?: false

    /** Has to be called when it might have changed, which we only see with the focus */
    fun clipboardChanged() {
        if (!connection.clipboard || client == 0 || status != Status.Connected) return
        val time = clipboard.primaryClipDescription?.timestamp ?: 0
        if (time == seenClip) return
        seenClip = time
        if (time != 0L && hasText()) remoteClip = null
        // The text itself is only read when somebody pastes it there
        if (hasText()) Native.announceClipboard(client, true)
    }

    fun typeClipboard() {
        remoteClip?.let { return type(it.replace("\r\n", "\n")) }
        clipboard.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)
            ?.coerceToText(context)?.let { type(it.toString().replace("\r\n", "\n")) }
    }

    /** What was copied on the server, until another app could want it */
    private var remoteClip: String? = null

    private fun setClipboard(text: String) {
        if (connection.clipboard && text.isNotEmpty()) remoteClip = text
    }

    /**
     * Android shows a message every time, and servers often send whatever gets selected. So this
     * waits until the user goes somewhere else.
     */
    fun leaveClipboard() {
        val text = remoteClip ?: return
        remoteClip = null
        try {
            clipboard.setPrimaryClip(ClipData.newPlainText(CLIP_LABEL, text))
            seenClip = clipboard.primaryClipDescription?.timestamp ?: 0
        } catch (e: RuntimeException) {
            // It has a limit of about 1 MB
        }
    }

    private fun sendClipboard() {
        val text = if (connection.clipboard && hasText())
            clipboard.primaryClip?.getItemAt(0)?.coerceToText(context)?.toString() else null
        Native.sendClipboard(client, text ?: "")
    }

    // What the connection says

    @Volatile private var pending: CompletableFuture<Array<String>?>? = null

    private fun connected(newName: String, width: Int, height: Int) {
        name = newName
        status = Status.Connected
        attempts = 0
        val first = !wasConnected
        wasConnected = true
        viewport.setDesktop(width, height)
        if (first) {
            pointerX = width / 2f
            pointerY = height / 2f
        }
        // The server only tells what the pointer looks like once it is ours
        sendPointer()

        var c = connection
        if (saveEntered) {
            enteredPassword?.let { c = c.copy(user = enteredUser, password = Secrets.encrypt(it)) }
            saveEntered = false
        }
        connection = c.copy(lastUsed = System.currentTimeMillis())
        Connections.save(connection)
        seenClip = 0
        clipboardChanged()
        changed()
    }

    private fun closed(reason: Int, text: String) {
        client = 0
        question = null
        modifiers.clear()
        buttons = 0
        transfers.disconnected()
        devices.disconnected()
        when {
            reason == CANCELLED -> status = Status.Ended
            reason == REFUSED && asked -> {
                // Ask for it, instead of sending the wrong one again
                refused = true
                enteredPassword = null
                status = if (wasConnected) Status.Reconnecting else Status.Connecting
                connect()
            }
            reason == REFUSED -> status = Status.Failed(reason, text)
            wasConnected && attempts < RETRIES -> {
                status = Status.Reconnecting
                val delay = minOf(4000L, 300L shl minOf(attempts, 4))
                attempts++
                if (visible)
                    main.postAtTime({ connect() }, RETRY, SystemClock.uptimeMillis() + delay)
            }
            else -> status = Status.Failed(reason, text)
        }
    }

    private inner class Listener(val mine: Int) : NativeEvents {
        private fun later(action: () -> Unit) {
            main.post { if (mine == generation) action() }
        }

        override fun onConnected(name: String, width: Int, height: Int, secure: Boolean) =
            later { connected(name, width, height) }

        override fun onResized(width: Int, height: Int) = later {
            viewport.setDesktop(width, height)
            pointerX = pointerX.coerceIn(0f, width - 1f)
            pointerY = pointerY.coerceIn(0f, height - 1f)
            changed()
        }

        override fun onFrame() {
            if (mine == generation) changed()
        }

        // A game or a remote program moved it, and not the finger that is moving it right now
        override fun onCursorMoved(x: Int, y: Int) = later {
            if (buttons == 0 && SystemClock.uptimeMillis() - sentAt > 300) {
                pointerX = x.toFloat()
                pointerY = y.toFloat()
                changed()
            }
        }

        override fun onCursorShape(pixels: IntArray, width: Int, height: Int, hotX: Int,
                                   hotY: Int) = later {
            val visible = pixels.any { it ushr 24 != 0 }
            cursorShape(if (visible) Bitmap.createBitmap(pixels, width, height,
                                                         Bitmap.Config.ARGB_8888) else null,
                        hotX, hotY)
        }

        override fun onBell() {}
        override fun onClosed(reason: Int, text: String) = later { closed(reason, text) }

        private fun <T> ask(none: T, show: (CompletableFuture<Array<String>?>) -> Unit,
                            use: (Array<String>) -> T): T {
            val future = CompletableFuture<Array<String>?>()
            main.post {
                if (mine != generation) {
                    future.complete(null)
                } else {
                    pending = future
                    show(future)
                }
            }
            val answer = future.get()
            later { question = null }
            return if (answer == null) none else use(answer)
        }

        override fun askPassword(needUser: Boolean): Array<String>? = ask(null, { future ->
            asked = true
            val saved = connection.password.takeIf { it.isNotEmpty() && !refused }
                ?.let { Secrets.decrypt(it) }
            val known = enteredPassword ?: saved
            val user = if (enteredPassword != null) enteredUser else connection.user
            if (known != null && (!needUser || user.isNotEmpty())) {
                future.complete(arrayOf(user, known))
            } else {
                question = Question.Password(needUser, user, refused, { newUser, password, save ->
                    enteredUser = newUser
                    enteredPassword = password
                    saveEntered = save
                    refused = false
                    future.complete(arrayOf(newUser, password))
                }, { future.complete(null) })
            }
        }, { it })

        override fun verify(kind: Int, problems: Int, text: String): Boolean =
            ask(false, { future ->
                if (kind == HOST_KEY && connection.hostKey == text) {
                    future.complete(arrayOf())
                } else {
                    val changed = kind == HOST_KEY && connection.hostKey.isNotEmpty()
                    question = Question.Trust(if (changed) CHANGED_KEY else kind, problems,
                                              text) { yes ->
                        if (yes && kind == HOST_KEY) {
                            connection = connection.copy(hostKey = text)
                            if (Connections.find(connection.id) != null)
                                Connections.save(connection)
                        }
                        future.complete(if (yes) arrayOf() else null)
                    }
                }
            }, { true })

        override fun onClipboardRequested() = later { sendClipboard() }
        override fun onClipboard(text: String) = later { setClipboard(text) }

        override fun onInfo(text: String) = later {
            // The name of the server can have anything in it, the rest can't
            val lines = text.split("\n")
            if (lines.size >= 7) {
                val l = lines.takeLast(6)
                info = Info(lines.dropLast(6).joinToString(" "), l[0], l[1], l[2], l[3],
                            l[4].toIntOrNull() ?: 0, l[5].toIntOrNull() ?: 0)
            }
        }

        override fun onFilesAllowed(windows: Boolean) = later { transfers.allowed(windows) }
        override fun onFileList(request: Int, error: String, path: String, names: Array<String>,
                                modes: IntArray, sizes: LongArray) =
            later { transfers.listed(request, error, path, names, modes, sizes) }
        override fun onFileDone(request: Int, error: String) =
            later { transfers.done(request, error) }
        override fun onFileChanged(path: String) = later { transfers.changed(path) }
        override fun onFileJobs(numbers: LongArray, texts: Array<String>) =
            later { transfers.progress(numbers, texts) }
        override fun onDevices(state: Int, problem: String, ids: Array<String>,
                               states: IntArray, errors: Array<String>) =
            later { devices.changed(state, problem, ids, states, errors) }
    }

    companion object {
        // CloseReason in Client.h
        const val CANCELLED = 0
        const val NOT_REACHED = 1
        const val REFUSED = 2
        const val LOST = 4

        // VerifyKind in Client.h, and one more
        const val HOST_KEY = 0
        const val NEW_CERTIFICATE = 1
        const val CHANGED_CERTIFICATE = 2
        const val CHANGED_KEY = 3

        private const val VIRTUAL = 0x10000000
        private const val MODIFIER = 0x20000000
        private const val CLIP_LABEL = "LionRemote"
        private const val RETRIES = 40
        private const val SLEEP_MS = 90_000L
        private val RETRY = Any()
        private val SLEEP = Any()
    }
}
