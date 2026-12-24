package org.openbros.android

import android.view.HapticFeedbackConstants
import android.view.KeyEvent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.displayCutout
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.DrawStyle
import androidx.compose.ui.graphics.drawscope.Fill
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.changedToUpIgnoreConsumed
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.openbros.android.launcher.ui.LocalGameMenuArt
import org.openbros.android.launcher.ui.LocalObsColors
import org.openbros.android.launcher.ui.TextShadow
import org.openbros.android.launcher.ui.centerCapitals
import org.openbros.android.launcher.ui.drawBoards
import org.openbros.android.launcher.ui.drawButton

/** A key: Android's code for it, its label and how wide it is. */
private class Key(val code: Int, val label: String, val width: Float = 1f)

val KEYBOARD_MODIFIERS = setOf(KeyEvent.KEYCODE_CTRL_LEFT, KeyEvent.KEYCODE_ALT_LEFT, KeyEvent.KEYCODE_SHIFT_LEFT)

// Each row is 15 wide, and staggered as on a PC.
private const val F_KEY = 15f / 17f
private val ESC = Key(KeyEvent.KEYCODE_ESCAPE, "Esc", F_KEY)
private val TAB = Key(KeyEvent.KEYCODE_TAB, "Tab", 1.5f)
private val SHIFT = Key(KeyEvent.KEYCODE_SHIFT_LEFT, "Shift", 2.25f)
private val CTRL = Key(KeyEvent.KEYCODE_CTRL_LEFT, "Ctrl", 1.5f)
private val ALT = Key(KeyEvent.KEYCODE_ALT_LEFT, "Alt", 1.5f)
private val SPACE = Key(KeyEvent.KEYCODE_SPACE, "Space", 3f)
private val ENTER = Key(KeyEvent.KEYCODE_ENTER, "Enter", 2.25f)

private fun letters(text: String) = text.map { Key(KeyEvent.KEYCODE_A + (it - 'A'), it.toString()) }

private val FULL: List<List<Key>> = listOf(
    listOf(ESC) + (1..12).map { Key(KeyEvent.KEYCODE_F1 + it - 1, "F$it", F_KEY) } +
        Key(KeyEvent.KEYCODE_INSERT, "Ins", F_KEY) + Key(KeyEvent.KEYCODE_FORWARD_DEL, "Del", F_KEY) +
        Key(KeyEvent.KEYCODE_MOVE_HOME, "Home", F_KEY) + Key(KeyEvent.KEYCODE_MOVE_END, "End", F_KEY),
    listOf(Key(KeyEvent.KEYCODE_GRAVE, "`")) + (1..9).map { Key(KeyEvent.KEYCODE_0 + it, "$it") } +
        Key(KeyEvent.KEYCODE_0, "0") + Key(KeyEvent.KEYCODE_MINUS, "-") + Key(KeyEvent.KEYCODE_EQUALS, "=") +
        Key(KeyEvent.KEYCODE_DEL, "Back", 2f),
    listOf(TAB) + letters("QWERTYUIOP") + Key(KeyEvent.KEYCODE_LEFT_BRACKET, "[") +
        Key(KeyEvent.KEYCODE_RIGHT_BRACKET, "]") + Key(KeyEvent.KEYCODE_BACKSLASH, "\\", 1.5f),
    listOf(Key(KeyEvent.KEYCODE_CAPS_LOCK, "Caps", 1.75f)) + letters("ASDFGHJKL") +
        Key(KeyEvent.KEYCODE_SEMICOLON, ";") + Key(KeyEvent.KEYCODE_APOSTROPHE, "'") + ENTER,
    listOf(SHIFT) + letters("ZXCVBNM") + Key(KeyEvent.KEYCODE_COMMA, ",") + Key(KeyEvent.KEYCODE_PERIOD, ".") +
        Key(KeyEvent.KEYCODE_SLASH, "/") + Key(KeyEvent.KEYCODE_DPAD_UP, "\u2191") +
        Key(KeyEvent.KEYCODE_PAGE_UP, "PgUp", 1.75f),
    listOf(
        CTRL, ALT, SPACE, Key(KeyEvent.KEYCODE_DPAD_LEFT, "\u2190"), Key(KeyEvent.KEYCODE_DPAD_DOWN, "\u2193"),
        Key(KeyEvent.KEYCODE_DPAD_RIGHT, "\u2192"), Key(KeyEvent.KEYCODE_PAGE_DOWN, "PgDn", 1.5f),
    ),
)

