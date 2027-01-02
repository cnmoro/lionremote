/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.core

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.AtomicFile
import android.util.Base64
import android.util.Log
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.setValue
import java.io.File
import java.security.KeyStore
import java.util.UUID
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import org.json.JSONArray
import org.json.JSONObject

/** What to do about the size of the remote desktop. */
enum class ResizeMode { KEEP, COMFORTABLE, SPACIOUS, NATIVE }

enum class Codec(val id: Int) { AUTO(-1), H264(0), HEVC(1), LCEVC(3) }

data class Connection(
    val id: String = UUID.randomUUID().toString(),
    val name: String = "",
    val address: String = "",
    val user: String = "",
    /** Encrypted, or empty if it isn't saved */
    val password: String = "",
    val resize: ResizeMode = ResizeMode.COMFORTABLE,
    val video: Boolean = true,
    val codec: Codec = Codec.AUTO,
    val udp: Boolean = true,
    val quality: Int = 8,
    val audio: Boolean = true,
    val clipboard: Boolean = true,
    val viewOnly: Boolean = false,
    val shared: Boolean = true,
    val hostKey: String = "",
    val lastUsed: Long = 0,
) {
    val title get() = name.ifBlank { address }

    fun toJson(): JSONObject = JSONObject()
        .put("id", id).put("name", name).put("address", address).put("user", user)
        .put("password", password).put("resize", resize.name).put("video", video)
        .put("codec", codec.name).put("udp", udp).put("quality", quality).put("audio", audio)
        .put("clipboard", clipboard).put("viewOnly", viewOnly).put("shared", shared)
        .put("hostKey", hostKey).put("lastUsed", lastUsed)

    companion object {
        private val none = Connection(id = "")

        fun fromJson(j: JSONObject) = Connection(
            id = j.getString("id"),
            name = j.optString("name"),
            address = j.optString("address"),
            user = j.optString("user"),
            password = j.optString("password"),
            resize = enumOr(j.optString("resize"), none.resize),
            video = j.optBoolean("video", none.video),
            codec = enumOr(j.optString("codec"), none.codec),
            udp = j.optBoolean("udp", none.udp),
            quality = j.optInt("quality", none.quality),
            audio = j.optBoolean("audio", none.audio),
            clipboard = j.optBoolean("clipboard", none.clipboard),
            viewOnly = j.optBoolean("viewOnly", none.viewOnly),
            shared = j.optBoolean("shared", none.shared),
            hostKey = j.optString("hostKey"),
            lastUsed = j.optLong("lastUsed"),
        )
    }
}

inline fun <reified T : Enum<T>> enumOr(name: String?, default: T): T =
    enumValues<T>().firstOrNull { it.name == name } ?: default

/** The saved connections, the one used last comes first. Only for the main thread. */
object Connections {
    val all = mutableStateListOf<Connection>()
    private lateinit var file: AtomicFile
    private lateinit var pictures: File
    /** Changes with every new picture */
    var pictureVersion by mutableIntStateOf(0)
        private set

    fun load(context: Context) {
        file = AtomicFile(File(context.filesDir, "connections.json"))
        pictures = File(context.filesDir, "pictures").apply { mkdirs() }
        all.clear()
        try {
            val list = JSONArray(String(file.readFully()))
            for (i in 0 until list.length())
                all += Connection.fromJson(list.getJSONObject(i))
        } catch (e: java.io.FileNotFoundException) {
            // There are none yet
        } catch (e: Exception) {
            Log.e("LionRemote", "Can't read the connections", e)
        }
        sort()
    }

    private fun sort() = all.sortByDescending { it.lastUsed }

    private fun write() {
        val out = file.startWrite()
        try {
            out.write(JSONArray(all.map { it.toJson() }).toString().toByteArray())
            file.finishWrite(out)
        } catch (e: java.io.IOException) {
            file.failWrite(out)
            Log.e("LionRemote", "Can't save the connections", e)
        }
    }

    fun find(id: String) = all.firstOrNull { it.id == id }

    fun findAddress(address: Address) = all.firstOrNull { Address.parse(it.address) == address }

    fun save(connection: Connection) {
        val i = all.indexOfFirst { it.id == connection.id }
        if (i >= 0) all[i] = connection else all.add(0, connection)
        sort()
        write()
    }

    fun remove(connection: Connection) {
        all.removeAll { it.id == connection.id }
        picture(connection.id).delete()
        write()
    }

    private fun picture(id: String) = File(pictures, "$id.jpg")

    fun savePicture(id: String, bitmap: Bitmap) {
        if (find(id) == null) return
        picture(id).outputStream().use { bitmap.compress(Bitmap.CompressFormat.JPEG, 80, it) }
        pictureVersion++
    }

    fun loadPicture(id: String): Bitmap? = BitmapFactory.decodeFile(picture(id).path)
}

/** Passwords are encrypted with a key that never leaves the secure hardware of the phone. */
object Secrets {
    private const val ALIAS = "connections"
    private const val TRANSFORMATION = "AES/GCM/NoPadding"

    private fun key(): SecretKey {
        val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (store.getKey(ALIAS, null) as? SecretKey)?.let { return it }
        val spec = KeyGenParameterSpec.Builder(
            ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .build()
        return KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
            .apply { init(spec) }.generateKey()
    }

    /** Returns nothing if it doesn't work. Then it just has to be typed again. */
    fun encrypt(text: String): String = try {
        val cipher = Cipher.getInstance(TRANSFORMATION).apply { init(Cipher.ENCRYPT_MODE, key()) }
        Base64.encodeToString(cipher.iv + cipher.doFinal(text.toByteArray()), Base64.NO_WRAP)
    } catch (e: Exception) {
        Log.e("LionRemote", "Can't encrypt a password", e)
        ""
    }

    fun decrypt(text: String): String? = try {
        val data = Base64.decode(text, Base64.NO_WRAP)
        val cipher = Cipher.getInstance(TRANSFORMATION).apply {
            init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(128, data, 0, 12))
        }
        String(cipher.doFinal(data, 12, data.size - 12))
    } catch (e: Exception) {
        Log.e("LionRemote", "Can't decrypt a password", e)
        null
    }
}
