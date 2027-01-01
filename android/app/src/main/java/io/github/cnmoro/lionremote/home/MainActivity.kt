/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.home

import android.annotation.SuppressLint
import android.content.Intent
import android.os.Bundle
import android.text.format.DateUtils
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.ArrowBack
import androidx.compose.material.icons.automirrored.filled.ArrowForward
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.DesktopWindows
import androidx.compose.material.icons.filled.Edit
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.FilledIconButton
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import io.github.cnmoro.lionremote.BuildConfig
import io.github.cnmoro.lionremote.R
import io.github.cnmoro.lionremote.core.Address
import io.github.cnmoro.lionremote.core.Connection
import io.github.cnmoro.lionremote.core.Connections
import io.github.cnmoro.lionremote.core.Secrets
import io.github.cnmoro.lionremote.session.SessionActivity
import io.github.cnmoro.lionremote.ui.AppOptions
import io.github.cnmoro.lionremote.ui.ControlOptions
import io.github.cnmoro.lionremote.ui.KeyboardOptions as KeyboardSection
import io.github.cnmoro.lionremote.ui.LionTheme
import io.github.cnmoro.lionremote.ui.PictureOptions
import io.github.cnmoro.lionremote.ui.Section
import io.github.cnmoro.lionremote.ui.TouchOptions
import java.util.UUID
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent { LionTheme { Main() } }
        if (savedInstanceState == null) openLink(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        openLink(intent)
    }

    /** vnc://host:port */
    private fun openLink(intent: Intent) {
        if (intent.action == Intent.ACTION_VIEW)
            intent.dataString?.let { quickConnect(it) }
    }

    private fun quickConnect(text: String): Boolean {
        val address = Address.parse(text) ?: return false
        val known = Connections.findAddress(address)
            ?: Connection(address = address.toString()).also { Connections.save(it) }
        connect(known)
        return true
    }

    private fun connect(c: Connection) = startActivity(
        Intent(this, SessionActivity::class.java).putExtra(SessionActivity.CONNECTION, c.id))

    @Composable
    private fun Main() {
        // "" is the list, and "*" the settings
        var place by rememberSaveable { mutableStateOf("") }
        BackHandler(place.isNotEmpty()) { place = "" }
        when {
            place.isEmpty() -> Home({ place = it }, ::quickConnect, ::connect)
            place == "*" -> SettingsScreen { place = "" }
            else -> EditScreen(place) { place = "" }
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun Home(go: (String) -> Unit, quick: (String) -> Boolean, connect: (Connection) -> Unit) {
    var text by rememberSaveable { mutableStateOf("") }
    var bad by remember { mutableStateOf(false) }
    var removing by remember { mutableStateOf<Connection?>(null) }
    fun submit() {
        bad = !quick(text)
        if (!bad) text = ""
    }

    Scaffold(
        topBar = {
            TopAppBar(title = {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Box(Modifier.size(36.dp).clip(RoundedCornerShape(9.dp)).background(
                            Brush.verticalGradient(listOf(Color(0xFFF4AD3F), Color(0xFFDC7C1D))))) {
                        Image(painterResource(R.drawable.ic_lion), null, Modifier.fillMaxSize(),
                              contentScale = ContentScale.Crop)
                    }
                    Spacer(Modifier.width(12.dp))
                    Text(stringResource(R.string.app_name), fontWeight = FontWeight.SemiBold)
                }
            }, actions = {
                IconButton({ go("*") }) {
                    Icon(Icons.Default.Settings, stringResource(R.string.settings))
                }
            })
        },
        floatingActionButton = {
            ExtendedFloatingActionButton({ Text(stringResource(R.string.new_connection)) },
                                         { Icon(Icons.Default.Add, null) },
                                         { go(UUID.randomUUID().toString()) })
        },
    ) { padding ->
        LazyVerticalGrid(
            GridCells.Adaptive(280.dp), Modifier.fillMaxSize().imePadding(),
            contentPadding = PaddingValues(
                start = 16.dp, end = 16.dp, top = padding.calculateTopPadding() + 4.dp,
                bottom = padding.calculateBottomPadding() + 96.dp),
            horizontalArrangement = Arrangement.spacedBy(14.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)) {
            item(key = "quick", span = { GridItemSpan(maxLineSpan) }) {
                OutlinedTextField(
                    text, { text = it; bad = false },
                    Modifier.fillMaxWidth().testTag("quick"),
                    placeholder = { Text(stringResource(R.string.quick_hint), maxLines = 1,
                                         overflow = TextOverflow.Ellipsis) },
                    singleLine = true, isError = bad, shape = RoundedCornerShape(28.dp),
                    supportingText = if (bad) ({ Text(stringResource(R.string.bad_address)) })
                                     else null,
                    trailingIcon = {
                        FilledIconButton(::submit, Modifier.padding(end = 4.dp),
                                         enabled = text.isNotBlank()) {
                            Icon(Icons.AutoMirrored.Filled.ArrowForward,
                                 stringResource(R.string.connect))
                        }
                    },
                    keyboardOptions = KeyboardOptions(
                        KeyboardCapitalization.None, autoCorrectEnabled = false,
                        keyboardType = KeyboardType.Uri, imeAction = ImeAction.Go),
                    keyboardActions = KeyboardActions(onGo = { if (text.isNotBlank()) submit() }))
            }
            if (Connections.all.isEmpty())
                item(key = "empty", span = { GridItemSpan(maxLineSpan) }) { Empty() }
            items(Connections.all, key = { it.id }) { c ->
                ConnectionCard(c, { connect(c) }, { go(c.id) },
                               { Connections.save(c.copy(id = UUID.randomUUID().toString(),
                                                         lastUsed = 0)) },
                               { removing = c })
            }
        }
    }

    removing?.let { c ->
        AlertDialog({ removing = null },
            confirmButton = {
                TextButton({ Connections.remove(c); removing = null }) {
                    Text(stringResource(R.string.remove), color = MaterialTheme.colorScheme.error)
                }
            },
            dismissButton = {
                TextButton({ removing = null }) { Text(stringResource(R.string.cancel)) }
            },
            text = { Text(stringResource(R.string.remove_question, c.title)) })
    }
}

@Composable
private fun Empty() {
    Column(Modifier.fillMaxWidth().padding(vertical = 56.dp, horizontal = 24.dp),
           horizontalAlignment = Alignment.CenterHorizontally) {
        Image(painterResource(R.drawable.ic_lion), null, Modifier.size(132.dp))
        Text(stringResource(R.string.empty_title), style = MaterialTheme.typography.titleLarge)
        Spacer(Modifier.height(8.dp))
        Text(stringResource(R.string.empty_text), Modifier.widthIn(max = 360.dp),
             textAlign = TextAlign.Center, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun ConnectionCard(c: Connection, connect: () -> Unit, edit: () -> Unit,
                           duplicate: () -> Unit, remove: () -> Unit) {
    var menu by remember { mutableStateOf(false) }
    @SuppressLint("ProduceStateDoesNotAssignValue")
    val picture by produceState<ImageBitmap?>(null, c.id, Connections.pictureVersion) {
        value = withContext(Dispatchers.IO) { Connections.loadPicture(c.id)?.asImageBitmap() }
    }

    Card(Modifier.fillMaxWidth().clip(CardDefaults.shape)
             .combinedClickable(onLongClick = { menu = true }, onClick = connect),
         colors = CardDefaults.cardColors(MaterialTheme.colorScheme.surfaceContainer)) {
        Box(Modifier.fillMaxWidth().aspectRatio(2.6f)
                .background(MaterialTheme.colorScheme.surfaceContainerHighest),
            contentAlignment = Alignment.Center) {
            val p = picture
            if (p != null)
                Image(p, null, Modifier.fillMaxSize(), contentScale = ContentScale.Crop,
                      alignment = Alignment.TopCenter)
            else
                Icon(Icons.Default.DesktopWindows, null, Modifier.size(44.dp),
                     tint = MaterialTheme.colorScheme.outline)
        }
        Row(Modifier.padding(start = 16.dp, top = 8.dp, bottom = 8.dp, end = 4.dp),
            verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text(c.title, maxLines = 1, overflow = TextOverflow.Ellipsis,
                     style = MaterialTheme.typography.titleMedium)
                val used = if (c.lastUsed == 0L) stringResource(R.string.never_used)
                           else if (System.currentTimeMillis() - c.lastUsed < 60_000)
                               stringResource(R.string.just_now)
                           else DateUtils.getRelativeTimeSpanString(
                               c.lastUsed, System.currentTimeMillis(),
                               DateUtils.MINUTE_IN_MILLIS).toString()
                Text(if (c.name.isBlank()) used else c.address + " · " + used, maxLines = 1,
                     overflow = TextOverflow.Ellipsis, style = MaterialTheme.typography.bodySmall,
                     color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            Box {
                IconButton({ menu = true }) {
                    Icon(Icons.Default.MoreVert, stringResource(R.string.more))
                }
                DropdownMenu(menu, { menu = false }) {
                    DropdownMenuItem({ Text(stringResource(R.string.edit)) },
                                     { menu = false; edit() },
                                     leadingIcon = { Icon(Icons.Default.Edit, null) })
                    DropdownMenuItem({ Text(stringResource(R.string.duplicate)) },
                                     { menu = false; duplicate() },
                                     leadingIcon = { Icon(Icons.Default.ContentCopy, null) })
                    DropdownMenuItem({ Text(stringResource(R.string.remove)) },
                                     { menu = false; remove() },
                                     leadingIcon = { Icon(Icons.Default.Delete, null) })
                }
            }
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun Page(title: String, back: () -> Unit, actions: @Composable () -> Unit = {},
                 content: @Composable () -> Unit) {
    Scaffold(topBar = {
        TopAppBar({ Text(title) }, navigationIcon = {
            IconButton(back) {
                Icon(Icons.AutoMirrored.Filled.ArrowBack, stringResource(R.string.back))
            }
        }, actions = { actions() })
    }) { padding ->
        Box(Modifier.fillMaxSize().padding(padding).imePadding(), Alignment.TopCenter) {
            Column(Modifier.widthIn(max = 640.dp).fillMaxSize()
                       .verticalScroll(rememberScrollState()).padding(16.dp),
                   verticalArrangement = Arrangement.spacedBy(20.dp)) { content() }
        }
    }
}

@Composable
private fun SettingsScreen(back: () -> Unit) = Page(stringResource(R.string.settings), back) {
    TouchOptions()
    KeyboardSection()
    AppOptions()
    Text(stringResource(R.string.about, BuildConfig.VERSION_NAME), Modifier.padding(4.dp),
         style = MaterialTheme.typography.bodySmall,
         color = MaterialTheme.colorScheme.onSurfaceVariant)
}

@Composable
private fun EditScreen(id: String, back: () -> Unit) {
    val old = remember { Connections.find(id) }
    var c by remember { mutableStateOf(old ?: Connection(id = id)) }
    // Gets lost when the phone turns, which is better than to have it in a saved state
    var password by remember { mutableStateOf("") }
    var visible by remember { mutableStateOf(false) }
    val valid = Address.parse(c.address) != null

    fun save() {
        if (!valid) return
        Connections.save(if (password.isEmpty()) c else c.copy(password = Secrets.encrypt(password)))
        back()
    }

    Page(stringResource(if (old == null) R.string.new_connection else R.string.edit_connection),
         back, { TextButton(::save, enabled = valid) { Text(stringResource(R.string.save)) } }) {
        Section(stringResource(R.string.section_server)) {
            val field = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 6.dp)
            val next = KeyboardOptions(KeyboardCapitalization.None, autoCorrectEnabled = false,
                                       keyboardType = KeyboardType.Uri, imeAction = ImeAction.Next)
            OutlinedTextField(c.address, { c = c.copy(address = it.trim()) },
                field.testTag("address"), singleLine = true,
                label = { Text(stringResource(R.string.field_address)) },
                supportingText = { Text(stringResource(R.string.field_address_help)) },
                isError = c.address.isNotEmpty() && !valid, keyboardOptions = next)
            OutlinedTextField(c.name, { c = c.copy(name = it) }, field, singleLine = true,
                label = { Text(stringResource(R.string.field_name)) },
                keyboardOptions = KeyboardOptions(KeyboardCapitalization.Sentences,
                                                  imeAction = ImeAction.Next))
            OutlinedTextField(c.user, { c = c.copy(user = it) }, field, singleLine = true,
                label = { Text(stringResource(R.string.field_user)) }, keyboardOptions = next)
            OutlinedTextField(password, { password = it }, field.testTag("password"),
                singleLine = true,
                label = { Text(stringResource(R.string.field_password)) },
                supportingText = {
                    Text(stringResource(if (c.password.isEmpty()) R.string.field_password_help
                                        else R.string.field_password_saved))
                },
                trailingIcon = {
                    IconButton({ visible = !visible }) {
                        Icon(if (visible) Icons.Default.VisibilityOff else Icons.Default.Visibility,
                             stringResource(R.string.show_password))
                    }
                },
                visualTransformation = if (visible) VisualTransformation.None
                                       else PasswordVisualTransformation(),
                keyboardOptions = KeyboardOptions(KeyboardCapitalization.None, autoCorrectEnabled = false,
                                                  keyboardType = KeyboardType.Password,
                                                  imeAction = ImeAction.Done))
            if (c.password.isNotEmpty())
                TextButton({ c = c.copy(password = "") }, Modifier.padding(horizontal = 8.dp)) {
                    Text(stringResource(R.string.forget_password))
                }
        }
        PictureOptions(c) { c = it }
        ControlOptions(c) { c = it }
    }
}
