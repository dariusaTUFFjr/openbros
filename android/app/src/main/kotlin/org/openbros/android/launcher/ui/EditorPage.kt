package org.openbros.android.launcher.ui

import android.text.format.DateUtils
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import org.openbros.android.launcher.SaveSlotEntry

/** What the player should know before a save is opened. Some of it is a reason not to. */
class EditProblem(val text: String, val stops: Boolean)

/** All saves by profile. One that is tapped starts the game with the mods it needs, and opens in OpenBreditor. */
@Composable
fun EditorPage(
    saves: List<SaveSlotEntry>,
    problemOf: (SaveSlotEntry) -> EditProblem?,
    onEdit: (SaveSlotEntry) -> Unit
) {
    val colors = LocalObsColors.current
    val context = LocalContext.current
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        item(key = "about") {
            Text(
                if (saves.isEmpty()) "No saves yet. Start a campaign first, or import a save."
                else "Choose a company. The game starts with the mods of that save and opens the editor. " +
                    "During a campaign it is also in the game's menu.",
                color = colors.textSecondary,
                style = MaterialTheme.typography.bodySmall
            )
        }
        savesByProfile(saves) { slot ->
            val problem = problemOf(slot)
            MenuCard(Modifier.fillMaxWidth()) {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f).padding(end = 8.dp)) {
                        Text(slot.title(), color = colors.accent, style = MaterialTheme.typography.titleMedium)
                        Text(
                            "${slot.fileName} • ${slot.details()} • " + DateUtils.formatDateTime(
                                context, slot.lastModifiedMs,
                                DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_SHOW_TIME or DateUtils.FORMAT_ABBREV_ALL
                            ),
                            color = colors.textSecondary,
                            style = MaterialTheme.typography.bodySmall
                        )
                        if (problem != null) Text(problem.text, color = colors.danger, style = MaterialTheme.typography.bodySmall)
                    }
                    SmallButton("Edit", { onEdit(slot) }, enabled = problem?.stops != true)
                }
            }
        }
    }
}
