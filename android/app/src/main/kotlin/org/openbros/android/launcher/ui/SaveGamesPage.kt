package org.openbros.android.launcher.ui

import android.text.format.DateUtils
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
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import org.openbros.android.launcher.BBModManager
import org.openbros.android.launcher.SaveBackupEntry
import org.openbros.android.launcher.SaveSlotEntry

private val DIFFICULTIES = listOf("Beginner", "Veteran", "Expert", "Legendary")

internal fun SaveSlotEntry.details(): String =
    listOfNotNull("Day ${header.day}", DIFFICULTIES.getOrNull(header.difficulty)).joinToString(" • ")

internal fun SaveSlotEntry.title(): String = header.companyName.ifBlank { fileName.removeSuffix(".sav") }

/** The saves below the name of the profile that has their mods, in the order of the profiles. Newest first in each. */
internal fun LazyListScope.savesByProfile(saves: List<SaveSlotEntry>, slot: @Composable (SaveSlotEntry) -> Unit) {
    for (profile in BBModManager.DEFAULT_PROFILES) {
        val here = saves.filter { it.header.valid && it.header.profile == profile }
        section(profile, here, slot)
    }
    section("Other Files", saves.filter { !it.header.valid }, slot)
}

private fun LazyListScope.section(title: String, saves: List<SaveSlotEntry>, slot: @Composable (SaveSlotEntry) -> Unit) {
    if (saves.isEmpty()) return
    item(key = "profile/$title") {
        Text(title, Modifier.padding(top = 6.dp), LocalObsColors.current.accent, style = MaterialTheme.typography.titleLarge)
    }
    items(saves, key = { "save/${it.fileName}" }) { slot(it) }
}

/** Saves and their crash backups: import, export, delete, restore. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun SaveGamesPage(
    saves: List<SaveSlotEntry>,
    statusMessage: String,
    mirrorConfigured: Boolean,
    lastCopiedMs: Long,
    onImportSave: () -> Unit,
    onExportSave: (SaveSlotEntry) -> Unit,
    onExportAll: () -> Unit,
    onRestoreBackup: (SaveSlotEntry, SaveBackupEntry) -> Unit,
    onDeleteSlot: (SaveSlotEntry) -> Unit,
    onSyncMirror: () -> Unit
) {
    val colors = LocalObsColors.current
    val context = LocalContext.current
    fun date(ms: Long) = DateUtils.formatDateTime(
        context, ms, DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_SHOW_TIME or DateUtils.FORMAT_ABBREV_ALL
    )
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        item(key = "actions") {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    SmallButton("Import", onImportSave)
                    if (saves.any { !it.deleted }) SmallButton("Export All", onExportAll)
                    if (mirrorConfigured) SmallButton("Copy To My Folder", onSyncMirror)
                }
                if (statusMessage.isNotBlank()) {
                    Text(statusMessage, color = colors.ok, style = MaterialTheme.typography.bodySmall)
                }
                Text(
                    when {
                        !mirrorConfigured -> "Saves are kept inside the app: uninstalling OpenBros deletes them. " +
                            "Options can copy them to a folder of yours."
                        lastCopiedMs == 0L -> "Not copied to your folder yet."
                        else -> "Last copied to your folder: ${date(lastCopiedMs)}"
                    },
                    color = colors.textSecondary,
                    style = MaterialTheme.typography.bodySmall
                )
                if (saves.isEmpty()) {
                    Text("No saves yet. Import one from your PC or start a campaign.", color = colors.textSecondary)
                }
            }
        }
        savesByProfile(saves) { slot ->
            MenuCard(Modifier.fillMaxWidth()) {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                    Text(
                        text = slot.title() + if (slot.deleted) " (deleted)" else "",
                        color = colors.accent,
                        style = MaterialTheme.typography.titleMedium,
                        modifier = Modifier.weight(1f).padding(end = 8.dp)
                    )
                    if (slot.header.ironman) {
                        Text("Ironman", color = colors.danger, style = MaterialTheme.typography.labelMedium)
                    }
                }
                Text(
                    text = (if (slot.header.valid) "${slot.fileName} • ${slot.details()} • " else "") +
                        (if (slot.deleted) "" else "${slot.sizeBytes / 1024} KB • ") + date(slot.lastModifiedMs),
                    color = colors.textSecondary,
                    style = MaterialTheme.typography.bodySmall
                )
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (!slot.deleted) {
                        SmallButton("Export", { onExportSave(slot) })
                        SmallButton("Delete", { onDeleteSlot(slot) })
                    }
                    slot.backups.forEach { backup ->
                        SmallButton("Restore ${date(backup.lastModifiedMs)}", { onRestoreBackup(slot, backup) })
                    }
                }
            }
        }
    }
}
