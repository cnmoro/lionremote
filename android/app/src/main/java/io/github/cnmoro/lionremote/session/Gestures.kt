/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import io.github.cnmoro.lionremote.core.TouchMode
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow

/** One finger, in pixels of the screen */
class Finger(val id: Int, val x: Float, val y: Float)

enum class Button(val mask: Int) { LEFT(1), MIDDLE(2), RIGHT(4) }

/** What the gestures do */
interface GestureOutput {
    /** Moves the pointer by a distance on the screen */
    fun moveBy(dx: Float, dy: Float)
    /** Moves the pointer to a place on the screen */
    fun moveTo(x: Float, y: Float)
    fun press(button: Button)
    fun release(button: Button)
    /** Turns the wheel. Positive is towards the end of a document. */
    fun wheel(x: Int, y: Int)
    fun pan(dx: Float, dy: Float)
    fun zoom(factor: Float, x: Float, y: Float)
    /** Tells the finger that holding it down had an effect */
    fun buzz()
}

interface GestureOptions {
    val touchMode: TouchMode
    val pointerSpeed: Float
    val scrollSpeed: Float
    val naturalScroll: Boolean
    val swipeScrolls: Boolean
}

/** Runs something later, and returns what cancels it */
fun interface Scheduler {
    fun after(ms: Long, action: () -> Unit): () -> Unit
}

/**
 * Makes a mouse out of fingers.
 *
 * As a touchpad: one finger moves the pointer from where it is, and a tap clicks there. Tapping
 * and then moving, or holding and then moving, drags. Holding without moving is a right click.
 *
 * Direct: a tap clicks on what is under the finger, moving drags it (or scrolls), and holding is
 * a right click, or drags if the finger then moves.
 *
 * In both, a tap with two fingers is a right click and one with three a middle click. Two fingers
 * scroll, or zoom when pinching. Three move the view around.
 */
