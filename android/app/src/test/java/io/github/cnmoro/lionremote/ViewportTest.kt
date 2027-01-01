/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote

import io.github.cnmoro.lionremote.core.Address
import io.github.cnmoro.lionremote.core.ResizeMode
import io.github.cnmoro.lionremote.session.Composer
import io.github.cnmoro.lionremote.session.DesktopSize
import io.github.cnmoro.lionremote.session.TextOutput
import io.github.cnmoro.lionremote.session.Viewport
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ViewportTest {
    private val v = Viewport().apply {
        setSize(1000, 2000)
        setDesktop(2000, 1000)
    }

    @Test fun fitsInTheMiddle() {
        assertEquals(0.5f, v.scale)
        assertEquals(0f, v.x)
        assertEquals(750f, v.y)
        assertEquals(1000f, v.toDesktopX(500f))
    }

    @Test fun zoomKeepsThePlaceUnderTheFingers() {
        v.zoomBy(3f, 300f, 900f)
        val x = v.toDesktopX(300f)
        v.zoomBy(1.5f, 300f, 900f)
        assertEquals(x, v.toDesktopX(300f), 0.5f)
        v.zoomBy(0.01f, 0f, 0f)
        assertEquals(1f, v.zoom)
        assertEquals(750f, v.y)
    }

    @Test fun neverShowsWhatIsBesideTheDesktop() {
        v.zoomBy(8f, 500f, 1000f)
        v.pan(99999f, 99999f)
        assertEquals(0f, v.x)
        assertEquals(0f, v.y)
        v.pan(-99999f, 0f)
        assertEquals(1000f, v.toScreenX(2000f), 0.1f)
    }

    @Test fun theKeyboardHidesNothing() {
        v.setDesktop(1000, 2000)
        v.cover(900)
        v.reveal(500f, 1990f)
        assertEquals(1f, v.scale)
        assertTrue(v.toScreenY(1990f) < 1100f)
        assertEquals(1100f, v.toScreenY(2000f), 0.1f)
        v.cover(0)
        assertEquals(0f, v.y)
    }

    @Test fun sizes() {
        assertNull(DesktopSize.choose(ResizeMode.KEEP, 1080, 2400, 2.6f))
        assertEquals(Pair(720, 1600), DesktopSize.choose(ResizeMode.COMFORTABLE, 1080, 2400, 2.6f))
        assertEquals(Pair(1600, 720), DesktopSize.choose(ResizeMode.COMFORTABLE, 2400, 1080, 2.6f))
        assertEquals(Pair(1080, 2400), DesktopSize.choose(ResizeMode.NATIVE, 1081, 2400, 2.6f))
        // A tablet
        val (w, h) = DesktopSize.choose(ResizeMode.COMFORTABLE, 2560, 1600, 2f)!!
        assertEquals(1080, h)
        assertEquals(1728, w)
    }

    @Test fun addresses() {
        fun p(text: String) = Address.parse(text)?.let { it.host + " " + it.port }
        assertEquals("a 5900", p(" a "))
        assertEquals("a 5905", p("a:5"))
        assertEquals("a 5905", p("a:5905"))
        assertEquals("a 5", p("a::5"))
        assertEquals("10.0.0.1 7000", p("vnc://10.0.0.1:7000/"))
        assertEquals("::1 5900", p("::1"))
        assertEquals("fe80::1 5901", p("[fe80::1]:1"))
        for (bad in listOf("", "a b", "a:x", "a:99999", "[::1", "a:"))
            assertNull(bad, p(bad))
        assertEquals("[::1]:5901", Address("::1", 5901).toString())
    }

    @Test fun composing() {
        var text = ""
        val c = Composer(object : TextOutput {
            override fun type(text_: String) { text += text_ }
            override fun backspace(count: Int) = repeat(count) {
                text = text.substring(0, text.offsetByCodePoints(text.length, -1))
            }
            override fun delete(count: Int) {}
            override fun hardwareKey(event: android.view.KeyEvent) = false
        })
        c.compose("v"); c.compose("vo"); c.compose("voce"); c.commit("você ")
        assertEquals("você ", text)
        c.compose("\uD83D\uDE00"); c.compose("\uD83D\uDE01")
        assertEquals("você \uD83D\uDE01", text)
        c.finish()
        c.commit("x")
        assertEquals("você \uD83D\uDE01x", text)
    }
}
