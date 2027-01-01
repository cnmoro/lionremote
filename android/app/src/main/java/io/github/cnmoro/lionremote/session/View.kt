/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import kotlin.math.max
import kotlin.math.min

/**
 * Where the desktop is on the screen: fitted to it, or larger and moved around. All sizes are in
 * pixels. Nothing here knows about Android, so that it can be tested.
 */
class Viewport {
    var width = 0
        private set
    var height = 0
        private set
    var desktopWidth = 0
        private set
    var desktopHeight = 0
        private set

    /** How much of the bottom is under the keyboard. It doesn't change the scale. */
    var covered = 0
        private set

    /** 1 is when everything just fits */
    var zoom = 1f
        private set
    var x = 0f
        private set
    var y = 0f
        private set

    private val fit: Float
        get() = if (desktopWidth == 0 || width == 0) 1f
                else min(width.toFloat() / desktopWidth, height.toFloat() / desktopHeight)
    val scale get() = fit * zoom
    val zoomed get() = zoom > 1.01f
    private val usable get() = max(1, height - covered)

    fun setSize(w: Int, h: Int) {
        width = w
        height = h
        clamp()
    }

    fun setDesktop(w: Int, h: Int) {
        desktopWidth = w
        desktopHeight = h
        clamp()
    }

    fun cover(pixels: Int) {
        covered = pixels
        clamp()
    }

    fun toDesktopX(screenX: Float) = (screenX - x) / scale
    fun toDesktopY(screenY: Float) = (screenY - y) / scale
    fun toScreenX(desktopX: Float) = x + desktopX * scale
    fun toScreenY(desktopY: Float) = y + desktopY * scale

    fun pan(dx: Float, dy: Float) {
        x += dx
        y += dy
        clamp()
    }

    /** Zooms, and keeps what is under that point of the screen there */
    fun zoomBy(factor: Float, aroundX: Float, aroundY: Float) {
        val dx = toDesktopX(aroundX)
        val dy = toDesktopY(aroundY)
        // At least as large as life, even for a very large desktop
        val most = max(5f, 3f / fit)
        zoom = (zoom * factor).coerceIn(1f, most)
        x = aroundX - dx * scale
        y = aroundY - dy * scale
        clamp()
    }

    fun resetZoom() {
        zoom = 1f
        clamp()
    }

    /** Moves as little as possible to have a point of the desktop well inside of the screen */
    fun reveal(desktopX: Float, desktopY: Float, margin: Float = 0.15f) {
        val sx = toScreenX(desktopX)
        val sy = toScreenY(desktopY)
        val mx = width * margin
        val my = usable * margin
        if (sx < mx) x += mx - sx else if (sx > width - mx) x -= sx - (width - mx)
        if (sy < my) y += my - sy else if (sy > usable - my) y -= sy - (usable - my)
        clamp()
    }

    private fun clamp() {
        x = clampAxis(x, desktopWidth * scale, width.toFloat())
        y = clampAxis(y, desktopHeight * scale, usable.toFloat())
    }

    private fun clampAxis(offset: Float, content: Float, space: Float) =
        if (content <= space) (space - content) / 2 else offset.coerceIn(space - content, 0f)
}

/** The size to ask the server for. A phone has a lot of pixels, but they are tiny. */
object DesktopSize {
    fun choose(mode: io.github.cnmoro.lionremote.core.ResizeMode, width: Int, height: Int,
               density: Float): Pair<Int, Int>? {
        val short = min(width, height)
        val target = when (mode) {
            io.github.cnmoro.lionremote.core.ResizeMode.KEEP -> return null
            io.github.cnmoro.lionremote.core.ResizeMode.NATIVE -> short.toFloat()
            io.github.cnmoro.lionremote.core.ResizeMode.COMFORTABLE -> max(720f, short / density * 1.35f)
            io.github.cnmoro.lionremote.core.ResizeMode.SPACIOUS -> max(1080f, short / density * 1.9f)
        }
        val factor = min(target / short, if (mode == io.github.cnmoro.lionremote.core.ResizeMode.SPACIOUS) 1.5f else 1f)
        // Video has to have even sizes
        return Pair((width * factor).toInt() and 1.inv(), (height * factor).toInt() and 1.inv())
    }
}
