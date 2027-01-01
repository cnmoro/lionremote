/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.core

/** A server, written like for the viewer: host, host:display, host:port or host::port. */
data class Address(val host: String, val port: Int) {
    override fun toString(): String {
        val h = if (host.contains(':')) "[$host]" else host
        return if (port == BASE_PORT) h else "$h:$port"
    }

    companion object {
        const val BASE_PORT = 5900

        /** Returns null if that can't be a server. */
        fun parse(input: String): Address? {
            val text = input.trim().removePrefix("vnc://").trimEnd('/')
            val host: String
            val rest: String
            if (text.startsWith("[")) {
                val end = text.indexOf(']')
                if (end < 0) return null
                host = text.substring(1, end)
                rest = text.substring(end + 1)
            } else {
                // More than one colon, not counting "::", is an IPv6 address
                val first = text.indexOf(':')
                val last = text.lastIndexOf(':')
                val double = last == first + 1
                if (first == 0 && !text.startsWith("::")) return null
                if (first <= 0 || (first != last && !double)) {
                    host = text
                    rest = ""
                } else {
                    host = text.substring(0, first)
                    rest = text.substring(first)
                }
            }
            if (host.isBlank() || host.any { it.isWhitespace() || it == '/' }) return null
            if (rest.isEmpty()) return Address(host, BASE_PORT)
            if (!rest.startsWith(":")) return null
            val exact = rest.startsWith("::")
            val number = rest.trimStart(':').toIntOrNull() ?: return null
            val port = if (!exact && number < 100) BASE_PORT + number else number
            return if (port in 1..65535) Address(host, port) else null
        }
    }
}
