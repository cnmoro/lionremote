/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.files

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.webkit.MimeTypeMap
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import io.github.cnmoro.lionremote.core.Native
import io.github.cnmoro.lionremote.session.Session
import java.io.File
import java.util.concurrent.Executors

data class RemoteFile(val name: String, val type: Int, val mode: Int, val size: Long,
                      val time: Long) {
    val isDirectory get() = type == 1
}

/** FileClient::Job in FileTransfer.h, and two states for what happens on this side only */
enum class JobState { QUEUED, RUNNING, ASKING, DONE, SKIPPED, FAILED, CANCELLED, PREPARING, SAVING }

data class Job(val id: Long, val upload: Boolean, val directory: Boolean, val from: String,
               val to: String, val size: Long, val done: Long, val state: JobState,
               val error: String) {
    val name get() = (if (upload) to else from).trimEnd('/').substringAfterLast('/')
    val active get() = state == JobState.QUEUED || state == JobState.RUNNING ||
                       state == JobState.ASKING || state == JobState.PREPARING ||
                       state == JobState.SAVING
}

/**
 * Files of the server. The native code only knows files with a path, and Android only gives us
 * those of our own, so everything takes a stop in the cache.
 */
class Transfers(private val context: Context, private val session: Session) {
    var available by mutableStateOf(false)
        private set
    var windows = false
        private set
    var path by mutableStateOf("")
        private set
    val files = mutableStateListOf<RemoteFile>()
    var loading by mutableStateOf(false)
        private set
    var error by mutableStateOf("")
    val jobs = mutableStateListOf<Job>()
    val active get() = jobs.any { it.active }

    private val main = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private var nextRequest = 1
    private var listRequest = 0
    private val requests = mutableMapOf<Int, () -> Unit>()

    private val cache = File(context.cacheDir, "transfers")
    private val downloads = File(cache, "down")
    private val uploads = File(cache, "up")
    private var nextLocal = -1L
    private val local = mutableListOf<Job>()
    private var remote = emptyList<Job>()
    private val handled = mutableSetOf<Long>()
    private val waiting = mutableListOf<() -> Unit>()
    /** Downloads that are shown as being saved instead */
    private val hidden = mutableSetOf<Long>()

    init {
        cache.deleteRecursively()
        downloads.mkdirs()
        uploads.mkdirs()
    }

    fun allowed(isWindows: Boolean) {
        windows = isWindows
        available = true
        // The same place as before, after a new connection
        if (path.isNotEmpty()) open(path)
        waiting.toList().also { waiting.clear() }.forEach { it() }
    }

    fun disconnected() {
        available = false
        loading = false
        requests.clear()
        handled.clear()
        hidden.clear()
        remote = remote.map { if (it.active) it.copy(state = JobState.FAILED) else it }
            .onEach { if (it.upload) File(it.from).delete() }
        // The next connection begins to count at the start again
        local += remote.map { it.copy(id = nextLocal--) }
        remote = emptyList()
        publish()
    }

    fun open(target: String) {
        listRequest = nextRequest++
        loading = true
        Native.listFiles(session.client, listRequest, target)
    }

    fun refresh() = open(path)
    fun parent() {
        if (path == "/" || path.isEmpty()) return
        val up = path.trimEnd('/').substringBeforeLast('/', "")
        open(up.ifEmpty { "/" })
    }

    private fun join(name: String) = if (path.endsWith("/")) path + name else "$path/$name"

    fun open(file: RemoteFile) = open(join(file.name))

    fun listed(request: Int, problem: String, real: String, names: Array<String>,
               modes: IntArray, sizes: LongArray) {
        if (request != listRequest) return
        loading = false
        error = problem
        if (problem.isNotEmpty()) return
        path = real
        files.clear()
        files += names.indices.map {
            RemoteFile(names[it], modes[it * 2], modes[it * 2 + 1], sizes[it * 2], sizes[it * 2 + 1])
        }.sortedWith(compareBy(
            { !it.isDirectory }, { it.name.startsWith(".") }, { it.name.lowercase() }))
    }

    private fun request(then: () -> Unit = {}): Int {
        requests[nextRequest] = then
        return nextRequest++
    }

    fun done(request: Int, problem: String) {
        if (problem.isNotEmpty()) error = problem
        requests.remove(request)?.invoke()
        if (requests.isEmpty()) refresh()
    }

    fun changed(where: String) {
        if (where == path) refresh()
    }

    fun makeDirectory(name: String) =
        Native.makeDirectory(session.client, request(), join(name))

    fun rename(file: RemoteFile, name: String) =
        Native.renameFile(session.client, request(), join(file.name), join(name))

    fun remove(which: List<RemoteFile>) =
        which.forEach { Native.removeFile(session.client, request(), join(it.name)) }

    fun download(which: List<RemoteFile>) = which.forEach {
        Native.transfer(session.client, false, join(it.name), downloads.path, it.name, it.type,
                        it.mode, it.size, it.time)
    }

