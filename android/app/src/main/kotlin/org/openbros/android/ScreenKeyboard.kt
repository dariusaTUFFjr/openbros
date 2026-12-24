package org.openbros.android

import android.view.HapticFeedbackConstants
import android.view.KeyEvent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Arrangement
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
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.changedToUpIgnoreConsumed
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.openbros.android.launcher.ui.LocalGameMenuArt
import org.openbros.android.launcher.ui.LocalObsColors

/** A key: Android's code for it, its label and how wide it is. */
private class Key(val code: Int, val label: String, val width: Float = 1f)

val KEYBOARD_MODIFIERS = setOf(KeyEvent.KEYCODE_CTRL_LEFT, KeyEvent.KEYCODE_ALT_LEFT, KeyEvent.KEYCODE_SHIFT_LEFT)

private val SHIFT = Key(KeyEvent.KEYCODE_SHIFT_LEFT, "Shift", 1.6f)
private val CTRL = Key(KeyEvent.KEYCODE_CTRL_LEFT, "Ctrl", 1.4f)
private val ALT = Key(KeyEvent.KEYCODE_ALT_LEFT, "Alt", 1.4f)
private val TAB = Key(KeyEvent.KEYCODE_TAB, "Tab", 1.4f)
private val ESC = Key(KeyEvent.KEYCODE_ESCAPE, "Esc", 1.2f)
private val SPACE = Key(KeyEvent.KEYCODE_SPACE, "Space", 3f)
private val ENTER = Key(KeyEvent.KEYCODE_ENTER, "Enter", 1.7f)

private fun letters(text: String) = text.map { Key(KeyEvent.KEYCODE_A + (it - 'A'), it.toString()) }

private val FULL: List<List<Key>> = listOf(
    listOf(ESC) + (1..12).map { Key(KeyEvent.KEYCODE_F1 + it - 1, "F$it") } +
        Key(KeyEvent.KEYCODE_INSERT, "Ins") + Key(KeyEvent.KEYCODE_FORWARD_DEL, "Del"),
    listOf(Key(KeyEvent.KEYCODE_GRAVE, "`")) + (1..9).map { Key(KeyEvent.KEYCODE_0 + it, "$it") } +
        Key(KeyEvent.KEYCODE_0, "0") + Key(KeyEvent.KEYCODE_MINUS, "-") + Key(KeyEvent.KEYCODE_EQUALS, "=") +
        Key(KeyEvent.KEYCODE_DEL, "Back", 1.6f),
    listOf(TAB) + letters("QWERTYUIOP") + Key(KeyEvent.KEYCODE_LEFT_BRACKET, "[") +
        Key(KeyEvent.KEYCODE_RIGHT_BRACKET, "]") + Key(KeyEvent.KEYCODE_BACKSLASH, "\\"),
    letters("ASDFGHJKL") + Key(KeyEvent.KEYCODE_SEMICOLON, ";") + Key(KeyEvent.KEYCODE_APOSTROPHE, "'") + ENTER +
        Key(KeyEvent.KEYCODE_MOVE_HOME, "Home", 1.2f) + Key(KeyEvent.KEYCODE_MOVE_END, "End", 1.2f),
    listOf(SHIFT) + letters("ZXCVBNM") + Key(KeyEvent.KEYCODE_COMMA, ",") + Key(KeyEvent.KEYCODE_PERIOD, ".") +
        Key(KeyEvent.KEYCODE_SLASH, "/") + Key(KeyEvent.KEYCODE_DPAD_UP, "\u2191") +
        Key(KeyEvent.KEYCODE_PAGE_UP, "PgUp", 1.2f),
    listOf(
        CTRL, ALT, SPACE, Key(KeyEvent.KEYCODE_DPAD_LEFT, "\u2190"), Key(KeyEvent.KEYCODE_DPAD_DOWN, "\u2193"),
        Key(KeyEvent.KEYCODE_DPAD_RIGHT, "\u2192"), Key(KeyEvent.KEYCODE_PAGE_DOWN, "PgDn", 1.2f),
    ),
)

/** For Ctrl and a tap on the game: the game stays in view. */
private val SMALL = listOf(ESC, TAB, SHIFT, CTRL, ALT, SPACE, ENTER)

private val KeyShape = RoundedCornerShape(4.dp)
private val BoardShape = RoundedCornerShape(6.dp)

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
        Box(Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.displayCutout.only(WindowInsetsSides.Horizontal))) {
            Column(
                Modifier
                    .align(if (atTop) Alignment.TopCenter else Alignment.BottomCenter)
                    .padding(6.dp)
                    .widthIn(max = 860.dp)
                    .fillMaxWidth()
                    .clip(BoardShape)
                    .background(Color(0xD9150E08))
                    .border(1.dp, LocalObsColors.current.border, BoardShape)
                    .pointerInput(Unit) { detectTapGestures { } } // a tap between two keys is not for the game
                    .padding(5.dp),
                verticalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                if (full) {
                    FULL.dropLast(1).forEach { row -> KeyRow { row.forEach { GameKey(it, down, onKey) } } }
                }
                KeyRow {
                    (if (full) FULL.last() else SMALL).forEach { GameKey(it, down, onKey) }
                    BoardButton(if (full) "Fewer" else "More", 1.5f) { full = !full }
                    BoardButton(if (atTop) "Down" else "Up", 1.3f) { atTop = !atTop }
                    BoardButton("Hide", 1.3f, onHide)
                }
            }
        }
    }
}

/** Opens the keyboard without the options panel. */
@Composable
fun ScreenKeyboardButton(visible: Boolean, onShow: () -> Unit) {
    val show by rememberUpdatedState(onShow)
    AnimatedVisibility(visible, enter = fadeIn(tween(120)), exit = fadeOut(tween(120))) {
        Box(Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.displayCutout.only(WindowInsetsSides.Start))) {
            Box(
                Modifier
                    .align(Alignment.CenterStart)
                    .padding(start = 4.dp)
                    .size(44.dp)
                    .clip(BoardShape)
                    .background(Color(0x99150E08))
                    .border(1.dp, LocalObsColors.current.border, BoardShape)
                    .semantics { contentDescription = "Keyboard" }
                    .pointerInput(Unit) { detectTapGestures { show() } },
                contentAlignment = Alignment.Center,
            ) {
                Text("Keys", color = LocalObsColors.current.accent, fontSize = 13.sp, maxLines = 1)
            }
        }
    }
}

@Composable
private fun KeyRow(keys: @Composable RowScope.() -> Unit) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp), content = keys)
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
    Box(
        Modifier
            .weight(width)
            .height(34.dp)
            .clip(KeyShape)
            .background(if (lit) colors.accent else if (own) Color(0xFF4A2015) else colors.surfaceHigh)
            .border(1.dp, if (lit) colors.accent else colors.accentDim, KeyShape)
            .then(input),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            label,
            color = if (lit) Color(0xFF1A1407) else if (own) colors.accent else colors.textPrimary,
            fontFamily = if (own) LocalGameMenuArt.current.titleFont else null,
            fontSize = if (label.length > 2) 12.sp else 15.sp,
            textAlign = TextAlign.Center,
            maxLines = 1,
        )
    }
}