/** For Ctrl and a tap on the game: the game stays in view. */
private val SMALL = listOf(ESC, TAB, SHIFT, CTRL, ALT, SPACE, ENTER).map { Key(it.code, it.label, if (it === SPACE) 3f else 1.5f) }

private val BoardShape = RoundedCornerShape(5.dp)

// Lights and shadows of the keys, in the colours of the game's wood and bronze.
private val CapTop = Color(0xFF57402A)
private val CapFoot = Color(0xFF2C1D12)
private val CapSide = Color(0xFF120B06)
private val CapLight = Color(0x40FFE2AE)
private val GlowTop = Color(0xFFF3C75A)
private val GlowFoot = Color(0xFFB87A14)
private val Dark = Color(0xFF1A1407)

/**
 * A PC keyboard over the running game, for what mods put on keys. The game beside it can still be touched.
 * [down]: the keys that are down for the game now.
 */
@Composable
fun ScreenKeyboard(
    visible: Boolean,
    down: Set<Int>,
    onKey: (code: Int, down: Boolean) -> Unit,
    onHide: () -> Unit,
) {
    var full by rememberSaveable { mutableStateOf(true) }
    var atTop by rememberSaveable { mutableStateOf(false) }
    AnimatedVisibility(visible, enter = fadeIn(tween(120)), exit = fadeOut(tween(120))) {
        // As wide as the screen, beside the camera too: a key there can still be pressed.
        Box(Modifier.fillMaxSize()) {
            Column(
                Modifier
                    .align(if (atTop) Alignment.TopCenter else Alignment.BottomCenter)
                    .padding(4.dp)
                    .widthIn(max = 1000.dp)
                    .fillMaxWidth()
                    .clip(BoardShape)
                    .plank(LocalGameMenuArt.current.dialog)
                    .pointerInput(Unit) { detectTapGestures { } } // a tap beside the keys is not for the game
                    .padding(6.dp),
            ) {
                if (full) {
                    FULL.dropLast(1).forEach { row -> KeyRow { row.forEach { GameKey(it, down, onKey) } } }
                }
                KeyRow {
                    (if (full) FULL.last() else SMALL).forEach { GameKey(it, down, onKey) }
                    BoardButton(if (full) "Fewer" else "More", 1.5f) { full = !full }
                    BoardButton(if (atTop) "Down" else "Up", 1.5f) { atTop = !atTop }
                    BoardButton("Hide", 1.5f, onHide)
                }
            }
        }
    }
}

/** Opens the keyboard without the options panel. */
@Composable
fun ScreenKeyboardButton(visible: Boolean, onShow: () -> Unit) {
    val show by rememberUpdatedState(onShow)
    val accent = LocalObsColors.current.accent
    AnimatedVisibility(visible, enter = fadeIn(tween(120)), exit = fadeOut(tween(120))) {
        Box(Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.displayCutout.only(WindowInsetsSides.Start))) {
            Box(
                Modifier
                    .align(Alignment.CenterStart)
                    .padding(start = 4.dp)
                    .size(48.dp)
                    .clip(BoardShape)
                    .plank(LocalGameMenuArt.current.dialog)
                    .semantics { contentDescription = "Keyboard" }
                    .pointerInput(Unit) { detectTapGestures { show() } }
                    .drawBehind { drawKeyboardIcon(accent) },
            )
        }
    }
}

/** The game's boards with a bronze edge between two dark lines. */
private fun Modifier.plank(boards: ImageBitmap?) = drawBehind {
    drawBoards(boards)
    val line = 1.dp.toPx()
    fun frame(inset: Float, color: Color) = drawRoundRect(
        color,
        Offset(inset, inset),
        Size(size.width - 2 * inset, size.height - 2 * inset),
        CornerRadius(5.dp.toPx() - inset),
        style = Stroke(line),
    )
    frame(line / 2, CapSide)
    frame(line * 1.5f, Color(0xFF9A6B22))
    frame(line * 2.5f, CapSide)
}

