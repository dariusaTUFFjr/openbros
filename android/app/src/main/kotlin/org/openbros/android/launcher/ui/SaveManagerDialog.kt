package org.openbros.android.launcher.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import org.openbros.android.launcher.SaveBackupEntry
import org.openbros.android.launcher.SaveSlotEntry

/**
 * Battle Brothers Save Manager & Ironman Crash-Backup Recovery Dialog
 * (ported from OpenWSE2 `SaveManagerDialog.kt`).
 */
@Composable
fun SaveManagerDialog(
    saves: List<SaveSlotEntry>,
    statusMessage: String,
    mirrorConfigured: Boolean,
    onImportSave: () -> Unit,
    onExportSave: (SaveSlotEntry) -> Unit,
    onRestoreBackup: (SaveSlotEntry, SaveBackupEntry) -> Unit,
    onDeleteSlot: (SaveSlotEntry) -> Unit,
    onSyncMirror: () -> Unit,
    onDismiss: () -> Unit
) {
    val colors = LocalObsColors.current
    Dialog(onDismissRequest = onDismiss) {
        Surface(
            modifier = Modifier
                .fillMaxWidth()
                .obsDialogGamepadKeys(onDismiss),
            shape = RoundedCornerShape(16.dp),
            color = colors.surface
        ) {
            Column(
                modifier = Modifier.padding(18.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text(
                        "Save Manager & Ironman Backups",
                        style = MaterialTheme.typography.titleMedium,
                        color = colors.accent,
                        fontWeight = FontWeight.Bold
                    )
                    OutlinedButton(onClick = onDismiss) { Text("Close") }
                }

                if (statusMessage.isNotBlank()) {
                    Text(
                        statusMessage,
                        color = colors.ok,
                        style = MaterialTheme.typography.bodySmall
                    )
                }

                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Button(
                        onClick = onImportSave,
                        colors = ButtonDefaults.buttonColors(containerColor = colors.accent)
                    ) {
                        Text("Import PC .sav", color = Color(0xFF1A1407))
                    }
                    if (mirrorConfigured) {
                        OutlinedButton(onClick = onSyncMirror) {
                            Text("Sync Mirror Now")
                        }
                    }
                }

                if (saves.isEmpty()) {
                    Text(
                        "No Battle Brothers saves found in Documents/Battle Brothers/savegames yet.",
                        color = colors.textSecondary,
                        style = MaterialTheme.typography.bodyMedium
                    )
                } else {
                    LazyColumn(
                        modifier = Modifier
                            .fillMaxWidth()
                            .heightIn(max = 360.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        items(saves, key = { it.fileName }) { slot ->
                            Column(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .background(colors.surfaceHigh, RoundedCornerShape(10.dp))
                                    .border(1.dp, colors.border, RoundedCornerShape(10.dp))
                                    .padding(12.dp),
                                verticalArrangement = Arrangement.spacedBy(6.dp)
                            ) {
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.SpaceBetween
                                ) {
                                    Text(
                                        text = slot.header.companyName.ifBlank { slot.fileName } +
                                            if (slot.deleted) " (Deleted)" else "",
                                        color = colors.textPrimary,
                                        fontWeight = FontWeight.SemiBold
                                    )
                                    if (slot.header.ironman) {
                                        Text(
                                            "IRONMAN",
                                            color = colors.accent,
                                            style = MaterialTheme.typography.labelSmall,
                                            fontWeight = FontWeight.Bold
                                        )
                                    }
                                }
                                Text(
                                    text = "${slot.fileName} • Day ${slot.header.day} • ${slot.sizeBytes / 1024} KB",
                                    color = colors.textSecondary,
                                    style = MaterialTheme.typography.bodySmall
                                )
                                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                    if (!slot.deleted) {
                                        OutlinedButton(onClick = { onExportSave(slot) }) {
                                            Text("Export")
                                        }
                                        OutlinedButton(onClick = { onDeleteSlot(slot) }) {
                                            Text("Delete", color = colors.danger)
                                        }
                                    }
                                    slot.backups.firstOrNull()?.let { latestBak ->
                                        Button(
                                            onClick = { onRestoreBackup(slot, latestBak) },
                                            colors = ButtonDefaults.buttonColors(containerColor = colors.accentDim)
                                        ) {
                                            Text("Restore .bak${latestBak.backupIndex}")
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                Spacer(Modifier.height(2.dp))
            }
        }
    }
}
