package org.openbros.android.launcher.ui

import android.view.InputDevice
import android.view.KeyEvent as AndroidKeyEvent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.rotate
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp

/** Text and panel colours of Battle Brothers' own menus. */
data class ObsColors(
    val bg: Color = Color.Black,
    val surface: Color = Color(0x80000000),
    val surfaceHigh: Color = Color(0xFF241910),
    val accent: Color = Color(0xFFDDA21F),
    val accentDim: Color = Color(0xFF8C6B2A),
    val textPrimary: Color = Color(0xFFD7B174),
    val textSecondary: Color = Color(0xFFBD9D71),
    val danger: Color = Color(0xFFE5533D),
    val ok: Color = Color(0xFF9DB35A),
    val border: Color = Color(0xFF4A3722)
)

val LocalObsColors = compositionLocalOf { ObsColors() }

@Composable
fun OpenBrosTheme(art: GameMenuArt, content: @Composable () -> Unit) {
    val colors = remember { ObsColors() }
    val scheme = darkColorScheme(
        primary = colors.accent,
        onPrimary = Color(0xFF1A1407),
        background = colors.bg,
        onBackground = colors.textPrimary,
        surface = colors.surfaceHigh,
        onSurface = colors.textPrimary,
        surfaceVariant = Color(0xFF33241A),
        onSurfaceVariant = colors.textSecondary,
        surfaceContainerHigh = colors.surfaceHigh,
        error = colors.danger
    )
    val typography = remember(art.textFont, art.titleFont) {
        val base = Typography()
        Typography(
            headlineSmall = base.headlineSmall.copy(fontFamily = art.titleFont),
            titleLarge = base.titleLarge.copy(fontFamily = art.titleFont),
            titleMedium = base.titleMedium.copy(fontFamily = art.titleFont),
            bodyLarge = base.bodyLarge.copy(fontFamily = art.textFont),
            bodyMedium = base.bodyMedium.copy(fontFamily = art.textFont),
            bodySmall = base.bodySmall.copy(fontFamily = art.textFont),
            labelLarge = base.labelLarge.copy(fontFamily = art.titleFont),
            labelMedium = base.labelMedium.copy(fontFamily = art.textFont)
        )
    }
    CompositionLocalProvider(LocalObsColors provides colors, LocalGameMenuArt provides art) {
        MaterialTheme(colorScheme = scheme, typography = typography, content = content)
    }
}

/**
 * Gold focus ring around items selected via controller D-pad or hardware keyboard
 * (ported from OpenWSE2 `WseFocus.kt`).
 */
fun Modifier.obsFocusRing(shape: Shape = RoundedCornerShape(2.dp)): Modifier = composed {
    var focused by remember { mutableStateOf(false) }
    val color = LocalObsColors.current.accent
    this
        .onFocusChanged { focused = it.hasFocus }
        .then(if (focused) Modifier.border(2.dp, color, shape) else Modifier)
}

object LauncherGamepadKeys {
    fun isSelect(keyCode: Int): Boolean = keyCode == AndroidKeyEvent.KEYCODE_BUTTON_A
    fun isBack(keyCode: Int): Boolean = keyCode == AndroidKeyEvent.KEYCODE_BUTTON_B

    fun translate(event: AndroidKeyEvent): AndroidKeyEvent? {
        val code = when {
            isSelect(event.keyCode) -> AndroidKeyEvent.KEYCODE_DPAD_CENTER
            isBack(event.keyCode) -> AndroidKeyEvent.KEYCODE_BACK
            else -> return null
        }
        return AndroidKeyEvent(
            event.downTime, event.eventTime, event.action, code, event.repeatCount,
            event.metaState, event.deviceId, event.scanCode, event.flags, event.source
        )
    }
}

fun Modifier.obsDialogGamepadKeys(onBack: () -> Unit): Modifier = composed {
    val view = LocalView.current
    onPreviewKeyEvent { e ->
        if (LauncherFocusBridge.capturingRawInput) return@onPreviewKeyEvent false
        val native = e.nativeKeyEvent
        when {
            LauncherGamepadKeys.isBack(native.keyCode) -> {
                if (e.type == KeyEventType.KeyUp) onBack()
                true
            }
            LauncherGamepadKeys.isSelect(native.keyCode) -> {
                LauncherGamepadKeys.translate(native)?.let { view.dispatchKeyEvent(it) }
                true
            }
            else -> false
        }
    }
}

object LauncherFocusBridge {
    @Volatile var onEnter: (() -> Boolean)? = null
    @Volatile var capturingRawInput: Boolean = false
    fun enter(): Boolean = onEnter?.invoke() ?: false
}

fun isControllerConnected(): Boolean = InputDevice.getDeviceIds().any { id ->
    val d = InputDevice.getDevice(id) ?: return@any false
    !d.isVirtual && ((d.sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
        (d.sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)
}

/**
 * Simple vs Detailed progressive-disclosure card (ported from OpenWSE2 settings UX).
 */
@Composable
fun ProgressiveDisclosureCard(
    title: String,
    summary: String,
    initiallyExpanded: Boolean = false,
    content: @Composable ColumnScope.() -> Unit
) {
    val colors = LocalObsColors.current
    var expanded by remember { mutableStateOf(initiallyExpanded) }
    val shape = RoundedCornerShape(2.dp)
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(colors.surface)
            .border(1.dp, colors.border, shape)
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .obsFocusRing(shape)
                .clickable { expanded = !expanded }
                .padding(horizontal = 16.dp, vertical = 14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Column(modifier = Modifier.weight(1f)) {
                Text(title, color = colors.textPrimary, fontWeight = FontWeight.SemiBold)
                Text(summary, color = colors.textSecondary, style = MaterialTheme.typography.bodySmall)
            }
            val turn by animateFloatAsState(if (expanded) 180f else 0f, tween(220), label = "arrow")
            Text("▼", color = colors.accent, modifier = Modifier.rotate(turn))
        }
        AnimatedVisibility(visible = expanded) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(start = 16.dp, end = 16.dp, bottom = 14.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp),
                content = content
            )
        }
    }
}
