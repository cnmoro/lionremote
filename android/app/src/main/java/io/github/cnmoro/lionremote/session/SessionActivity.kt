/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import android.annotation.SuppressLint
import android.content.ClipboardManager
import android.content.Context
import android.graphics.Color
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.platform.ComposeView
import androidx.core.graphics.Insets
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsAnimationCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.lifecycleScope
import io.github.cnmoro.lionremote.core.Connections
import io.github.cnmoro.lionremote.core.Settings
import io.github.cnmoro.lionremote.ui.LionTheme
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

/** What is open on top of the desktop */
enum class Panel { NONE, MENU, OPTIONS, GESTURES, FILES, DEVICES }

class SessionActivity : ComponentActivity() {
    private lateinit var session: Session
    private lateinit var root: FrameLayout
    private lateinit var desktop: DesktopView
    private lateinit var button: FloatingButton
    private lateinit var keyRow: ComposeView
    private lateinit var layer: ComposeView
    private lateinit var wifi: WifiManager.WifiLock
    private lateinit var bars: WindowInsetsControllerCompat

    var panel by mutableStateOf(Panel.NONE)
    var full by mutableStateOf(true)
        private set
    var keyboardShown by mutableStateOf(false)
        private set
    var hasMouse by mutableStateOf(false)
        private set
    var captured by mutableStateOf(false)
        private set

    private var insets: WindowInsetsCompat? = null
    private var moving = false

