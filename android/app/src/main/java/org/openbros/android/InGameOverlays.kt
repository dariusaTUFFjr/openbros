package org.openbros.android

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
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
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.roundToInt

/**
 * Battle Brothers live in-game Quick Options state (adapted from OpenWSE2 `InGameOverlays.kt`).
 */
data class QuickOptionsState(
    val uiScale: Float = 1.0f,                  // 0.6f .. 1f of the largest size that fits
    val fpsCap: Int = 60,                       // `ScreenRates.choices`, 0 for no limit
    val hoverHoldMs: Int = 400,                 // 250 .. 700 ms long-press hover tooltip delay
    val masterVolume: Float = 1.0f,
    val hapticsEnabled: Boolean = true,
    val hapticsStrength: Int = 65,              // 0 .. 100%
)

private val IronBg = Color(0xEC14110E)
private val GoldAccent = Color(0xFFD99B38)
private val BoneText = Color(0xFFECE4D8)
private val MutedText = Color(0xFFA69B8D)

/**
 * 4-tab slide-over Quick Options menu (Picture / Controls / Audio / Session), matching OpenWSE2's
 * Iron & Gold palette and non-intrusive pause/save-reminder exit flow.
 */
@Composable
fun QuickOptionsOverlay(
    state: QuickOptionsState,
    onUpdate: (QuickOptionsState) -> Unit,
    onDismiss: () -> Unit,
    onExitToLauncher: () -> Unit,
) {
    var selectedTab by remember { mutableIntStateOf(0) }
    val tabs = listOf("Picture", "Controls", "Audio", "Session")

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(Color(0x88000000))
            .focusProperties { canFocus = false } // a controller closes it with B
            .clickable(onClick = onDismiss),
    ) {
        Surface(
            color = IronBg,
            shape = RoundedCornerShape(topStart = 16.dp, bottomStart = 16.dp),
            modifier = Modifier
                .align(Alignment.CenterEnd)
                .fillMaxHeight()
                .clickable(enabled = false) {},
        ) {
            Column(
                modifier = Modifier
                    .windowInsetsPadding(WindowInsets.displayCutout.only(WindowInsetsSides.End))
                    .width(360.dp)
                    .padding(16.dp),
            ) {
                Text("OpenBros Quick Options", color = GoldAccent, fontSize = 18.sp, fontWeight = FontWeight.Bold)
                Spacer(Modifier.height(10.dp))

                Row(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth()) {
                    tabs.forEachIndexed { idx, title ->
                        val active = idx == selectedTab
                        Button(
                            onClick = { selectedTab = idx },
                            colors = ButtonDefaults.buttonColors(
                                containerColor = if (active) GoldAccent else Color(0xFF28221D),
                                contentColor = if (active) Color(0xFF14110E) else BoneText,
                            ),
                            contentPadding = PaddingValues(horizontal = 2.dp),
                            modifier = Modifier.weight(1f),
                        ) {
                            Text(title, fontSize = 11.sp, maxLines = 1)
                        }
                    }
                }
                Spacer(Modifier.height(14.dp))

                when (selectedTab) {
                    0 -> { // Picture
                        Text("UI Scale: ${(state.uiScale * 100).roundToInt()}%", color = BoneText)
                        Slider(
                            value = state.uiScale,
                            onValueChange = { onUpdate(state.copy(uiScale = (it * 20f).roundToInt() / 20f)) },
                            valueRange = 0.6f..1f,
                        )
                        Spacer(Modifier.height(8.dp))
                        Text("Frame rate", color = BoneText)
                        val context = LocalContext.current
                        val rates = remember { ScreenRates.choices(context) }
                        Row(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth()) {
                            rates.forEach { rate ->
                                val active = rate == state.fpsCap
                                Button(
                                    onClick = { onUpdate(state.copy(fpsCap = rate)) },
                                    colors = ButtonDefaults.buttonColors(
                                        containerColor = if (active) GoldAccent else Color(0xFF28221D),
                                        contentColor = if (active) Color(0xFF14110E) else BoneText,
                                    ),
                                    contentPadding = PaddingValues(horizontal = 2.dp),
                                    modifier = Modifier.weight(1f),
                                ) {
                                    Text("$rate", fontSize = 13.sp, maxLines = 1)
                                }
                            }
                        }
                        Text("A higher rate is smoother, warms the phone and uses more battery.", color = MutedText, fontSize = 12.sp)
                    }
                    1 -> { // Controls
                        Text("Hover Tooltip Hold: ${state.hoverHoldMs} ms", color = BoneText)
                        Slider(
                            value = state.hoverHoldMs.toFloat(),
                            onValueChange = { onUpdate(state.copy(hoverHoldMs = it.roundToInt())) },
                            valueRange = 250f..700f,
                        )
                    }
                    2 -> { // Audio & Combat Haptics
                        Text("Master Volume: ${(state.masterVolume * 100).roundToInt()}%", color = BoneText)
                        Slider(
                            value = state.masterVolume,
                            onValueChange = { onUpdate(state.copy(masterVolume = it)) },
                            valueRange = 0f..1f,
                        )
                        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                            Text("Sound-Driven Combat Haptics", color = BoneText, modifier = Modifier.weight(1f))
                            Switch(
                                checked = state.hapticsEnabled,
                                onCheckedChange = { onUpdate(state.copy(hapticsEnabled = it)) },
                            )
                        }
                        if (state.hapticsEnabled) {
                            Text("Haptics Strength: ${state.hapticsStrength}%", color = BoneText)
                            Slider(
                                value = state.hapticsStrength.toFloat(),
                                onValueChange = { onUpdate(state.copy(hapticsStrength = it.roundToInt())) },
                                valueRange = 10f..100f,
                            )
                        }
                    }
                    3 -> { // Session
                        Text(
                            "Save your company before exiting to prevent losing unsaved Ironman or battle progress.",
                            color = MutedText,
                            fontSize = 13.sp,
                        )
                        Spacer(Modifier.height(16.dp))
                        Button(
                            onClick = onExitToLauncher,
                            colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF992222)),
                            modifier = Modifier.fillMaxWidth(),
                        ) {
                            Text("Exit to OpenBros Launcher", color = Color.White)
                        }
                    }
                }

                Spacer(Modifier.weight(1f))
                OutlinedButton(onClick = onDismiss, modifier = Modifier.fillMaxWidth()) {
                    Text("Resume Battle", color = GoldAccent)
                }
            }
        }
    }
}

/** Until the game's first page is there, which takes several seconds. */
@Composable
fun GameLoadingOverlay() {
    Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
        Text("Loading the game...", color = GoldAccent, fontSize = 18.sp)
    }
}

/** The game ended by itself. [details] is for a bug report. */
@Composable
fun GameStoppedOverlay(details: String, onLeave: () -> Unit) {
    Box(
        modifier = Modifier.fillMaxSize().background(Color(0xCC000000)),
        contentAlignment = Alignment.Center,
    ) {
        Surface(color = IronBg) {
            Column(
                modifier = Modifier.padding(28.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Text("The game has stopped", color = GoldAccent, fontSize = 20.sp, fontWeight = FontWeight.Bold)
                Spacer(Modifier.height(8.dp))
                Text("You can go on from your last save.", color = BoneText)
                Spacer(Modifier.height(8.dp))
                Text(details, color = MutedText, fontSize = 11.sp)
                Spacer(Modifier.height(16.dp))
                Button(
                    onClick = onLeave,
                    colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF992222)),
                ) {
                    Text("Back to the main menu", color = Color.White)
                }
            }
        }
    }
}
