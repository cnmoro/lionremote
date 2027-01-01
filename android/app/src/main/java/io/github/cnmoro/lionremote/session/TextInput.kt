/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.ExtractedText
import android.view.inputmethod.ExtractedTextRequest

/** What the text of a keyboard becomes */
interface TextOutput {
    fun type(text: String)
    fun backspace(count: Int)
    fun delete(count: Int)
    fun hardwareKey(event: KeyEvent): Boolean
}

/**
 * Keyboards change words until they are finished. Here every change is typed at once, and what
 * was wrong is deleted again.
 */
class Composer(private val out: TextOutput) {
    private var composing = ""

    fun compose(text: String) {
        change(text)
        composing = text
    }

    fun commit(text: String) {
        change(text)
        composing = ""
    }

    fun finish() {
        composing = ""
    }

    private fun change(text: String) {
        var same = composing.commonPrefixWith(text).length
        // Not in the middle of a character
        if (same > 0 && composing[same - 1].isHighSurrogate()) same--
        val wrong = composing.substring(same)
        val count = wrong.codePointCount(0, wrong.length)
        if (count > 0) out.backspace(count)
        if (same < text.length) out.type(text.substring(same))
    }
}

class TextInput(view: View, private val out: TextOutput) : BaseInputConnection(view, false) {
    private val composer = Composer(out)

    override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
        composer.commit(text.toString())
        return true
    }

    override fun setComposingText(text: CharSequence, newCursorPosition: Int): Boolean {
        composer.compose(text.toString())
        return true
    }

    override fun finishComposingText(): Boolean {
        composer.finish()
        return true
    }

    // There is no text that it could know about
    override fun setComposingRegion(start: Int, end: Int) = true
    override fun getTextBeforeCursor(length: Int, flags: Int): CharSequence = ""
    override fun getTextAfterCursor(length: Int, flags: Int): CharSequence = ""
    override fun getSelectedText(flags: Int): CharSequence? = null
    override fun getExtractedText(request: ExtractedTextRequest?, flags: Int): ExtractedText? = null

    override fun deleteSurroundingText(before: Int, after: Int): Boolean {
        composer.finish()
        if (before > 0) out.backspace(before)
        if (after > 0) out.delete(after)
        return true
    }

    override fun deleteSurroundingTextInCodePoints(before: Int, after: Int) =
        deleteSurroundingText(before, after)

    override fun performEditorAction(action: Int): Boolean {
        composer.finish()
        out.type("\n")
        return true
    }

    override fun sendKeyEvent(event: KeyEvent): Boolean {
        composer.finish()
        // Some keyboards put whole texts into one event
        @Suppress("DEPRECATION")
        if (event.action == KeyEvent.ACTION_MULTIPLE) {
            event.characters?.let { out.type(it) }
            return true
        }
        return out.hardwareKey(event)
    }
}
