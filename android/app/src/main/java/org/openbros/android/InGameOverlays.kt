package org.openbros.android

import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.EnterTransition
import androidx.compose.animation.ExperimentalAnimationApi
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.displayCutout
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.BiasAlignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.openbros.android.launcher.ui.LocalGameMenuArt
import org.openbros.android.launcher.ui.LocalObsColors
import org.openbros.android.launcher.ui.MenuCard
import org.openbros.android.launcher.ui.MenuDialog
import org.openbros.android.launcher.ui.MenuSlider
import org.openbros.android.launcher.ui.SmallButton
import org.openbros.android.launcher.ui.SwitchRow
import org.openbros.android.launcher.ui.TextShadow
import kotlin.math.roundToInt

/** What the player can change without leaving the game. */
data class QuickOptionsState(
    val uiScale: Float = 1.0f,                  // 0.6f .. 1f of the largest size that fits
    val scaledUi: Boolean = true,               // off: the game's menus as small as on a PC
    val battleButtons: Float = 1.0f,            // 1f .. 2f: larger buttons in battles
    val fpsCap: Int = 60,                       // `ScreenRates.choices`, 0 for no limit
    val hoverHoldMs: Int = 400,                 // 250 .. 700 ms long-press hover tooltip delay
    val masterVolume: Float = 1.0f,
    val hapticsEnabled: Boolean = true,
    val hapticsStrength: Int = 65,              // 0 .. 100%
    val keyboardButton: Boolean = false,        // opens the on-screen keyboard
    // From the next start of the game on:
    val fitWindows: Boolean = true,
    val fastCode: Boolean = true,
    val editorInGame: Boolean = false,
)

/** Options over the running game, on the wooden dialog of the launcher. The game stays visible beside it. */
@OptIn(ExperimentalAnimationApi::class)
@Composable
fun QuickOptionsOverlay(
    visible: Boolean,
    state: QuickOptionsState,
    onUpdate: (QuickOptionsState) -> Unit,
    onDismiss: () -> Unit,
    onShowKeyboard: () -> Unit,
    onExitToLauncher: () -> Unit,
) {
    AnimatedVisibility(visible, enter = fadeIn(tween(160)), exit = fadeOut(tween(160))) {
        var leaving by remember { mutableStateOf(false) }
        BackHandler(enabled = visible && leaving) { leaving = false }
        val still = remember { MutableInteractionSource() }
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(Color(0x66000000))
                .focusProperties { canFocus = false } // a controller closes it with B
                .clickable(still, indication = null, onClick = onDismiss),
        ) {
            MenuDialog(
                title = if (leaving) "Leave the Game?" else "Options",
                subtitle = if (leaving) "Back to OpenBros" else "Changes apply at once",
                modifier = Modifier
                    .align(Alignment.CenterEnd)
                    .animateEnterExit(
                        enter = slideInHorizontally(tween(220)) { it / 3 },
                        exit = slideOutHorizontally(tween(160)) { it / 3 },
                    )
                    .windowInsetsPadding(WindowInsets.displayCutout.only(WindowInsetsSides.End))
                    .width(430.dp)
                    .fillMaxHeight()
                    .focusProperties { canFocus = false }
                    .clickable(remember { MutableInteractionSource() }, indication = null) {},
                footer = {
                    Row(horizontalArrangement = Arrangement.spacedBy(20.dp)) {
                        if (leaving) {
                            SmallButton("Stay", { leaving = false }, Modifier.width(150.dp))
                            SmallButton("Leave", onExitToLauncher, Modifier.width(150.dp))
                        } else {
                            SmallButton("Leave Game", { leaving = true }, Modifier.width(150.dp))
                            SmallButton("Resume", onDismiss, Modifier.width(150.dp))
                        }
                    }
                },
            ) {
                Column(
                    Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(vertical = 10.dp),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    if (leaving) {
                        MenuCard(Modifier.fillMaxWidth()) {
                            Text(
                                "What you did since your last save is lost. To keep it, stay and save in the game's own menu first.",
                                color = LocalObsColors.current.textPrimary,
                            )
                        }
                    } else {
                        QuickOptions(state, onUpdate, onShowKeyboard)
                    }
                }
            }
        }
    }
}

