/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote

import io.github.cnmoro.lionremote.core.TouchMode
import io.github.cnmoro.lionremote.session.Button
import io.github.cnmoro.lionremote.session.Finger
import io.github.cnmoro.lionremote.session.GestureOptions
import io.github.cnmoro.lionremote.session.GestureOutput
import io.github.cnmoro.lionremote.session.Gestures
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class GesturesTest : GestureOutput, GestureOptions {
    override var touchMode = TouchMode.TOUCHPAD
    override val pointerSpeed = 1f
    override val scrollSpeed = 1f
    override var naturalScroll = true
    override var swipeScrolls = false

    private val log = mutableListOf<String>()
    private var moved = 0f
    private var panned = 0f
    private var zoomed = 1f
    private var wheelY = 0

    override fun moveBy(dx: Float, dy: Float) {
        moved += dx
        if (log.lastOrNull() != "glide") log += "glide"
    }
    override fun moveTo(x: Float, y: Float) { log += "to ${x.toInt()},${y.toInt()}" }
    override fun press(button: Button) { log += "+$button" }
    override fun release(button: Button) { log += "-$button" }
    override fun wheel(x: Int, y: Int) {
        wheelY += y
        if (log.lastOrNull() != "wheel") log += "wheel"
    }
    override fun pan(dx: Float, dy: Float) { panned += dx }
    override fun zoom(factor: Float, x: Float, y: Float) { zoomed *= factor }
    override fun buzz() { log += "buzz" }

    private class Timer(val at: Long, val action: () -> Unit)
    private val timers = mutableListOf<Timer>()
    private var now = 1000L
    private val gestures = Gestures(this, this, { ms, action ->
        val t = Timer(now + ms, action)
        timers += t
        return@Gestures { timers.remove(t) }
    }, 1f)
    private val fingers = sortedMapOf<Int, Finger>()

    private fun pass(ms: Long) {
        val end = now + ms
        while (true) {
            val next = timers.filter { it.at <= end }.minByOrNull { it.at } ?: break
            timers.remove(next)
            now = next.at
            next.action()
        }
        now = end
    }
    private fun down(id: Int, x: Float, y: Float) {
        fingers[id] = Finger(id, x, y)
        gestures.down(fingers.values.toList(), now)
    }
    private fun up(id: Int) {
        fingers.remove(id)
        gestures.up(fingers.values.toList(), now)
    }
    /** Every finger by the same distance, in ten steps */
    private fun move(dx: Float, dy: Float, ms: Long = 80) = repeat(10) {
        pass(ms / 10)
        for ((id, f) in fingers.toMap()) fingers[id] = Finger(id, f.x + dx / 10, f.y + dy / 10)
        gestures.move(fingers.values.toList(), now)
    }
    private fun tap(x: Float = 100f, y: Float = 100f) {
        down(0, x, y)
        pass(50)
        up(0)
    }
    private fun expect(vararg what: String) {
        assertEquals(what.toList(), log.toList())
        log.clear()
    }

    @Test fun tapClicksAtOnce() {
        tap()
        expect("+LEFT", "-LEFT")
        pass(1000)
        expect()
    }

    @Test fun twoTapsAreADoubleClick() {
        tap(); pass(80); tap(105f, 98f)
        expect("+LEFT", "-LEFT", "+LEFT", "-LEFT")
    }

    @Test fun aShakyTapIsStillATap() {
        down(0, 100f, 100f); move(2f, 2f); up(0)
        expect("+LEFT", "-LEFT")
    }

    @Test fun movingOnlyMoves() {
        down(0, 100f, 100f); move(60f, 0f); up(0)
        expect("glide")
        assertTrue(moved > 30)
    }

    @Test fun fastMovesGoFarther() {
        down(0, 0f, 0f); move(100f, 0f, 2000); up(0)
        val slow = moved
        moved = 0f
        pass(1000)
        down(0, 0f, 0f); move(100f, 0f, 50); up(0)
        assertTrue("$slow $moved", moved > slow * 1.8)
    }

    @Test fun holdingIsARightClick() {
        down(0, 100f, 100f); pass(600)
        expect("buzz")
        up(0)
        expect("+RIGHT", "-RIGHT")
    }

    @Test fun holdingAndMovingDrags() {
        down(0, 100f, 100f); pass(600); move(50f, 0f); up(0)
        expect("buzz", "+LEFT", "glide", "-LEFT")
    }

    @Test fun tappingAndMovingDrags() {
        tap(); log.clear()
        pass(100)
        down(0, 100f, 100f); move(50f, 0f)
        // First away from the click, or the two would be a double click
        expect("glide", "+LEFT", "glide")
        pass(1000); up(0)
        expect("-LEFT")
    }

    @Test fun aSecondFingerContinuesADrag() {
        down(0, 100f, 100f); pass(600); move(50f, 0f)
        down(1, 50f, 300f); up(0)
        log.clear()
        move(50f, 0f)
        expect("glide")
        up(1)
        expect("-LEFT")
    }

    @Test fun twoAndThreeFingers() {
        down(0, 100f, 100f); pass(20); down(1, 200f, 100f); pass(60); up(0); pass(10); up(1)
        expect("+RIGHT", "-RIGHT")
        pass(500)
        down(0, 100f, 100f); down(1, 200f, 100f); down(2, 300f, 100f); pass(60)
        up(1); up(2); up(0)
        expect("+MIDDLE", "-MIDDLE")
    }

    @Test fun twoFingersScroll() {
        down(0, 100f, 300f); down(1, 200f, 300f); move(0f, -115f, 1000); pass(100); up(0); up(1)
        // The page goes up with the fingers, so this is down
        expect("wheel")
        assertEquals(5, wheelY)
        assertEquals(1f, zoomed)
        naturalScroll = false
        wheelY = 0
        pass(1000)
        down(0, 100f, 300f); down(1, 200f, 300f); move(0f, -115f, 1000); pass(100); up(0); up(1)
        assertEquals(-5, wheelY)
    }

    @Test fun throwingKeepsScrolling() {
        down(0, 100f, 500f); down(1, 200f, 500f); move(0f, -200f, 80); up(0); up(1)
        val before = wheelY
        pass(3000)
        assertTrue("$before $wheelY", wheelY > before + 5)
        assertTrue(timers.isEmpty())
        // Touching stops it
        down(0, 100f, 500f); down(1, 200f, 500f); move(0f, -200f, 80); up(0); up(1)
        pass(50)
        down(0, 100f, 100f)
        val stopped = wheelY
        pass(300)
        assertEquals(stopped, wheelY)
    }

    @Test fun pinchingZooms() {
        down(0, 100f, 300f); down(1, 200f, 300f)
        repeat(10) {
            pass(10)
            fingers[0] = Finger(0, 100f - it * 5, 300f)
            fingers[1] = Finger(1, 200f + it * 5, 300f)
            gestures.move(fingers.values.toList(), now)
        }
        up(0); up(1)
        expect()
        assertTrue("$zoomed", zoomed > 1.4f)
    }

    @Test fun threeFingersPan() {
        down(0, 100f, 100f); down(1, 200f, 100f); down(2, 300f, 100f); move(100f, 0f)
        up(0); up(1); up(2)
        expect()
        assertTrue(panned > 50)
    }

    @Test fun directTapsGoWhereTheFingerIs() {
        touchMode = TouchMode.DIRECT
        tap(50f, 60f)
        expect("to 50,60", "+LEFT", "-LEFT")
        pass(100)
        // Close enough to be meant as the same place
        tap(58f, 66f)
        expect("to 50,60", "+LEFT", "-LEFT")
        pass(100)
        tap(200f, 66f)
        expect("to 200,66", "+LEFT", "-LEFT")
    }

    @Test fun directDragBeginsAtTheFirstPlace() {
        touchMode = TouchMode.DIRECT
        down(0, 100f, 100f); move(100f, 0f); up(0)
        assertEquals(listOf("to 100,100", "+LEFT"), log.take(2))
        assertEquals(listOf("to 200,100", "-LEFT"), log.takeLast(2))
    }

    @Test fun directHoldIsARightClick() {
        touchMode = TouchMode.DIRECT
        down(0, 100f, 100f); pass(600); up(0)
        expect("buzz", "to 100,100", "+RIGHT", "-RIGHT")
    }

    @Test fun directSwipeCanScroll() {
        touchMode = TouchMode.DIRECT
        swipeScrolls = true
        down(0, 100f, 500f); move(0f, -115f, 1000); pass(100); up(0)
        expect("to 100,500", "wheel")
        assertEquals(5, wheelY)
    }

    @Test fun cancelLetsGo() {
        down(0, 100f, 100f); pass(600); move(50f, 0f)
        log.clear()
        gestures.cancel()
        expect("-LEFT")
    }
}
