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
import android.graphics.Canvas
import android.graphics.Paint
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.animation.DecelerateInterpolator
import android.widget.FrameLayout
import io.github.cnmoro.lionremote.R
import io.github.cnmoro.lionremote.core.Settings
import kotlin.math.hypot

/**
 * Opens the menu. Left alone, it hides halfway behind the edge of the screen and gets out of
 * sight. It can be dragged to any place along both sides.
 */
@SuppressLint("ViewConstructor")
class FloatingButton(context: Context, private val open: () -> Unit) : View(context) {
    private val density = resources.displayMetrics.density
    private val big = (56 * density).toInt()
    private val face = context.getDrawable(R.drawable.ic_lion)!!
    private val back = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xF0F0A238.toInt()
        setShadowLayer(5 * density, 0f, 1.5f * density, 0x80000000.toInt())
    }
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0x66FFFFFF
        style = Paint.Style.STROKE
        strokeWidth = 1.2f * density
    }

    /** What is under the keyboard at the bottom */
    var covered = 0
        set(value) {
            field = value
            place(false)
        }

    private var dragging = false
    private var downX = 0f
    private var downY = 0f
    private var fromX = 0f
    private var fromY = 0f
    private val hide = Runnable { place(true) }

    init {
        contentDescription = context.getString(R.string.menu)
        layoutParams = FrameLayout.LayoutParams(big, big)
        isClickable = true
        elevation = 8 * density
        outlineProvider = null
    }

    override fun onDraw(canvas: Canvas) {
        val c = width / 2f
        val r = 21 * density
        canvas.drawCircle(c, c, r, back)
        canvas.drawCircle(c, c, r, ring)
        val half = (30 * density).toInt()
        face.setBounds(c.toInt() - half, c.toInt() - half, c.toInt() + half, c.toInt() + half)
        face.draw(canvas)
    }

    fun place(hidden: Boolean, animated: Boolean = true) {
        val space = parent as? View ?: return
        if (space.width == 0 || dragging) return
        removeCallbacks(hide)
        val right = Settings.buttonRight
        // Shown it is a bit away from the edge, and hidden less than half of it is there
        val away = if (hidden) -0.5f * big else 2 * density
        val tx = if (right) space.width - big - away else away
        val ty = (Settings.buttonY * (space.height - big))
            .coerceIn(0f, maxOf(0f, space.height - big - covered.toFloat()))
        val to = if (hidden) 0.45f else 1f
        animate().cancel()
        if (animated) {
            animate().x(tx).y(ty).alpha(to).setDuration(220)
                .setInterpolator(DecelerateInterpolator()).start()
        } else {
            x = tx
            y = ty
            alpha = to
        }
        if (!hidden) postDelayed(hide, 2600)
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean {
        val space = parent as View
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                removeCallbacks(hide)
                animate().cancel()
                alpha = 1f
                downX = event.rawX
                downY = event.rawY
                fromX = x
                fromY = y
                dragging = false
            }
            MotionEvent.ACTION_MOVE -> {
                if (!dragging && hypot(event.rawX - downX, event.rawY - downY) > 10 * density) {
                    dragging = true
                    performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
                }
                if (dragging) {
                    x = (fromX + event.rawX - downX).coerceIn(0f, space.width - big.toFloat())
                    y = (fromY + event.rawY - downY).coerceIn(0f, space.height - big.toFloat())
                }
            }
            MotionEvent.ACTION_UP -> {
                if (dragging) {
                    Settings.buttonRight = x + big / 2 > space.width / 2
                    Settings.buttonY = (y / (space.height - big)).coerceIn(0f, 1f)
                    dragging = false
                } else {
                    performClick()
                }
                place(false)
            }
            MotionEvent.ACTION_CANCEL -> {
                dragging = false
                place(false)
            }
        }
        return true
    }

    override fun performClick(): Boolean {
        super.performClick()
        open()
        return true
    }
}