private fun DrawScope.drawKeyboardIcon(color: Color) {
    val unit = size.width / 24
    fun box(x: Float, y: Float, width: Float, height: Float, style: DrawStyle = Fill) = drawRoundRect(
        color, Offset(x * unit, y * unit), Size(width * unit, height * unit), CornerRadius(unit * 0.6f), style = style,
    )
    box(4f, 7f, 16f, 10f, Stroke(unit))
    for (row in 0..1) for (key in 0..4) box(6f + key * 2.6f, 9f + row * 2.4f, 1.5f, 1.4f)
    box(8.6f, 13.9f, 6.8f, 1.4f)
}

@Composable
private fun KeyRow(keys: @Composable RowScope.() -> Unit) {
    Row(Modifier.fillMaxWidth(), content = keys)
}

@Composable
private fun RowScope.GameKey(key: Key, down: Set<Int>, onKey: (Int, Boolean) -> Unit) {
    val send by rememberUpdatedState(onKey)
    val view = LocalView.current
    Cap(
        key.label, key.width, lit = key.code in down, own = false,
        Modifier.pointerInput(key.code) {
            awaitEachGesture {
                val finger = awaitFirstDown()
                finger.consume()
                view.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP)
                send(key.code, true)
                try {
                    // Down until this finger leaves the screen, wherever it slides.
                    while (true) {
                        val change = awaitPointerEvent().changes.firstOrNull { it.id == finger.id } ?: break
                        change.consume()
                        if (change.changedToUpIgnoreConsumed()) break
                    }
                } finally {
                    send(key.code, false)
                }
            }
        },
    )
}

/** For the keyboard itself, not for the game. */
@Composable
private fun RowScope.BoardButton(label: String, width: Float, onClick: () -> Unit) {
    val click by rememberUpdatedState(onClick)
    Cap(label, width, lit = false, own = true, Modifier.pointerInput(Unit) { detectTapGestures { click() } })
}

@Composable
private fun RowScope.Cap(label: String, width: Float, lit: Boolean, own: Boolean, input: Modifier) {
    val colors = LocalObsColors.current
    val art = LocalGameMenuArt.current
    val sunk = if (lit) 2.dp else 0.dp
    Box(
        Modifier
            .weight(width)
            .height(38.dp)
            .then(input) // the whole cell, so that nothing between two keys is dead
            .padding(1.5.dp)
            .drawBehind { if (own) drawButton(art.smallButton.normal, Color(0xFF4A2015), 1f) else drawCap(lit, sunk.toPx()) }
            .offset(y = if (own) 0.dp else sunk - 1.dp), // the middle of the cap, above its side
        contentAlignment = Alignment.Center,
    ) {
        val size = if (width < 1f && label.length > 3) 10.sp else if (own || label.length > 2) 12.sp else 16.sp
        Text(
            label,
            Modifier.centerCapitals(size),
            color = if (lit) Dark else if (own) colors.accent else colors.textPrimary,
            fontFamily = if (label.any { it.isLetterOrDigit() }) art.titleFont else null, // it has few of the signs
            fontSize = size,
            textAlign = TextAlign.Center,
            maxLines = 1,
            softWrap = false,
            style = if (lit) TextStyle.Default else TextStyle(shadow = TextShadow),
        )
    }
}

/** A raised key with a side below it. [sunk]: how far it is pressed down, in pixels. */
private fun DrawScope.drawCap(lit: Boolean, sunk: Float) {
    val line = 1.dp.toPx()
    val side = 3.dp.toPx()
    val round = CornerRadius(4.dp.toPx())
    drawRoundRect(CapSide, Offset(0f, sunk), Size(size.width, size.height - sunk), round)
    val top = Offset(line, line + sunk)
    val face = Size(size.width - 2 * line, size.height - side - line)
    drawRoundRect(
        Brush.verticalGradient(
            if (lit) listOf(GlowTop, GlowFoot) else listOf(CapTop, CapFoot),
            startY = top.y, endY = top.y + face.height,
        ),
        top, face, round,
    )
    drawRoundRect(if (lit) GlowTop else Color(0xFF7A5A2A), top, face, round, style = Stroke(line))
    drawLine(CapLight, top + Offset(round.x, line), top + Offset(face.width - round.x, line), line)
}
