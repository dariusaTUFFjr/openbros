package org.openbros.android

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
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
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.roundToInt

/**
 * Battle Brothers live in-game Quick Options state (adapted from OpenWSE2 `InGameOverlays.kt`).
 */
data class QuickOptionsState(
    val uiScale: Float = 1.0f,                  // 0.75f .. 1.50f (Coherent `setUIScale`)
    val fpsCap: Int = 60,                       // 30 or 60 FPS
    val hoverHoldMs: Int = 250,                 // 150 .. 400 ms long-press hover tooltip delay
    val showHotkeyDock: Boolean = true,
    val rightClickMode: Boolean = false,
    val masterVolume: Float = 1.0f,
    val hapticsEnabled: Boolean = true,
    val hapticsStrength: Int = 65,              // 0 .. 100%
    val virtualTrackpad: Boolean = false,
)

/**
 * Custom hotkey dock button (supports Issue #16 arbitrary Unicode/non-ASCII labels natively via Compose).
 */
data class HotkeyDockButton(
    val id: String,
    val label: String,
    val vkCode: Int,
    val scene: String = "tactical",  // "tactical" or "world"
) {
    companion object {
        val DEFAULT_TACTICAL = listOf(
            HotkeyDockButton("end_turn", "End", 0x20, "tactical"),
            HotkeyDockButton("wait", "Wait", 0x0D, "tactical"),
            HotkeyDockButton("bags", "Bags", 0x49, "tactical"),
            HotkeyDockButton("center", "Cam", 0x43, "tactical"),
            HotkeyDockButton("elev", "Elev", 0x54, "tactical"),
            HotkeyDockButton("block", "Tile", 0x42, "tactical"),
        )
        val DEFAULT_WORLD = listOf(
            HotkeyDockButton("pause", "Pause", 0x20, "world"),
            HotkeyDockButton("spd1", "1x", 0x31, "world"),
            HotkeyDockButton("spd2", "2x", 0x32, "world"),
            HotkeyDockButton("camp", "Camp", 0x54, "world"),
            HotkeyDockButton("roster", "Bros", 0x43, "world"),
            HotkeyDockButton("qsave", "F5", 0x74, "world"),
        )
    }
}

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
    onOpenSoftKeyboard: () -> Unit,
    onDismiss: () -> Unit,
    onExitToLauncher: () -> Unit,
) {
    var selectedTab by remember { mutableIntStateOf(0) }
    val tabs = listOf("Picture", "Controls", "Audio", "Session")

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(Color(0x88000000))
            .clickable(onClick = onDismiss),
    ) {
        Surface(
            color = IronBg,
            shape = RoundedCornerShape(topStart = 16.dp, bottomStart = 16.dp),
            modifier = Modifier
                .align(Alignment.CenterEnd)
                .fillMaxHeight()
                .width(360.dp)
                .clickable(enabled = false) {},
        ) {
            Column(modifier = Modifier.padding(16.dp)) {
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
                            valueRange = 0.75f..1.50f,
                        )
                        Spacer(Modifier.height(8.dp))
                        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                            Text("30 FPS Battery Saver", color = BoneText, modifier = Modifier.weight(1f))
                            Switch(
                                checked = state.fpsCap == 30,
                                onCheckedChange = { onUpdate(state.copy(fpsCap = if (it) 30 else 60)) },
                            )
                        }
                    }
                    1 -> { // Controls
                        Text("Hover Tooltip Hold: ${state.hoverHoldMs} ms", color = BoneText)
                        Slider(
                            value = state.hoverHoldMs.toFloat(),
                            onValueChange = { onUpdate(state.copy(hoverHoldMs = it.roundToInt())) },
                            valueRange = 150f..400f,
                        )
                        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                            Text("Combat/World Hotkey Dock", color = BoneText, modifier = Modifier.weight(1f))
                            Switch(
                                checked = state.showHotkeyDock,
                                onCheckedChange = { onUpdate(state.copy(showHotkeyDock = it)) },
                            )
                        }
                        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                            Text("Right-Click Tap Mode", color = BoneText, modifier = Modifier.weight(1f))
                            Switch(
                                checked = state.rightClickMode,
                                onCheckedChange = { onUpdate(state.copy(rightClickMode = it)) },
                            )
                        }
                        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                            Text("Virtual Trackpad Cursor", color = BoneText, modifier = Modifier.weight(1f))
                            Switch(
                                checked = state.virtualTrackpad,
                                onCheckedChange = { onUpdate(state.copy(virtualTrackpad = it)) },
                            )
                        }
                        Spacer(Modifier.height(8.dp))
                        OutlinedButton(onClick = onOpenSoftKeyboard, modifier = Modifier.fillMaxWidth()) {
                            Text("Open In-Game Keyboard", color = GoldAccent)
                        }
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
