/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.files

import android.text.format.DateUtils
import android.text.format.Formatter
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.InsertDriveFile
import androidx.compose.material.icons.filled.ArrowUpward
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.CreateNewFolder
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Download
import androidx.compose.material.icons.filled.DriveFileRenameOutline
import androidx.compose.material.icons.filled.Folder
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Upload
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import io.github.cnmoro.lionremote.R

@OptIn(ExperimentalFoundationApi::class)
@Composable
fun FilesScreen(transfers: Transfers, pick: () -> Unit, close: () -> Unit) {
    val selected = remember { mutableStateListOf<String>() }
    var naming by remember { mutableStateOf<RemoteFile?>(null) }
    var creating by remember { mutableStateOf(false) }
    var deleting by remember { mutableStateOf(false) }
    val chosen = transfers.files.filter { it.name in selected }

    LaunchedEffect(transfers.available) {
        if (transfers.available && transfers.path.isEmpty()) transfers.open("")
    }
    LaunchedEffect(transfers.path) { selected.clear() }
    BackHandler(selected.isNotEmpty()) { selected.clear() }

    Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) {
        Column(Modifier.fillMaxSize().safeDrawingPadding()) {
            Row(Modifier.fillMaxWidth().padding(4.dp),
                verticalAlignment = Alignment.CenterVertically) {
                if (chosen.isEmpty()) {
                    Act(Icons.Default.Close, R.string.close, close)
                    Text(stringResource(R.string.files), Modifier.weight(1f).padding(start = 4.dp),
                         style = MaterialTheme.typography.titleLarge)
                    if (transfers.available) {
                        Act(Icons.Default.CreateNewFolder, R.string.new_folder) { creating = true }
                        Act(Icons.Default.Refresh, R.string.refresh) { transfers.refresh() }
                        Act(Icons.Default.Upload, R.string.upload, pick)
                    }
                } else {
                    Act(Icons.Default.Close, R.string.cancel) { selected.clear() }
                    Text("${chosen.size}", Modifier.weight(1f).padding(start = 4.dp),
                         style = MaterialTheme.typography.titleLarge)
                    if (chosen.size == 1)
                        Act(Icons.Default.DriveFileRenameOutline, R.string.rename) {
                            naming = chosen[0]
                        }
                    Act(Icons.Default.Delete, R.string.delete) { deleting = true }
                    Act(Icons.Default.Download, R.string.download) {
                        transfers.download(chosen)
                        selected.clear()
                    }
                }
            }
            if (!transfers.available) {
                Box(Modifier.fillMaxSize().padding(32.dp), Alignment.Center) {
                    Text(stringResource(R.string.files_none))
                }
                return@Column
            }

            Row(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surfaceContainer)
                    .padding(horizontal = 4.dp),
                verticalAlignment = Alignment.CenterVertically) {
                Act(Icons.Default.ArrowUpward, R.string.up) { transfers.parent() }
                Act(Icons.Default.Home, R.string.home) { transfers.open("") }
                Text(shortened(transfers.path), Modifier.weight(1f).padding(horizontal = 6.dp), maxLines = 2,
                     overflow = TextOverflow.Ellipsis,
                     style = MaterialTheme.typography.bodyMedium)
            }
            if (transfers.loading) LinearProgressIndicator(Modifier.fillMaxWidth())
            if (transfers.error.isNotEmpty())
                Row(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.errorContainer)
                        .padding(start = 16.dp), verticalAlignment = Alignment.CenterVertically) {
                    Text(transfers.error, Modifier.weight(1f),
                         color = MaterialTheme.colorScheme.onErrorContainer)
                    Act(Icons.Default.Close, R.string.close) { transfers.error = "" }
                }

            LazyColumn(Modifier.weight(1f).fillMaxWidth()) {
                if (transfers.files.isEmpty() && !transfers.loading)
                    item {
                        Text(stringResource(R.string.folder_empty), Modifier.padding(24.dp),
                             color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                items(transfers.files, key = { it.name }) { file ->
                    val isSelected = file.name in selected
                    fun toggle() {
                        if (isSelected) selected -= file.name else selected += file.name
                    }
                    Entry(file, isSelected, Modifier.combinedClickable(
                        onLongClick = ::toggle,
                        onClick = {
                            if (selected.isNotEmpty() || !file.isDirectory) toggle()
                            else transfers.open(file)
                        }))
                }
            }
            if (transfers.jobs.isNotEmpty()) Jobs(transfers)
        }
    }

    if (creating)
        NameDialog(R.string.new_folder, "", { creating = false }) { transfers.makeDirectory(it) }
    naming?.let { file ->
        NameDialog(R.string.rename, file.name, { naming = null }) {
            transfers.rename(file, it)
            selected.clear()
        }
    }
    if (deleting)
        AlertDialog({ deleting = false }, confirmButton = {
            TextButton({
                transfers.remove(chosen)
                selected.clear()
                deleting = false
            }) { Text(stringResource(R.string.delete), color = MaterialTheme.colorScheme.error) }
        }, dismissButton = {
            TextButton({ deleting = false }) { Text(stringResource(R.string.cancel)) }
        }, text = {
            Text(stringResource(R.string.delete_question,
                                if (chosen.size == 1) "“${chosen[0].name}”"
                                else stringResource(R.string.items, chosen.size)))
        })
}

/** The end of a path says more than its beginning */
private fun shortened(path: String) =
    if (path.length <= 60) path else "…/" + path.takeLast(58).substringAfter('/')

