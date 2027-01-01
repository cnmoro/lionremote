/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Rect
import android.graphics.Region
import android.opengl.GLSurfaceView
import android.os.Build
import android.os.Looper
import android.text.InputType
import android.view.Choreographer
import android.view.HapticFeedbackConstants
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.PointerIcon
import android.view.Surface
import android.view.SurfaceHolder
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import io.github.cnmoro.lionremote.core.Native
import io.github.cnmoro.lionremote.core.Settings
import io.github.cnmoro.lionremote.core.TouchMode
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import javax.microedition.khronos.egl.EGLConfig
import javax.microedition.khronos.opengles.GL10
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

/** Shows the desktop, and turns everything that happens to it into what the server understands. */
@SuppressLint("ViewConstructor")
class DesktopView(context: Context, private val session: Session) :
    GLSurfaceView(context), GestureOutput {

    private class Frame(val x: Float, val y: Float, val scale: Float, val cursor: Boolean,
                        val cursorX: Float, val cursorY: Float, val cursorScale: Float)

    @Volatile private var frame = Frame(0f, 0f, 1f, false, 0f, 0f, 1f)
    private val density = resources.displayMetrics.density
    private val viewport get() = session.viewport

    /** A real mouse was used last, so Android shows the pointer, and not us */
    private var mouse = false
    private var wheelX = 0f
    private var wheelY = 0f

    /** Called with true when there is a real mouse */
    var mouseSeen: () -> Unit = {}
    var captureChanged: (Boolean) -> Unit = {}

    private val gestures = Gestures(this, object : GestureOptions {
        // With the pointer captured, the touchpad of a laptop has no places on the screen
        override val touchMode get() =
            if (hasPointerCapture()) TouchMode.TOUCHPAD else if (stylus) TouchMode.DIRECT
            else Settings.touchMode
        override val pointerSpeed get() = Settings.pointerSpeed
        override val scrollSpeed get() = Settings.scrollSpeed
        override val naturalScroll get() = Settings.naturalScroll
        override val swipeScrolls get() = Settings.swipeScrolls && !stylus
    }, { ms, action ->
        val r = Runnable { action() }
        postDelayed(r, ms)
        return@Gestures { removeCallbacks(r) }
    }, density)
    private var stylus = false

    init {
        setEGLContextClientVersion(3)
        setEGLConfigChooser(8, 8, 8, 0, 0, 0)
        preserveEGLContextOnPause = true
        setRenderer(object : Renderer {
            private var width = 0
            private var height = 0
            override fun onSurfaceCreated(gl: GL10?, config: EGLConfig?) {
                if (!Native.contextCreated(session.display)) post { session.refresh() }
            }
            override fun onSurfaceChanged(gl: GL10?, w: Int, h: Int) {
                width = w
                height = h
            }
            override fun onDrawFrame(gl: GL10?) {
                val f = frame
                Native.render(session.display, width, height, f.x, f.y, f.scale, f.cursor,
                              f.cursorX, f.cursorY, f.cursorScale)
            }
        })
        renderMode = RENDERMODE_WHEN_DIRTY
        isFocusable = true
        isFocusableInTouchMode = true
        defaultFocusHighlightEnabled = false
        session.changed = ::redraw
        session.capture = ::capture
        session.cursorShape = ::setCursor
    }

    // Screens change their rate and drift, so have a look now and then
    private val watchScreen = object : Runnable, Choreographer.FrameCallback {
        override fun run() {
            if (Build.VERSION.SDK_INT >= 33)
                Choreographer.getInstance().postVsyncCallback {
                    val next = it.preferredFrameTimeline
                    seen(next.expectedPresentationTimeNanos,
                         next.expectedPresentationTimeNanos - next.deadlineNanos)
                }
            else
                Choreographer.getInstance().postFrameCallback(this)
        }
        override fun doFrame(time: Long) = seen(time, 6_000_000)
        private fun seen(time: Long, lead: Long) {
            val rate = display?.refreshRate ?: 60f
            session.screen(time, (1e9 / rate).toLong(), lead)
            removeCallbacks(this)
            if (isAttachedToWindow) postDelayed(this, 500)
        }
    }

    override fun onResume() {
        super.onResume()
        removeCallbacks(watchScreen)
        post(watchScreen)
    }

    override fun onPause() {
        removeCallbacks(watchScreen)
        Choreographer.getInstance().removeFrameCallback(watchScreen)
        super.onPause()
    }

    private fun capture(bitmap: Bitmap): Boolean {
        val done = CountDownLatch(1)
        var ok = false
        queueEvent {
            ok = Native.snapshot(session.display, bitmap)
            done.countDown()
        }
        return done.await(500, TimeUnit.MILLISECONDS) && ok
    }

    /** From any thread. Only where things are is up to the main thread. */
    private fun redraw() {
        if (Looper.myLooper() == Looper.getMainLooper()) update() else requestRender()
    }

    fun update() {
        val scale = viewport.scale
        val cursor = !session.connection.viewOnly &&
                     (hasPointerCapture() || (!mouse && Settings.touchMode == TouchMode.TOUCHPAD))
        frame = Frame(viewport.x, viewport.y, scale, cursor,
                      viewport.toScreenX(session.pointerX), viewport.toScreenY(session.pointerY),
                      max(scale, 0.75f * density))
        requestRender()
    }

    // Android slows the screen down for what it takes for a still picture
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, w: Int, h: Int) {
        super.surfaceChanged(holder, format, w, h)
        if (Build.VERSION.SDK_INT >= 30)
            holder.surface.setFrameRate(session.frameRate.toFloat(),
                                        Surface.FRAME_RATE_COMPATIBILITY_DEFAULT)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        viewport.setSize(w, h)
        update()
        removeCallbacks(askSize)
        // It changes several times while the phone turns
        postDelayed(askSize, if (oldw == 0) 0 else 250)
    }

    private val askSize = Runnable { askForSize() }

    fun askForSize() {
        if (width > 0)
            session.wantSize(DesktopSize.choose(session.connection.resize, width, height, density))
    }

    /** Edges of the screen belong to Android, except in full screen */
    fun ownEdges(own: Boolean) {
        systemGestureExclusionRects = if (own) listOf(Rect(0, 0, width, height)) else emptyList()
    }

    /** How much of it is under the keyboard and the keys */
    fun cover(pixels: Int) {
        if (pixels == viewport.covered) return
        val more = pixels > viewport.covered
        viewport.cover(pixels)
        if (more) viewport.reveal(session.pointerX, session.pointerY, 0.25f)
        update()
    }

    // What the gestures do

    override fun moveBy(dx: Float, dy: Float) {
        session.movePointer(session.pointerX + dx / viewport.scale,
                            session.pointerY + dy / viewport.scale)
        viewport.reveal(session.pointerX, session.pointerY)
        update()
    }

    override fun moveTo(x: Float, y: Float) =
        session.movePointer(viewport.toDesktopX(x), viewport.toDesktopY(y))

    override fun press(button: Button) = session.press(button.mask)
    override fun release(button: Button) = session.release(button.mask)
    override fun wheel(x: Int, y: Int) = session.wheel(x, y)

    override fun pan(dx: Float, dy: Float) {
        viewport.pan(dx, dy)
        update()
    }

    override fun zoom(factor: Float, x: Float, y: Float) {
        viewport.zoomBy(factor, x, y)
        update()
    }

    override fun buzz() {
        if (Settings.haptics) performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
    }

    // Fingers

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (isMouse(event)) return onMouse(event)
        if (event.actionMasked == MotionEvent.ACTION_DOWN) {
            requestFocus()
            // Every movement at once, instead of together before the next frame
            requestUnbufferedDispatch(event)
            stylus = event.getToolType(0) == MotionEvent.TOOL_TYPE_STYLUS
            if (mouse) {
                mouse = false
                update()
            }
        }
        if (session.connection.viewOnly && Settings.touchMode == TouchMode.DIRECT)
            stylus = false
        return fingers(event)
    }

    private fun fingers(event: MotionEvent): Boolean {
        fun all(except: Int = -1) = (0 until event.pointerCount).filter { it != except }
            .map { Finger(event.getPointerId(it), event.getX(it), event.getY(it)) }
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                if (stylus && event.buttonState and MotionEvent.BUTTON_STYLUS_PRIMARY != 0) {
                    moveTo(event.x, event.y)
                    press(Button.RIGHT)
                    release(Button.RIGHT)
                    return true
                }
                gestures.down(all(), event.eventTime)
            }
            MotionEvent.ACTION_MOVE -> gestures.move(all(), event.eventTime)
            MotionEvent.ACTION_POINTER_UP -> gestures.up(all(event.actionIndex), event.eventTime)
            MotionEvent.ACTION_UP -> gestures.up(emptyList(), event.eventTime)
            MotionEvent.ACTION_CANCEL -> gestures.cancel()
        }
        return true
    }

    // A mouse

    private fun isMouse(event: MotionEvent) =
        event.isFromSource(InputDevice.SOURCE_MOUSE) &&
            event.getToolType(0) != MotionEvent.TOOL_TYPE_STYLUS &&
            // Some phones say that about a finger that was injected
            (event.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE ||
             event.device?.supportsSource(InputDevice.SOURCE_MOUSE) == true)

    override fun onGenericMotionEvent(event: MotionEvent): Boolean {
        if (isMouse(event)) return onMouse(event)
        if (event.getToolType(0) == MotionEvent.TOOL_TYPE_STYLUS &&
            event.actionMasked == MotionEvent.ACTION_HOVER_MOVE) {
            moveTo(event.x, event.y)
            return true
        }
        return super.onGenericMotionEvent(event)
    }

    override fun onHoverEvent(event: MotionEvent): Boolean =
        if (isMouse(event)) onMouse(event) else super.onHoverEvent(event)

    private fun onMouse(event: MotionEvent): Boolean {
        if (!mouse) {
            mouse = true
            mouseSeen()
            update()
        }
        // Two fingers on the touchpad of a laptop look like one that drags
        if (Build.VERSION.SDK_INT >= 34) {
            if (event.classification == MotionEvent.CLASSIFICATION_TWO_FINGER_SWIPE) {
                val step = Gestures.STEP_DP * density / Settings.scrollSpeed
                turn(event.getAxisValue(MotionEvent.AXIS_GESTURE_SCROLL_X_DISTANCE) / step,
                     event.getAxisValue(MotionEvent.AXIS_GESTURE_SCROLL_Y_DISTANCE) / step)
                return true
            }
            if (event.classification == MotionEvent.CLASSIFICATION_PINCH) {
                val factor = event.getAxisValue(MotionEvent.AXIS_GESTURE_PINCH_SCALE_FACTOR)
                if (factor > 0) zoom(factor, event.x, event.y)
                return true
            }
        }
        if (event.actionMasked != MotionEvent.ACTION_HOVER_EXIT) {
            val mask = buttons(event)
            // The place goes first, so that a press is where the pointer is
            moveTo(event.x, event.y)
            session.setButtons(mask)
        }
        if (event.actionMasked == MotionEvent.ACTION_SCROLL)
            turn(event.getAxisValue(MotionEvent.AXIS_HSCROLL),
                 -event.getAxisValue(MotionEvent.AXIS_VSCROLL))
        if (event.actionMasked == MotionEvent.ACTION_DOWN) {
            requestFocus()
            requestUnbufferedDispatch(event)
        }
        return true
    }

    private fun turn(x: Float, y: Float) {
        wheelX += x
        wheelY += y
        val nx = wheelX.toInt()
        val ny = wheelY.toInt()
        wheelX -= nx
        wheelY -= ny
        if (nx != 0 || ny != 0) session.wheel(nx, ny)
    }

    private fun buttons(event: MotionEvent): Int {
        val state = event.buttonState
        var mask = 0
        if (state and MotionEvent.BUTTON_PRIMARY != 0) mask = mask or 1
        if (state and MotionEvent.BUTTON_TERTIARY != 0) mask = mask or 2
        if (state and MotionEvent.BUTTON_SECONDARY != 0) mask = mask or 4
        if (state and MotionEvent.BUTTON_BACK != 0) mask = mask or 0x80
        if (state and MotionEvent.BUTTON_FORWARD != 0) mask = mask or 0x100
        // A touchscreen that pretends to be a mouse has no buttons
        if (state == 0 && (event.actionMasked == MotionEvent.ACTION_DOWN ||
                           event.actionMasked == MotionEvent.ACTION_MOVE)) mask = 1
        if (mask and 0x84 != 0) realButton = event.eventTime
        return mask
    }

    /*
     * Android turns the right button, and those on the side, into "back". Most phones also say
     * which button it was, just a bit later, and then there is nothing to do here. A few only
     * have "back", and for those it has to be the right button.
     */
    private var realButton = 0L
    private var guessed = false
    private var guess: Runnable? = null

    fun mouseBack(event: KeyEvent) {
        when (event.action) {
            KeyEvent.ACTION_DOWN -> if (event.repeatCount == 0) {
                val g = Runnable {
                    guess = null
                    if (abs(realButton - event.eventTime) > 100) {
                        guessed = true
                        press(Button.RIGHT)
                    }
                }
                guess = g
                postDelayed(g, 40)
            }
            KeyEvent.ACTION_UP -> {
                guess?.let {
                    removeCallbacks(it)
                    it.run()
                }
                if (guessed) release(Button.RIGHT)
                guessed = false
            }
        }
    }

    // Captured, for programs that want to turn a camera and not to point at something

    fun capture(on: Boolean) {
        if (on) {
            requestFocus()
            requestPointerCapture()
        } else {
            releasePointerCapture()
        }
    }

    override fun onPointerCaptureChange(hasCapture: Boolean) {
        super.onPointerCaptureChange(hasCapture)
        captureChanged(hasCapture)
        update()
    }

    override fun onCapturedPointerEvent(event: MotionEvent): Boolean {
        if (event.isFromSource(InputDevice.SOURCE_TOUCHPAD)) return fingers(event)
        var dx = 0f
        var dy = 0f
        for (i in 0 until event.historySize) {
            dx += event.getHistoricalX(i)
            dy += event.getHistoricalY(i)
        }
        dx += event.x
        dy += event.y
        if (dx != 0f || dy != 0f) moveBy(dx * Settings.pointerSpeed, dy * Settings.pointerSpeed)
        session.setButtons(buttons(event).let {
            if (event.buttonState == 0) 0 else it
        })
        if (event.actionMasked == MotionEvent.ACTION_SCROLL)
            turn(event.getAxisValue(MotionEvent.AXIS_HSCROLL),
                 -event.getAxisValue(MotionEvent.AXIS_VSCROLL))
        return true
    }

    // The pointer of a mouse is drawn by Android, which is faster than we could be

    private var shape: Bitmap? = null
    private var hotX = 0
    private var hotY = 0
    private var icon: PointerIcon? = null
    private var iconScale = 0f

    private fun setCursor(bitmap: Bitmap?, x: Int, y: Int) {
        shape = bitmap
        hotX = x
        hotY = y
        icon = null
        pointerIcon = makeIcon()
    }

    private fun makeIcon(): PointerIcon {
        val s = shape ?: return PointerIcon.getSystemIcon(context, PointerIcon.TYPE_CROSSHAIR)
        val scale = min(max(viewport.scale, 0.6f * density), 128f / max(s.width, s.height))
        icon?.let { if (iconScale == scale) return it }
        val w = max(1, (s.width * scale).roundToInt())
        val h = max(1, (s.height * scale).roundToInt())
        iconScale = scale
        return PointerIcon.create(Bitmap.createScaledBitmap(s, w, h, true),
                                  min(hotX * scale, w - 1f), min(hotY * scale, h - 1f))
            .also { icon = it }
    }

    override fun onResolvePointerIcon(event: MotionEvent, pointerIndex: Int): PointerIcon =
        makeIcon()

    // Keyboards

    override fun onCheckIsTextEditor() = true

    override fun onCreateInputConnection(attributes: EditorInfo): InputConnection {
        attributes.inputType = InputType.TYPE_CLASS_TEXT or
            InputType.TYPE_TEXT_FLAG_MULTI_LINE or
            if (Settings.suggestions) InputType.TYPE_TEXT_FLAG_AUTO_CORRECT
            else InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS or
                InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
        attributes.imeOptions = EditorInfo.IME_ACTION_NONE or
            EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_NO_FULLSCREEN or
            EditorInfo.IME_FLAG_NO_ENTER_ACTION
        return TextInput(this, session)
    }

    /**
     * Android leaves out what is above us where it thinks that nothing is drawn. It goes by where
     * the views were laid out, so the button would disappear after moving it.
     */
    override fun gatherTransparentRegion(region: Region?): Boolean {
        region?.setEmpty()
        return false
    }

    fun keyboard(show: Boolean) {
        val manager = context.getSystemService(InputMethodManager::class.java)
        if (show) {
            requestFocus()
            manager.restartInput(this)
            manager.showSoftInput(this, 0)
        } else {
            manager.hideSoftInputFromWindow(windowToken, 0)
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean =
        (keyCode != KeyEvent.KEYCODE_BACK && session.hardwareKey(event)) ||
            super.onKeyDown(keyCode, event)

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean =
        (keyCode != KeyEvent.KEYCODE_BACK && session.hardwareKey(event)) ||
            super.onKeyUp(keyCode, event)

    override fun onKeyMultiple(keyCode: Int, repeatCount: Int, event: KeyEvent): Boolean {
        @Suppress("DEPRECATION")
        event.characters?.let { session.type(it) }
        return true
    }
}