    private val pick = registerForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) {
        if (it.isNotEmpty()) session.transfers.upload(it)
    }

    fun pickFiles() = pick.launch(arrayOf("*/*"))

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(null)
        val connection = intent.getStringExtra(CONNECTION)?.let { Connections.find(it) }
        if (connection == null) {
            finish()
            return
        }
        session = Session(applicationContext, connection)
        session.frameRate = fastestScreen()
        wifi = (applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager)
            .createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "LionRemote:session")
        wifi.setReferenceCounted(false)

        WindowCompat.setDecorFitsSystemWindows(window, false)
        bars = WindowCompat.getInsetsController(window, window.decorView)
        bars.systemBarsBehavior =
            WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE

        desktop = DesktopView(this, session)
        desktop.mouseSeen = { hasMouse = true }
        desktop.captureChanged = { captured = it }
        button = FloatingButton(this) { togglePanel() }
        keyRow = ComposeView(this).also {
            it.setContent {
                LionTheme(true) { KeyRow(session, keyboardShown) { keyboard(!keyboardShown) } }
            }
        }
        layer = ComposeView(this).also {
            it.setContent { LionTheme(true) { Overlay(this@SessionActivity, session) } }
        }
        root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            clipChildren = false
            addView(desktop, MATCH, MATCH)
            addView(keyRow, FrameLayout.LayoutParams(MATCH, WRAP, Gravity.BOTTOM))
            addView(button)
            addView(layer, MATCH, MATCH)
        }
        setContentView(root)
        root.addOnLayoutChangeListener { _, l, t, r, b, ol, ot, or, ob ->
            if (r - l != or - ol || b - t != ob - ot) {
                root.post {
                    button.place(false, false)
                    desktop.ownEdges(full)
                }
            }
        }

        ViewCompat.setOnApplyWindowInsetsListener(root) { _, new ->
            insets = new
            if (!moving) arrange(new)
            new
        }
        ViewCompat.setWindowInsetsAnimationCallback(root, object :
            WindowInsetsAnimationCompat.Callback(DISPATCH_MODE_STOP) {
            override fun onPrepare(animation: WindowInsetsAnimationCompat) {
                moving = animation.typeMask and WindowInsetsCompat.Type.ime() != 0
            }
            override fun onProgress(new: WindowInsetsCompat,
                                    running: List<WindowInsetsAnimationCompat>) =
                new.also { if (moving) arrange(it) }
            override fun onEnd(animation: WindowInsetsAnimationCompat) {
                moving = false
                insets?.let { arrange(it) }
            }
        })

        onBackPressedDispatcher.addCallback(this) {
            if (captured) desktop.capture(false) else togglePanel()
        }
        getSystemService(ClipboardManager::class.java)
            .addPrimaryClipChangedListener(clipListener)

        lifecycleScope.launch {
            snapshotFlow { session.status }.collect {
                if (it == Status.Ended) finish()
                if (it == Status.Connected && !Settings.gesturesShown) panel = Panel.GESTURES
            }
        }
        lifecycleScope.launch {
            snapshotFlow {
                panel != Panel.NONE || session.question != null ||
                    session.status != Status.Connected
            }.collect {
                layer.visibility = if (it) View.VISIBLE else View.GONE
                button.visibility =
                    if (it) View.INVISIBLE else View.VISIBLE
                if (!it) desktop.requestFocus()
            }
        }
        lifecycleScope.launch {
            // The keyboard of a question that is gone still takes the next "back" for itself
            var asked = false
            snapshotFlow { session.question != null }.collect {
                if (asked && !it) desktop.post { desktop.keyboard(false) }
                asked = it
            }
        }
        lifecycleScope.launch {
            snapshotFlow { Pair(Settings.keyRow, Settings.touchMode) }.collect {
                insets?.let { i -> arrange(i) }
                desktop.update()
            }
        }
        lifecycleScope.launch {
            snapshotFlow { session.connection.resize }.collect { desktop.askForSize() }
        }
        lifecycleScope.launch {
            snapshotFlow { Settings.keepAwake }.collect {
                val flag = WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
                if (it) window.addFlags(flag) else window.clearFlags(flag)
            }
        }

        fullScreen(Settings.fullScreen)
        desktop.requestFocus()
        session.start()
    }

    private val clipListener = ClipboardManager.OnPrimaryClipChangedListener {
        if (hasWindowFocus()) session.clipboardChanged()
    }

    /** Asks for the highest rate at this resolution, and returns it */
    private fun fastestScreen(): Int {
        @Suppress("DEPRECATION")
        val screen = if (Build.VERSION.SDK_INT >= 30) display else windowManager.defaultDisplay
        val now = screen?.mode ?: return 60
        val best = screen.supportedModes.filter {
            it.physicalWidth == now.physicalWidth && it.physicalHeight == now.physicalHeight
        }.maxByOrNull { it.refreshRate } ?: now
        window.attributes = window.attributes.also { it.preferredDisplayModeId = best.modeId }
        return best.refreshRate.roundToInt()
    }

    private fun togglePanel() {
        panel = when (panel) {
            Panel.NONE -> Panel.MENU
            Panel.OPTIONS -> Panel.MENU
            else -> Panel.NONE
        }
    }

    fun fullScreen(on: Boolean) {
        full = on
        if (on) bars.hide(WindowInsetsCompat.Type.systemBars())
        else bars.show(WindowInsetsCompat.Type.systemBars())
        insets?.let { arrange(it) }
        desktop.ownEdges(on)
    }

    fun keyboard(show: Boolean) = desktop.keyboard(show)

    fun captureMouse() {
        panel = Panel.NONE
        // Only something with the focus can have the pointer
        desktop.post { desktop.capture(true) }
    }

    fun resetZoom() {
        session.viewport.resetZoom()
        desktop.update()
    }

    /** Puts everything where the bars, the keyboard and the keys leave room for it */
    private fun arrange(i: WindowInsetsCompat) {
        val edges = if (full) Insets.NONE else i.getInsets(
            WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
        val ime = i.getInsets(WindowInsetsCompat.Type.ime()).bottom
        keyboardShown = insets?.isVisible(WindowInsetsCompat.Type.ime()) ?: false
        val keys = keyboardShown || ime > 0 || Settings.keyRow

        (desktop.layoutParams as FrameLayout.LayoutParams).let {
            if (it.leftMargin != edges.left || it.topMargin != edges.top ||
                it.rightMargin != edges.right || it.bottomMargin != edges.bottom) {
                it.setMargins(edges.left, edges.top, edges.right, edges.bottom)
                desktop.layoutParams = it
            }
        }
        val bottom = maxOf(ime, edges.bottom)
        keyRow.visibility = if (keys) View.VISIBLE else View.GONE
        keyRow.translationY = -bottom.toFloat()
        keyRow.setPadding(edges.left, 0, edges.right, 0)
        val row = if (keys) (KEY_ROW_DP * resources.displayMetrics.density).toInt() else 0
        desktop.cover(bottom - edges.bottom + row)
        if (button.covered != bottom + row) button.covered = bottom + row
    }

    @SuppressLint("RestrictedApi")
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.keyCode == KeyEvent.KEYCODE_BACK &&
            (event.isFromSource(InputDevice.SOURCE_MOUSE) ||
             event.device?.supportsSource(InputDevice.SOURCE_MOUSE) == true &&
             event.device?.keyboardType != InputDevice.KEYBOARD_TYPE_ALPHABETIC)) {
            if (panel == Panel.NONE) desktop.mouseBack(event)
            else if (event.action == KeyEvent.ACTION_UP) panel = Panel.NONE
            return true
        }
        // The way back from a captured pointer, when there is nothing else than a keyboard
        if (event.keyCode == KeyEvent.KEYCODE_MOVE_HOME && event.isCtrlPressed &&
            event.isAltPressed) {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                desktop.capture(false)
                session.releaseEverything()
                panel = Panel.MENU
            }
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!::session.isInitialized) return
        if (hasFocus) {
            session.clipboardChanged()
        } else {
            session.releaseEverything()
            session.leaveClipboard()
        }
    }

    override fun onStart() {
        super.onStart()
        if (!::session.isInitialized) return
        session.shown(true)
        // Otherwise the radio sleeps between packets, and they arrive in bunches
        wifi.acquire()
    }

    override fun onResume() {
        super.onResume()
        if (::desktop.isInitialized) desktop.onResume()
    }

    override fun onPause() {
        super.onPause()
        if (!::desktop.isInitialized) return
        session.savePicture()
        desktop.onPause()
    }

    override fun onStop() {
        super.onStop()
        if (!::session.isInitialized) return
        session.shown(false)
        wifi.release()
    }

    override fun onDestroy() {
        super.onDestroy()
        if (!::session.isInitialized) return
        getSystemService(ClipboardManager::class.java)
            .removePrimaryClipChangedListener(clipListener)
        session.end()
    }

    companion object {
        const val CONNECTION = "connection"
        private const val MATCH = FrameLayout.LayoutParams.MATCH_PARENT
        private const val WRAP = FrameLayout.LayoutParams.WRAP_CONTENT
    }
}