@Composable
private fun Act(icon: ImageVector, name: Int, onClick: () -> Unit) =
    IconButton(onClick) { Icon(icon, stringResource(name)) }

@Composable
private fun Entry(file: RemoteFile, selected: Boolean, modifier: Modifier) {
    val context = LocalContext.current
    Row(modifier.fillMaxWidth()
            .background(if (selected) MaterialTheme.colorScheme.primaryContainer
                        else MaterialTheme.colorScheme.background)
            .heightIn(min = 56.dp).padding(horizontal = 16.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically) {
        Icon(if (selected) Icons.Default.CheckCircle else if (file.isDirectory)
                 Icons.Default.Folder else Icons.AutoMirrored.Filled.InsertDriveFile, null,
             tint = if (file.isDirectory || selected) MaterialTheme.colorScheme.primary
                    else MaterialTheme.colorScheme.onSurfaceVariant)
        Spacer(Modifier.width(16.dp))
        Column(Modifier.weight(1f)) {
            Text(file.name, maxLines = 2, overflow = TextOverflow.Ellipsis)
            val date = DateUtils.formatDateTime(context, file.time * 1000,
                DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_SHOW_TIME or
                DateUtils.FORMAT_ABBREV_ALL or DateUtils.FORMAT_NUMERIC_DATE or
                DateUtils.FORMAT_SHOW_YEAR)
            Text(if (file.isDirectory) date
                 else Formatter.formatShortFileSize(context, file.size) + " · " + date,
                 style = MaterialTheme.typography.bodySmall,
                 color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
private fun Jobs(transfers: Transfers) {
    val context = LocalContext.current
    HorizontalDivider()
    Column(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surfaceContainerLow)) {
        Row(Modifier.padding(start = 16.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.transfers), Modifier.weight(1f),
                 style = MaterialTheme.typography.titleSmall)
            TextButton(transfers::clearFinished, enabled = transfers.jobs.any { !it.active }) {
                Text(stringResource(R.string.clear))
            }
        }
        LazyColumn(Modifier.fillMaxWidth().heightIn(max = 200.dp)) {
            items(transfers.jobs, key = { it.id }) { job ->
                Row(Modifier.fillMaxWidth().padding(start = 16.dp, end = 4.dp),
                    verticalAlignment = Alignment.CenterVertically) {
                    Icon(if (job.upload) Icons.Default.Upload else Icons.Default.Download, null,
                         Modifier.size(20.dp), tint = MaterialTheme.colorScheme.primary)
                    Spacer(Modifier.width(12.dp))
                    Column(Modifier.weight(1f).padding(vertical = 6.dp),
                           verticalArrangement = Arrangement.spacedBy(3.dp)) {
                        Text(job.name, maxLines = 1, overflow = TextOverflow.Ellipsis,
                             style = MaterialTheme.typography.bodyMedium)
                        if (job.state == JobState.RUNNING && job.size > 0)
                            LinearProgressIndicator({ (job.done.toFloat() / job.size) },
                                                    Modifier.fillMaxWidth())
                        Text(when (job.state) {
                            JobState.QUEUED -> stringResource(R.string.state_waiting)
                            JobState.RUNNING ->
                                Formatter.formatShortFileSize(context, job.done) + " / " +
                                Formatter.formatShortFileSize(context, job.size)
                            JobState.ASKING -> stringResource(R.string.exists)
                            JobState.DONE -> stringResource(
                                if (job.upload) R.string.state_done else R.string.state_downloaded)
                            JobState.SKIPPED -> stringResource(R.string.state_skipped)
                            JobState.FAILED -> job.error.ifEmpty {
                                stringResource(R.string.state_failed)
                            }
                            JobState.CANCELLED -> stringResource(R.string.state_cancelled)
                            JobState.PREPARING -> stringResource(R.string.state_preparing)
                            JobState.SAVING -> stringResource(R.string.state_saving)
                        }, style = MaterialTheme.typography.bodySmall,
                            color = if (job.state == JobState.FAILED)
                                MaterialTheme.colorScheme.error
                                else MaterialTheme.colorScheme.onSurfaceVariant)
                        if (job.state == JobState.ASKING)
                            Row {
                                TextButton({ transfers.answer(job, true, false) }) {
                                    Text(stringResource(R.string.overwrite))
                                }
                                TextButton({ transfers.answer(job, true, true) }) {
                                    Text(stringResource(R.string.overwrite_all))
                                }
                                TextButton({ transfers.answer(job, false, false) }) {
                                    Text(stringResource(R.string.skip))
                                }
                            }
                    }
                    if (job.active && job.id > 0)
                        Act(Icons.Default.Close, R.string.cancel) { transfers.cancel(job) }
                }
            }
        }
    }
}

@Composable
private fun NameDialog(title: Int, old: String, close: () -> Unit, done: (String) -> Unit) {
    var name by remember { mutableStateOf(old) }
    val good = name.isNotBlank() && name != old && name != "." && name != ".." &&
               name.none { it == '/' || it == '\\' }
    AlertDialog(close, confirmButton = {
        TextButton({ done(name.trim()); close() }, enabled = good) {
            Text(stringResource(R.string.ok))
        }
    }, dismissButton = {
        TextButton(close) { Text(stringResource(R.string.cancel)) }
    }, title = { Text(stringResource(title)) }, text = {
        OutlinedTextField(name, { name = it }, singleLine = true)
    })
}