@Composable
private fun QuickOptions(state: QuickOptionsState, onUpdate: (QuickOptionsState) -> Unit, onShowKeyboard: () -> Unit) {
    val colors = LocalObsColors.current
    MenuCard(Modifier.fillMaxWidth()) {
        CardTitle("Picture")
        SwitchRow(
            "Scaled menus", state.scaledUi, { onUpdate(state.copy(scaledUi = it)) },
            "The game's menus fit this screen. Off: the size they have on a PC",
        )
        if (state.scaledUi) {
            MenuSlider(
                "Game menu size", "${(state.uiScale * 100).roundToInt()}%", state.uiScale, 0.6f..1f,
                { onUpdate(state.copy(uiScale = (it * 20f).roundToInt() / 20f)) },
            )
            MenuSlider(
                "Battle buttons", "${(state.battleButtons * 100).roundToInt()}%", state.battleButtons, 1f..2f,
                { onUpdate(state.copy(battleButtons = (it * 20f).roundToInt() / 20f)) },
            )
        }
        Text("Frames per second", color = colors.textPrimary)
        val context = LocalContext.current
        val rates = remember { ScreenRates.choices(context) }
        Row(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth()) {
            rates.forEach { rate ->
                SmallButton("$rate", { onUpdate(state.copy(fpsCap = rate)) }, Modifier.weight(1f), selected = rate == state.fpsCap)
            }
        }
        Text(
            "More is smoother, but the phone gets warmer.",
            color = colors.textSecondary,
            style = MaterialTheme.typography.bodySmall,
        )
    }
    MenuCard(Modifier.fillMaxWidth()) {
        CardTitle("Sound and Vibration")
        MenuSlider(
            "Volume", "${(state.masterVolume * 100).roundToInt()}%", state.masterVolume, 0f..1f,
            { onUpdate(state.copy(masterVolume = (it * 100f).roundToInt() / 100f)) },
        )
        SwitchRow("Vibrate on hits", state.hapticsEnabled, { onUpdate(state.copy(hapticsEnabled = it)) })
        if (state.hapticsEnabled) {
            MenuSlider(
                "Strength", "${state.hapticsStrength}%", state.hapticsStrength.toFloat(), 10f..100f,
                { onUpdate(state.copy(hapticsStrength = it.roundToInt())) },
            )
        }
    }
    MenuCard(Modifier.fillMaxWidth()) {
        CardTitle("Touch")
        MenuSlider(
            "Hold for a tooltip", "%.2f s".format(state.hoverHoldMs / 1000f), state.hoverHoldMs.toFloat(), 250f..700f,
            { onUpdate(state.copy(hoverHoldMs = (it / 10f).roundToInt() * 10)) },
        )
    }
    MenuCard(Modifier.fillMaxWidth()) {
        CardTitle("Keyboard")
        Text(
            "For mods that use keys. Tap Ctrl, Alt or Shift and then another key, or something in the game.",
            color = colors.textSecondary,
            style = MaterialTheme.typography.bodySmall,
        )
        SmallButton("Show Keyboard", onShowKeyboard, Modifier.fillMaxWidth())
        SwitchRow("Button on the screen", state.keyboardButton, { onUpdate(state.copy(keyboardButton = it)) })
    }
    MenuCard(Modifier.fillMaxWidth()) {
        CardTitle("If something goes wrong")
        Text(
            "These change when you start the game again.",
            color = colors.textSecondary,
            style = MaterialTheme.typography.bodySmall,
        )
        SwitchRow("Fit windows to the screen", state.fitWindows, { onUpdate(state.copy(fitWindows = it)) })
        SwitchRow("Speed-ups", state.fastCode, { onUpdate(state.copy(fastCode = it)) })
        SwitchRow("OpenBreditor in the menu", state.editorInGame, { onUpdate(state.copy(editorInGame = it)) })
    }
}

@Composable
private fun CardTitle(text: String) {
    Text(text, color = LocalObsColors.current.accent, style = MaterialTheme.typography.titleMedium)
}

/** Until the game's main menu fades in, which takes a while with mods: the painting that the launcher showed. */
@Composable
fun GameLoadingOverlay(visible: Boolean) {
    AnimatedVisibility(visible, enter = EnterTransition.None, exit = fadeOut(tween(500))) { LoadingPicture() }
}

@Composable
private fun LoadingPicture() {
    val art = LocalGameMenuArt.current
    Box(Modifier.fillMaxSize().background(Color.Black)) {
        AnimatedVisibility(art.background != null, enter = fadeIn(tween(400)), exit = fadeOut(tween(0))) {
            art.background?.let {
                Image(
                    bitmap = it,
                    contentDescription = null,
                    contentScale = ContentScale.Crop,
                    alignment = BiasAlignment(0f, -0.3f),
                    // As large as the launcher's drifting picture is when it starts.
                    modifier = Modifier.fillMaxSize().graphicsLayer { scaleX = 1.01f; scaleY = 1.01f },
                )
            }
            Box(Modifier.fillMaxSize().background(Color(0x55000000)))
        }
        Text(
            "Loading the Game...",
            color = LocalObsColors.current.accent,
            fontFamily = art.titleFont,
            fontSize = 22.sp,
            style = TextStyle(shadow = TextShadow),
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 36.dp),
        )
    }
}

/** The game ended by itself. [details] is for a bug report. */
@Composable
fun GameStoppedOverlay(details: String, onLeave: () -> Unit) {
    val colors = LocalObsColors.current
    Box(
        modifier = Modifier.fillMaxSize().background(Color(0xCC000000)),
        contentAlignment = Alignment.Center,
    ) {
        MenuDialog(
            title = "The Game Has Stopped",
            subtitle = "You can go on from your last save",
            modifier = Modifier.widthIn(max = 520.dp).fillMaxWidth().height(280.dp),
            footer = { SmallButton("Back to the Main Menu", onLeave) },
        ) {
            Column(
                Modifier.weight(1f).fillMaxWidth().verticalScroll(rememberScrollState()).padding(vertical = 14.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Text("For a bug report:", color = colors.textSecondary, style = MaterialTheme.typography.bodySmall)
                Spacer(Modifier.height(6.dp))
                Text(details, color = colors.textPrimary, textAlign = TextAlign.Center)
            }
        }
    }
}