class Gestures(private val out: GestureOutput, private val options: GestureOptions,
               private val scheduler: Scheduler, private val density: Float) {

    private enum class State {
        IDLE,
        /** One finger that hasn't moved */
        TOUCHED,
        /** ... for long enough to mean something */
        HELD,
        MOVING, DRAGGING, SCROLLING_ONE,
        /** Several fingers that haven't moved */
        SEVERAL,
        SCROLLING, PINCHING, PANNING,
        /** Nothing more until all fingers are gone */
        DONE
    }

    private var state = State.IDLE
    private var fingers = emptyList<Finger>()
    private var startX = 0f
    private var startY = 0f
    private var startTime = 0L
    private var most = 0
    private var startSpan = 0f
    private var lastSpan = 0f
    private var centerX = 0f
    private var centerY = 0f
    private var lastTime = 0L

    private var tapTime = 0L
    private var tapX = 0f
    private var tapY = 0f
    private var afterTap = false

    private var wheelX = 0f
    private var wheelY = 0f
    private var speedX = 0f
    private var speedY = 0f

    private var cancelHold: (() -> Unit)? = null
    private var cancelFling: (() -> Unit)? = null

    private val direct get() = options.touchMode == TouchMode.DIRECT
    private val slop = 9 * density
    // A touchpad can begin sooner, as nothing is lost if it was a tap after all
    private val moveSlop get() = (if (direct) 9 else 4) * density

    val busy get() = state != State.IDLE

    fun down(now: List<Finger>, time: Long) {
        // Touching stops a fling, and does nothing else
        val stopped = cancelFling != null
        stopFling()
        fingers = now
        measure()
        if (now.size == 1) {
            startX = now[0].x
            startY = now[0].y
            startTime = time
            lastTime = time
            most = 1
            state = if (stopped && direct) State.DONE else State.TOUCHED
            afterTap = time - tapTime < DOUBLE_TAP_MS &&
                       (!direct || hypot(startX - tapX, startY - tapY) < 28 * density)
            if (state == State.TOUCHED)
                cancelHold = scheduler.after(HOLD_MS) { held() }
            return
        }
        most = max(most, now.size)
        when (state) {
            State.TOUCHED, State.SEVERAL -> {
                stopHold()
                state = State.SEVERAL
                startX = centerX
                startY = centerY
                startSpan = lastSpan
            }
            State.SCROLLING, State.PINCHING ->
                if (now.size >= 3) state = State.PANNING
            State.MOVING, State.SCROLLING_ONE -> {
                // Fingers rarely land together
                state = State.SEVERAL
                startX = centerX
                startY = centerY
                startSpan = lastSpan
                most = max(most, now.size)
                startTime = time - TAP_MS
            }
            else -> {}
        }
    }

    fun move(now: List<Finger>, time: Long) {
        val before = fingers
        val oldX = centerX
        val oldY = centerY
        val oldSpan = lastSpan
        fingers = now
        measure()
        val dt = max(1L, time - lastTime)
        lastTime = time

        when (state) {
            State.TOUCHED -> {
                if (hypot(centerX - startX, centerY - startY) < moveSlop) return
                stopHold()
                if (direct) {
                    if (options.swipeScrolls) {
                        state = State.SCROLLING_ONE
                        out.moveTo(startX, startY)
                        beginScroll()
                        scroll(centerX - startX, centerY - startY, dt)
                    } else {
                        beginDrag()
                    }
                } else if (afterTap) {
                    // The click is over already, which is what makes it quick. Pressing in the
                    // same place now would be a double click, so the pointer moves a bit first.
                    glide(centerX - startX, centerY - startY, dt)
                    beginDrag()
                } else {
                    state = State.MOVING
                    glide(centerX - startX, centerY - startY, dt)
                }
            }
            State.HELD -> {
                if (hypot(centerX - startX, centerY - startY) < moveSlop) return
                beginDrag()
                if (!direct) glide(centerX - startX, centerY - startY, dt)
            }
            State.MOVING -> glide(centerX - oldX, centerY - oldY, dt)
            State.DRAGGING -> drag(before, dt)
            State.SCROLLING_ONE -> scroll(centerX - oldX, centerY - oldY, dt)
            State.SEVERAL -> decide(dt)
            State.SCROLLING -> scroll(centerX - oldX, centerY - oldY, dt)
            State.PINCHING -> {
                out.pan(centerX - oldX, centerY - oldY)
                if (oldSpan > 0 && lastSpan > 0)
                    out.zoom(lastSpan / oldSpan, centerX, centerY)
            }
            State.PANNING -> out.pan(centerX - oldX, centerY - oldY)
            State.IDLE, State.DONE -> {}
        }
    }

    /** now is what is left on the screen */
    fun up(now: List<Finger>, time: Long) {
        if (now.isNotEmpty()) {
            fingers = now
            measure()
            // Lifting one finger of several shouldn't make the rest do something new
            when (state) {
                State.SCROLLING, State.PINCHING, State.PANNING -> {
                    if (state == State.SCROLLING) fling()
                    state = State.DONE
                }
                else -> {}
            }
            return
        }

        stopHold()
        val quick = time - startTime < TAP_MS
        when (state) {
            State.TOUCHED -> tap(time)
            State.HELD -> {
                if (direct) out.moveTo(startX, startY)
                click(Button.RIGHT)
            }
            State.DRAGGING -> out.release(Button.LEFT)
            State.SEVERAL -> if (quick) {
                if (direct) out.moveTo(startX, startY)
                click(if (most == 2) Button.RIGHT else Button.MIDDLE)
            }
            State.SCROLLING, State.SCROLLING_ONE ->
                // A finger that rested before it left wasn't throwing anything
                if (time - lastTime < 40) fling()
            else -> {}
        }
        finish()
    }

    fun cancel() {
        stopHold()
        stopFling()
        if (state == State.DRAGGING) out.release(Button.LEFT)
        finish()
    }

    private fun finish() {
        state = State.IDLE
        fingers = emptyList()
    }

    private fun stopHold() {
        cancelHold?.invoke()
        cancelHold = null
    }

    private fun held() {
        cancelHold = null
        if (state != State.TOUCHED) return
        state = State.HELD
        out.buzz()
    }

    private fun tap(time: Long) {
        if (direct) {
            // The second tap of a double tap never hits exactly the same place
            if (!afterTap) {
                tapX = startX
                tapY = startY
            }
            out.moveTo(tapX, tapY)
        }
        click(Button.LEFT)
        tapTime = time
    }

    private fun click(button: Button) {
        out.press(button)
        out.release(button)
    }

    private fun beginDrag() {
        state = State.DRAGGING
        if (direct) out.moveTo(startX, startY)
        out.press(Button.LEFT)
        if (direct) out.moveTo(centerX, centerY)
    }

    /** With a second finger you can go on when the first has reached the edge */
    private fun drag(before: List<Finger>, dt: Long) {
        if (direct) {
            out.moveTo(fingers[0].x, fingers[0].y)
            return
        }
        var dx = 0f
        var dy = 0f
        for (f in fingers) {
            val old = before.firstOrNull { it.id == f.id } ?: continue
            if (hypot(f.x - old.x, f.y - old.y) > hypot(dx, dy)) {
                dx = f.x - old.x
                dy = f.y - old.y
            }
        }
        glide(dx, dy, dt)
    }

    /** Slow movements are precise, and fast ones get you across the screen */
    private fun glide(dx: Float, dy: Float, dt: Long) {
        val speed = hypot(dx, dy) / density / dt          // dp per ms
        val gain = (0.75f + 1.5f * min(1f, speed / 1.6f).pow(1.2f)) * options.pointerSpeed
        out.moveBy(dx * gain, dy * gain)
    }

    private fun measure() {
        val n = fingers.size
        if (n == 0) return
        centerX = fingers.sumOf { it.x.toDouble() }.toFloat() / n
        centerY = fingers.sumOf { it.y.toDouble() }.toFloat() / n
        lastSpan = fingers.sumOf { hypot(it.x - centerX, it.y - centerY).toDouble() }.toFloat() / n * 2
    }

    private fun decide(dt: Long) {
        val moved = hypot(centerX - startX, centerY - startY)
        val spread = abs(lastSpan - startSpan)
        if (fingers.size >= 3) {
            if (moved > slop) state = State.PANNING
            return
        }
        if (max(moved, spread) < slop) return
        if (spread > moved * 1.2f) {
            state = State.PINCHING
        } else {
            state = State.SCROLLING
            if (direct) out.moveTo(startX, startY)
            beginScroll()
            scroll(centerX - startX, centerY - startY, dt)
        }
    }

    private fun beginScroll() {
        wheelX = 0f
        wheelY = 0f
        speedX = 0f
        speedY = 0f
    }

    private fun scroll(dx: Float, dy: Float, dt: Long) {
        // The newest counts the most, but one event alone is too random
        val keep = 0.6f.pow(dt / 8f)
        speedX = speedX * keep + dx / dt * (1 - keep)
        speedY = speedY * keep + dy / dt * (1 - keep)
        turn(dx, dy)
    }

    private fun turn(dx: Float, dy: Float) {
        val step = STEP_DP * density / options.scrollSpeed
        val sign = if (options.naturalScroll) -1 else 1
        wheelX += dx * sign / step
        wheelY += dy * sign / step
        // Nobody scrolls in both directions, it is just hard to be straight
        if (abs(speedY) > abs(speedX) * 1.5f) wheelX = 0f
        else if (abs(speedX) > abs(speedY) * 1.5f) wheelY = 0f
        val nx = wheelX.toInt()
        val ny = wheelY.toInt()
        if (nx != 0 || ny != 0) {
            wheelX -= nx
            wheelY -= ny
            out.wheel(nx, ny)
        }
    }

    private fun fling() {
        if (hypot(speedX, speedY) / density < 0.35f) return
        fun next() {
            cancelFling = scheduler.after(FLING_MS) {
                turn(speedX * FLING_MS, speedY * FLING_MS)
                speedX *= 0.945f
                speedY *= 0.945f
                if (hypot(speedX, speedY) / density > 0.06f) next() else cancelFling = null
            }
        }
        next()
    }

    private fun stopFling() {
        cancelFling?.invoke()
        cancelFling = null
    }

    companion object {
        const val TAP_MS = 280L
        const val DOUBLE_TAP_MS = 280L
        const val HOLD_MS = 420L
        const val FLING_MS = 16L
        /** How far the fingers go for one step of the wheel */
        const val STEP_DP = 22f
    }
}