    /** Choosing files can take longer than Android lets the connection live */
    private fun whenAvailable(action: () -> Unit) {
        if (available) action() else waiting += action
    }

    fun upload(uris: List<Uri>) {
        val directory = path
        for (uri in uris) {
            val (name, size) = describe(uri)
            val job = Job(nextLocal--, true, false, "", if (directory.endsWith("/"))
                directory + name else "$directory/$name", size, 0, JobState.PREPARING, "")
            local += job
            worker.execute {
                val folder = File(uploads, (-job.id).toString()).apply { mkdirs() }
                val copy = File(folder, "file")
                val problem = try {
                    context.contentResolver.openInputStream(uri)!!.use { from ->
                        copy.outputStream().use { from.copyTo(it, 256 * 1024) }
                    }
                    null
                } catch (e: Exception) {
                    e.message ?: e.toString()
                }
                main.post {
                    if (problem == null) {
                        whenAvailable {
                            local.removeAll { it.id == job.id }
                            Native.transfer(session.client, true, copy.path, directory, name, 0, 0,
                                            copy.length(), System.currentTimeMillis() / 1000)
                            publish()
                        }
                    } else {
                        copy.delete()
                        local.removeAll { it.id == job.id }
                        local += job.copy(state = JobState.FAILED, error = problem)
                        publish()
                    }
                }
            }
        }
        publish()
    }

    private fun describe(uri: Uri): Pair<String, Long> {
        try {
            context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME,
                                                       OpenableColumns.SIZE), null, null, null)
                ?.use {
                    if (it.moveToFirst())
                        return Pair(it.getString(0)?.replace('/', '_') ?: "file", it.getLong(1))
                }
        } catch (e: Exception) {
            // Then it has no name
        }
        return Pair(uri.lastPathSegment?.substringAfterLast('/') ?: "file", 0)
    }

    fun progress(numbers: LongArray, texts: Array<String>) {
        remote = texts.indices.step(3).map { t ->
            val n = t / 3 * 5
            Job(numbers[n], numbers[n + 2] and 1 != 0L, numbers[n + 2] and 2 != 0L, texts[t],
                texts[t + 1], numbers[n + 3], numbers[n + 4],
                JobState.entries[numbers[n + 1].toInt()], texts[t + 2])
        }
        for (job in remote) {
            if (job.active || !handled.add(job.id)) continue
            if (job.upload) File(job.from).parentFile?.deleteRecursively()
            else if (job.state == JobState.DONE && !job.directory) save(job)
            else if (!job.directory) File(job.to).delete()
        }
        publish()
    }

    /** From the cache to where the other apps can see it */
    private fun save(job: Job) {
        val saving = job.copy(id = nextLocal--, state = JobState.SAVING)
        local += saving
        hidden += job.id
        worker.execute {
            val file = File(job.to)
            val below = file.parentFile!!.relativeToOrNull(downloads)?.path ?: ""
            val problem = try {
                store(file, below)
                null
            } catch (e: Exception) {
                e.message ?: e.toString()
            }
            file.delete()
            main.post {
                local.removeAll { it.id == saving.id }
                if (problem != null) {
                    local += saving.copy(state = JobState.FAILED, error = problem)
                } else {
                    hidden -= job.id
                }
                publish()
            }
        }
    }

    private fun store(file: File, below: String) {
        val resolver = context.contentResolver
        val type = MimeTypeMap.getSingleton()
            .getMimeTypeFromExtension(file.extension.lowercase()) ?: "application/octet-stream"
        val folder = listOf(Environment.DIRECTORY_DOWNLOADS, "LionRemote", below)
            .filter { it.isNotEmpty() }.joinToString("/")
        val values = ContentValues().apply {
            put(MediaStore.Downloads.DISPLAY_NAME, file.name)
            put(MediaStore.Downloads.MIME_TYPE, type)
            put(MediaStore.Downloads.RELATIVE_PATH, folder)
            put(MediaStore.Downloads.IS_PENDING, 1)
        }
        val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
            ?: throw java.io.IOException("There is no place for it")
        try {
            resolver.openOutputStream(uri)!!.use { out ->
                file.inputStream().use { it.copyTo(out, 256 * 1024) }
            }
            values.clear()
            values.put(MediaStore.Downloads.IS_PENDING, 0)
            resolver.update(uri, values, null, null)
        } catch (e: Exception) {
            resolver.delete(uri, null, null)
            throw e
        }
    }

    private fun publish() {
        val new = (remote.filter { it.id !in hidden } + local).sortedBy { !it.active }
        if (new != jobs.toList()) {
            jobs.clear()
            jobs += new
        }
    }

    fun cancel(job: Job) {
        if (job.id > 0) Native.cancelJob(session.client, job.id)
    }

    fun answer(job: Job, overwrite: Boolean, always: Boolean) =
        Native.answerJob(session.client, job.id, overwrite, always)

    fun clearFinished() {
        local.removeAll { !it.active }
        Native.clearJobs(session.client)
        publish()
    }
}
