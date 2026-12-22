package org.openbros.android.launcher.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import org.openbros.android.launcher.SaveBackupEntry
import org.openbros.android.launcher.SaveSlotEntry

/** Saves and their crash backups: import, export, delete, restore. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun SaveGamesPage(
    saves: List<SaveSlotEntry>,
    statusMessage: String,
    mirrorConfigured: Boolean,
    onImportSave: () -> Unit,
    onExportSave: (SaveSlotEntry) -> Unit,
    onRestoreBackup: (SaveSlotEntry, SaveBackupEntry) -> Unit,
    onDeleteSlot: (SaveSlotEntry) -> Unit,
    onSyncMirror: () -> Unit
) {
    val colors = LocalObsColors.current
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        item(key = "actions") {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    SmallButton("Import Save", onImportSave)
                    if (mirrorConfigured) SmallButton("Sync Copy Now", onSyncMirror)
                }
                if (statusMessage.isNotBlank()) {
                    Text(statusMessage, color = colors.ok, style = MaterialTheme.typography.bodySmall)
                }
                if (saves.isEmpty()) {
                    Text("No saves yet. Import one from your PC or start a campaign.", color = colors.textSecondary)
                }
            }
        }
        items(saves, key = { "save/${it.fileName}" }) { slot ->
            MenuCard(Modifier.fillMaxWidth().animateItem()) {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                    Text(
                        text = slot.header.companyName.ifBlank { slot.fileName } + if (slot.deleted) " (deleted)" else "",
                        color = colors.accent,
                        style = MaterialTheme.typography.titleMedium,
                        modifier = Modifier.weight(1f).padding(end = 8.dp)
                    )
                    if (slot.header.ironman) {
                        Text("Ironman", color = colors.danger, style = MaterialTheme.typography.labelMedium)
                    }
                }
                Text(
                    text = (if (slot.header.companyName.isBlank()) "" else "${slot.fileName} • Day ${slot.header.day} • ") +
                        "${slot.sizeBytes / 1024} KB",
                    color = colors.textSecondary,
                    style = MaterialTheme.typography.bodySmall
                )
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (!slot.deleted) {
                        SmallButton("Export", { onExportSave(slot) })
                        SmallButton("Delete", { onDeleteSlot(slot) })
                    }
                    slot.backups.firstOrNull()?.let { backup ->
                        SmallButton("Restore Backup ${backup.backupIndex}", { onRestoreBackup(slot, backup) })
                    }
                }
            }
        }
    }
}
