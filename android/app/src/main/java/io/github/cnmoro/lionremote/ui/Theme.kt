/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.FilterChip
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.selection.toggleable
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp

private val dark = darkColorScheme(
    primary = Color(0xFFF2A33A), onPrimary = Color(0xFF2B1700),
    primaryContainer = Color(0xFF5B3A0C), onPrimaryContainer = Color(0xFFFFDDB3),
    secondary = Color(0xFFDFC2A2), onSecondary = Color(0xFF3F2D17),
    secondaryContainer = Color(0xFF4A3826), onSecondaryContainer = Color(0xFFFCDEBC),
    tertiary = Color(0xFFFF6B74), onTertiary = Color(0xFF4A0009),
    error = Color(0xFFFF6B74), onError = Color(0xFF4A0009),
    errorContainer = Color(0xFF6B1420), onErrorContainer = Color(0xFFFFDADB),
    background = Color(0xFF14100F), onBackground = Color(0xFFEFE2D8),
    surface = Color(0xFF14100F), onSurface = Color(0xFFEFE2D8),
    surfaceVariant = Color(0xFF443A32), onSurfaceVariant = Color(0xFFD2C4B7),
    surfaceContainerLowest = Color(0xFF0F0B0A), surfaceContainerLow = Color(0xFF1D1816),
    surfaceContainer = Color(0xFF221C19), surfaceContainerHigh = Color(0xFF2C2522),
    surfaceContainerHighest = Color(0xFF38302C),
    outline = Color(0xFF9B8E82), outlineVariant = Color(0xFF4A4038),
)

private val light = lightColorScheme(
    primary = Color(0xFF8A5100), onPrimary = Color.White,
    primaryContainer = Color(0xFFFFDDB3), onPrimaryContainer = Color(0xFF2B1700),
    secondary = Color(0xFF715A41), onSecondary = Color.White,
    secondaryContainer = Color(0xFFFCDEBC), onSecondaryContainer = Color(0xFF281805),
    tertiary = Color(0xFFB3152A), onTertiary = Color.White,
    error = Color(0xFFB3152A), onError = Color.White,
    errorContainer = Color(0xFFFFDADB), onErrorContainer = Color(0xFF40000A),
    background = Color(0xFFFFF8F4), onBackground = Color(0xFF211A14),
    surface = Color(0xFFFFF8F4), onSurface = Color(0xFF211A14),
    surfaceVariant = Color(0xFFF1E0D0), onSurfaceVariant = Color(0xFF50453A),
    surfaceContainerLowest = Color.White, surfaceContainerLow = Color(0xFFFDF1E8),
    surfaceContainer = Color(0xFFF7EBE2), surfaceContainerHigh = Color(0xFFF1E6DC),
    surfaceContainerHighest = Color(0xFFEBE0D7),
    outline = Color(0xFF827568), outlineVariant = Color(0xFFD4C4B5),
)

@Composable
fun LionTheme(darkTheme: Boolean = isSystemInDarkTheme(), content: @Composable () -> Unit) =
    MaterialTheme(colorScheme = if (darkTheme) dark else light, content = content)

@Composable
fun Section(title: String, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.fillMaxWidth()) {
        Text(title, Modifier.padding(start = 4.dp, bottom = 8.dp),
             style = MaterialTheme.typography.titleSmall, color = MaterialTheme.colorScheme.primary)
        Surface(shape = MaterialTheme.shapes.large,
                color = MaterialTheme.colorScheme.surfaceContainer) {
            Column(Modifier.fillMaxWidth().padding(vertical = 8.dp), content = content)
        }
    }
}

@Composable
fun SwitchRow(title: String, checked: Boolean, help: String? = null, enabled: Boolean = true,
              onChange: (Boolean) -> Unit) {
    Row(Modifier.fillMaxWidth()
            .toggleable(checked, enabled, Role.Switch, onChange)
            .heightIn(min = 52.dp).padding(horizontal = 16.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            if (help != null)
                Text(help, style = MaterialTheme.typography.bodySmall,
                     color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Spacer(Modifier.width(12.dp))
        Switch(checked, null, enabled = enabled)
    }
}

@Composable
fun SliderRow(title: String, value: Float, range: ClosedFloatingPointRange<Float>,
              steps: Int = 0, label: (Float) -> String, onChange: (Float) -> Unit) {
    Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 4.dp)) {
        Row {
            Text(title, Modifier.weight(1f), style = MaterialTheme.typography.bodyLarge)
            Text(label(value), style = MaterialTheme.typography.bodyMedium,
                 color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        Slider(value, onChange, valueRange = range, steps = steps)
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun <T> ChoiceRow(title: String, options: List<Pair<T, String>>, selected: T,
                  help: String? = null, onSelect: (T) -> Unit) {
    Column(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 6.dp)) {
        Text(title, style = MaterialTheme.typography.bodyLarge)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            for ((value, name) in options)
                FilterChip(value == selected, { onSelect(value) }, { Text(name) })
        }
        if (help != null)
            Text(help, style = MaterialTheme.typography.bodySmall,
                 color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}
