package org.openbros.android

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.view.KeyEvent as AndroidKeyEvent
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationRail
import androidx.compose.material3.NavigationRailItem
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import org.openbros.android.launcher.BBConfigCodec
import org.openbros.android.launcher.BBDlcStatus
import org.openbros.android.launcher.BBModEntry
import org.openbros.android.launcher.BBModManager
import org.openbros.android.launcher.OpenBrosConfig
import org.openbros.android.launcher.PreparedZipVerifier
import org.openbros.android.launcher.SaveManager
import org.openbros.android.launcher.SaveSlotEntry
import org.openbros.android.launcher.UserStorage
import androidx.documentfile.provider.DocumentFile
import android.os.Handler
import android.os.Looper
import org.openbros.android.launcher.ui.LauncherFocusBridge
import org.openbros.android.launcher.ui.LauncherGamepadKeys
import org.openbros.android.launcher.ui.LocalObsColors
import org.openbros.android.launcher.ui.OpenBrosTheme
import org.openbros.android.launcher.ui.ProgressiveDisclosureCard
import org.openbros.android.launcher.ui.SaveManagerDialog
import org.openbros.android.launcher.ui.isControllerConnected
import org.openbros.android.launcher.ui.obsFocusRing
import java.io.File

private enum class LauncherTab(val label: String, val badge: String) {
    HOME("Home", "⚔"),
    MODS("Mods", "📦"),
    SETTINGS("Settings", "⚙"),
    ADVANCED("Advanced", "🛠")
}

/**
 * Full Standalone Adaptive Jetpack Compose Launcher for OpenBros (M6).
 *
 * Parity with OpenWSE2:
 *  - 4-tab layout: Home, Mods, Settings, Advanced
 *  - Adaptive navigation: Bottom bar on phones, Side NavigationRail on tablets/landscape (>= 600dp)
 *  - Dynamic hero banner art extracted from active mods / data_001.dat
 *  - Play + Resume Last Save + Active Mod Pack + Official DLC detection (data_001..010.dat)
 *  - Non-destructive `data/<mod>.zip` mod hide-list toggles + named mod profiles (Vanilla/Legends/Reforged)
 *  - Ironman-safe Save Manager + PC<->Android SAF export/import + Auto-Sync SAF Mirror
 *  - Simple vs Detailed `ProgressiveDisclosureCard` settings + 9-language selector
 *  - SAF read-through cache & recompiled ARM64 `.so` cache inspection + one-tap clear
 *  - Full controller A/B/D-pad focus ring navigation
 */
class OpenBrosLauncherActivity : ComponentActivity() {

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    override fun dispatchKeyEvent(event: AndroidKeyEvent): Boolean {
        if (!LauncherFocusBridge.capturingRawInput) {
            val translated = LauncherGamepadKeys.translate(event)
            if (translated != null) {
                return super.dispatchKeyEvent(translated)
            }
        }
        return super.dispatchKeyEvent(event)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            OpenBrosTheme {
                OpenBrosLauncherScreen(
                    context = this,
                    onLaunchGame = { cfg, resumeSaveName ->
                        val intent = Intent(this, RecompGameActivity::class.java).apply {
                            putExtra("profile", cfg.activeProfile)
                            putExtra("ui_scale_percent", cfg.uiScalePercent)
                            putExtra("aspect_mode", cfg.aspectMode)
                            putExtra("fps_cap", cfg.fpsCap)
                            putExtra("combat_haptics", cfg.combatHaptics)
                            putExtra("ironman_crash_backup", cfg.ironmanCrashBackup)
                            putExtra("install_tree_uri", cfg.installTreeUri)
                            if (resumeSaveName != null) {
                                putExtra("resume_save", resumeSaveName)
                            }
                        }
                        startActivity(intent)
                    }
                )
            }
        }
    }
}

@Composable
private fun OpenBrosLauncherScreen(
    context: Context,
    onLaunchGame: (OpenBrosConfig, String?) -> Unit
) {
    val colors = LocalObsColors.current
    var tab by remember { mutableStateOf(LauncherTab.HOME) }
    var config by remember { mutableStateOf(BBConfigCodec.load(context)) }
    var refreshTick by remember { mutableIntStateOf(0) }
    var showSaveDialog by remember { mutableStateOf(false) }
    var saveDialogStatus by remember { mutableStateOf("") }
    var prepStatus by remember { mutableStateOf("") }
    var exportPendingSave by remember { mutableStateOf<SaveSlotEntry?>(null) }
    var selectedLangTag by remember { mutableStateOf(AppLanguage.getTag(context)) }

    val installDir = remember(config.installTreeUri) {
        File(context.filesDir, "bb/install")
    }
    val hasGogBinaries = remember(installDir, refreshTick) {
        val w = File(installDir, "win32")
        File(w, "BattleBrothers.exe").isFile &&
            File(w, "msvcp140.dll").isFile &&
            File(w, "vcruntime140.dll").isFile
    }
    val arm64BatchCount = remember(refreshTick) {
        val dir = UserStorage.recompSoCacheDir(context.filesDir)
        dir.listFiles()?.count { it.isFile && it.name.endsWith(".so") } ?: 0
    }
    val dlcs: List<BBDlcStatus> = remember(installDir, refreshTick) {
        BBModManager.detectOfficialDlcs(installDir)
    }
    val mods: List<BBModEntry> = remember(installDir, config.activeProfile, refreshTick) {
        BBModManager.scanMods(installDir, context.filesDir, config.activeProfile)
    }
    val saves: List<SaveSlotEntry> = remember(refreshTick) {
        SaveManager.listSaves(context.filesDir)
    }
    val latestSave = remember(saves) { saves.firstOrNull { !it.deleted } }
    val heroBanner = remember(installDir, mods) {
        BBModManager.extractBannerArt(installDir, mods)
    }

    val mainHandler = remember { Handler(Looper.getMainLooper()) }

    val pickInstallFolder = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) {
            runCatching {
                context.contentResolver.takePersistableUriPermission(
                    uri,
                    Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                )
            }
            config = config.copy(installTreeUri = uri.toString())
            BBConfigCodec.save(context, config)
            prepStatus = "Syncing Battle Brothers folder into local storage..."
            Thread {
                val msg = syncSafInstallFolder(context, uri, installDir)
                mainHandler.post {
                    prepStatus = msg
                    ++refreshTick
                }
            }.start()
        }
    }

    val importPreparedZip = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            prepStatus = "Verifying & extracting openbros-prepared.zip..."
            Thread {
                val res = runCatching {
                    context.contentResolver.openInputStream(uri)?.use { stream ->
                        PreparedZipVerifier.verifyAndExtract(
                            zipStream = stream,
                            soDir = UserStorage.recompSoCacheDir(context.filesDir),
                            pgoProfileDest = UserStorage.pgoProfileFile(context.filesDir)
                        )
                    }
                }.getOrNull()
                val msg = when {
                    res == null -> "Could not open selected ZIP file."
                    res.ok -> "Imported ${res.partsImported} verified ARM64 batch(es)!"
                    else -> "Import failed: ${res.error}"
                }
                mainHandler.post {
                    prepStatus = msg
                    ++refreshTick
                }
            }.start()
        }
    }

    val pickMirrorFolder = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) {
            runCatching {
                context.contentResolver.takePersistableUriPermission(
                    uri,
                    Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                )
            }
            SaveManager.resetMirrorSyncState(context)
            config = config.copy(saveMirrorTreeUri = uri.toString())
            BBConfigCodec.save(context, config)
            ++refreshTick
        }
    }

    val importSaveLauncher = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            val name = uri.lastPathSegment?.substringAfterLast('/') ?: "imported_company.sav"
            val (_, msg) = SaveManager.importSaveFromUri(context, uri, context.filesDir, name)
            saveDialogStatus = msg
            ++refreshTick
        }
    }

    val exportSaveLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/octet-stream")
    ) { uri ->
        val slot = exportPendingSave
        if (uri != null && slot != null) {
            val (_, msg) = SaveManager.exportSaveToUri(context, slot.file, uri)
            saveDialogStatus = msg
        }
        exportPendingSave = null
    }

    fun updateConfig(next: OpenBrosConfig) {
        config = next
        BBConfigCodec.save(context, next)
    }

    if (showSaveDialog) {
        SaveManagerDialog(
            saves = saves,
            statusMessage = saveDialogStatus,
            mirrorConfigured = config.saveMirrorTreeUri.isNotBlank(),
            onImportSave = { importSaveLauncher.launch(arrayOf("*/*")) },
            onExportSave = { slot ->
                exportPendingSave = slot
                exportSaveLauncher.launch(slot.fileName)
            },
            onRestoreBackup = { slot, bak ->
                val (_, msg) = SaveManager.restoreBackup(bak.file, slot.file)
                saveDialogStatus = msg
                ++refreshTick
            },
            onDeleteSlot = { slot ->
                val ok = SaveManager.deleteSlotKeepingBackup(slot.file)
                saveDialogStatus = if (ok) "Deleted ${slot.fileName} (kept .bak1)" else "Delete failed"
                ++refreshTick
            },
            onSyncMirror = {
                if (config.saveMirrorTreeUri.isNotBlank()) {
                    val (_, msg) = SaveManager.syncSavesToMirror(
                        context, context.filesDir, Uri.parse(config.saveMirrorTreeUri)
                    )
                    saveDialogStatus = msg
                }
            },
            onDismiss = { showSaveDialog = false }
        )
    }

    BoxWithConstraints(
        modifier = Modifier
            .fillMaxSize()
            .background(colors.bg)
    ) {
        val useRail = maxWidth >= 600.dp

        @Composable
        fun TabBody(modifier: Modifier = Modifier) {
            when (tab) {
                LauncherTab.HOME -> HomeTab(
                    modifier = modifier,
                    config = config,
                    dlcs = dlcs,
                    mods = mods,
                    latestSave = latestSave,
                    heroBanner = heroBanner,
                    hasGogBinaries = hasGogBinaries,
                    arm64BatchCount = arm64BatchCount,
                    prepStatus = prepStatus,
                    onPlay = { onLaunchGame(config, null) },
                    onResume = { latestSave?.let { onLaunchGame(config, it.fileName) } },
                    onPickInstall = { pickInstallFolder.launch(null) },
                    onImportPreparedZip = { importPreparedZip.launch(arrayOf("application/zip", "*/*")) },
                    onOpenSaves = { showSaveDialog = true },
                    onSelectProfile = { profile ->
                        updateConfig(config.copy(activeProfile = profile))
                        ++refreshTick
                    }
                )
                LauncherTab.MODS -> ModsTab(
                    modifier = modifier,
                    config = config,
                    dlcs = dlcs,
                    mods = mods,
                    onSelectProfile = { profile ->
                        updateConfig(config.copy(activeProfile = profile))
                        ++refreshTick
                    },
                    onToggleMod = { mod, enabled ->
                        BBModManager.toggleMod(context.filesDir, config.activeProfile, mod.fileName, enabled)
                        ++refreshTick
                    }
                )
                LauncherTab.SETTINGS -> SettingsTab(
                    modifier = modifier,
                    config = config,
                    selectedLangTag = selectedLangTag,
                    onConfigChange = ::updateConfig,
                    onLanguageChange = { tag ->
                        AppLanguage.setTag(context, tag)
                        selectedLangTag = tag
                    },
                    onPickMirror = { pickMirrorFolder.launch(null) }
                )
                LauncherTab.ADVANCED -> AdvancedTab(
                    modifier = modifier,
                    context = context,
                    refreshTick = refreshTick,
                    onOpenSaves = { showSaveDialog = true },
                    onCleared = { ++refreshTick }
                )
            }
        }

        if (useRail) {
            Row(modifier = Modifier.fillMaxSize()) {
                NavigationRail(
                    containerColor = colors.surface,
                    modifier = Modifier.fillMaxHeight()
                ) {
                    Spacer(Modifier.height(12.dp))
                    LauncherTab.entries.forEach { item ->
                        NavigationRailItem(
                            selected = tab == item,
                            onClick = { tab = item },
                            icon = { Text(item.badge) },
                            label = { Text(item.label) }
                        )
                    }
                }
                TabBody(modifier = Modifier.weight(1f).fillMaxHeight())
            }
        } else {
            Scaffold(
                containerColor = colors.bg,
                bottomBar = {
                    NavigationBar(containerColor = colors.surface) {
                        LauncherTab.entries.forEach { item ->
                            NavigationBarItem(
                                selected = tab == item,
                                onClick = { tab = item },
                                icon = { Text(item.badge) },
                                label = { Text(item.label) }
                            )
                        }
                    }
                }
            ) { innerPadding ->
                TabBody(modifier = Modifier.fillMaxSize().padding(innerPadding))
            }
        }
    }
}

@Composable
private fun HomeTab(
    modifier: Modifier,
    config: OpenBrosConfig,
    dlcs: List<BBDlcStatus>,
    mods: List<BBModEntry>,
    latestSave: SaveSlotEntry?,
    heroBanner: android.graphics.Bitmap?,
    hasGogBinaries: Boolean,
    arm64BatchCount: Int,
    prepStatus: String,
    onPlay: () -> Unit,
    onResume: () -> Unit,
    onPickInstall: () -> Unit,
    onImportPreparedZip: () -> Unit,
    onOpenSaves: () -> Unit,
    onSelectProfile: (String) -> Unit
) {
    val colors = LocalObsColors.current
    val installedDlcCount = dlcs.count { it.installed }
    val enabledModCount = mods.count { it.enabled }
    val controllerReady = remember { isControllerConnected() }

    LazyColumn(
        modifier = modifier.padding(18.dp),
        verticalArrangement = Arrangement.spacedBy(14.dp)
    ) {
        item {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(170.dp)
                    .clip(RoundedCornerShape(16.dp))
                    .background(colors.surfaceHigh)
                    .border(1.dp, colors.accentDim, RoundedCornerShape(16.dp))
            ) {
                if (heroBanner != null) {
                    Image(
                        bitmap = heroBanner.asImageBitmap(),
                        contentDescription = "Battle Brothers Banner",
                        contentScale = ContentScale.Crop,
                        modifier = Modifier.fillMaxSize()
                    )
                }
                Column(
                    modifier = Modifier
                        .fillMaxSize()
                        .background(Color(0x99101318))
                        .padding(16.dp),
                    verticalArrangement = Arrangement.SpaceBetween
                ) {
                    Column {
                        Text(
                            "OPENBROS",
                            color = colors.accent,
                            style = MaterialTheme.typography.headlineSmall,
                            fontWeight = FontWeight.Bold
                        )
                        Text(
                            "Battle Brothers • Native ARM64 Recompilation + GLES 3.2",
                            color = colors.textPrimary,
                            style = MaterialTheme.typography.bodySmall
                        )
                    }
                    Text(
                        text = "Profile: ${config.activeProfile} • $enabledModCount mod(s) active • " +
                            "$installedDlcCount/10 archives • " +
                            if (controllerReady) "Gamepad connected" else "Touch / KB+M ready",
                        color = colors.textSecondary,
                        style = MaterialTheme.typography.bodySmall
                    )
                }
            }
        }

        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Button(
                    onClick = onPlay,
                    modifier = Modifier.weight(1f).obsFocusRing(),
                    colors = ButtonDefaults.buttonColors(containerColor = colors.accent)
                ) {
                    Text("PLAY", color = Color(0xFF1A1407), fontWeight = FontWeight.Bold)
                }
                if (latestSave != null) {
                    OutlinedButton(
                        onClick = onResume,
                        modifier = Modifier.weight(1f).obsFocusRing()
                    ) {
                        Text("Resume Day ${latestSave.header.day}")
                    }
                }
            }
        }

        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                BBModManager.DEFAULT_PROFILES.forEach { profile ->
                    val selected = config.activeProfile.equals(profile, ignoreCase = true)
                    Box(
                        modifier = Modifier
                            .clip(RoundedCornerShape(8.dp))
                            .background(if (selected) colors.accent else colors.surface)
                            .border(1.dp, if (selected) colors.accent else colors.border, RoundedCornerShape(8.dp))
                            .obsFocusRing(RoundedCornerShape(8.dp))
                            .clickable { onSelectProfile(profile) }
                            .padding(horizontal = 12.dp, vertical = 8.dp)
                    ) {
                        Text(
                            profile,
                            color = if (selected) Color(0xFF1A1407) else colors.textPrimary,
                            style = MaterialTheme.typography.labelMedium,
                            fontWeight = FontWeight.SemiBold
                        )
                    }
                }
            }
        }

        item {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(10.dp))
                    .background(colors.surface)
                    .border(1.dp, colors.border, RoundedCornerShape(10.dp))
                    .padding(12.dp)
            ) {
                Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(
                        text = "GOG Binaries: ${if (hasGogBinaries) "Ready" else "Not imported"} • " +
                            "ARM64 Cache: $arm64BatchCount batch(es)",
                        color = if (hasGogBinaries && arm64BatchCount > 0) colors.accent else colors.textSecondary,
                        style = MaterialTheme.typography.bodySmall,
                        fontWeight = FontWeight.Medium
                    )
                    if (prepStatus.isNotBlank()) {
                        Text(prepStatus, color = colors.textPrimary, style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
        }

        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                OutlinedButton(
                    onClick = onPickInstall,
                    modifier = Modifier.weight(1f).obsFocusRing()
                ) {
                    Text(if (config.installTreeUri.isBlank()) "Select GOG Folder" else "Resync Folder")
                }
                OutlinedButton(
                    onClick = onImportPreparedZip,
                    modifier = Modifier.weight(1f).obsFocusRing()
                ) {
                    Text("Import ARM64 Zip")
                }
                OutlinedButton(
                    onClick = onOpenSaves,
                    modifier = Modifier.weight(1f).obsFocusRing()
                ) {
                    Text("Saves")
                }
            }
        }
    }
}

private fun syncSafInstallFolder(context: Context, treeUri: Uri, destInstallDir: File): String {
    return runCatching {
        val root = DocumentFile.fromTreeUri(context, treeUri)
            ?: return "Could not access selected SAF folder."
        val win32Src = root.findFile("win32")
        val dataSrc = root.findFile("data")
        var copied = 0
        val buf = ByteArray(1 shl 16)

        fun copyDocFile(src: DocumentFile, dst: File) {
            if (dst.isFile && src.length() > 0L && dst.length() == src.length()) return
            dst.parentFile?.mkdirs()
            context.contentResolver.openInputStream(src.uri)?.use { input ->
                dst.outputStream().use { out ->
                    while (true) {
                        val n = input.read(buf)
                        if (n <= 0) break
                        out.write(buf, 0, n)
                    }
                }
            }
            ++copied
        }

        if (win32Src != null && win32Src.isDirectory) {
            val wanted = setOf("battlebrothers.exe", "msvcp140.dll", "vcruntime140.dll")
            for (child in win32Src.listFiles()) {
                val name = child.name ?: continue
                if (child.isFile && name.lowercase() in wanted) {
                    copyDocFile(child, File(destInstallDir, "win32/$name"))
                }
            }
        }
        if (dataSrc != null && dataSrc.isDirectory) {
            for (child in dataSrc.listFiles()) {
                val name = child.name ?: continue
                val lower = name.lowercase()
                if (child.isFile && (lower.endsWith(".dat") || lower.endsWith(".zip"))) {
                    copyDocFile(child, File(destInstallDir, "data/$name"))
                }
            }
        }
        "Synced Battle Brothers folder ($copied new/updated file(s))."
    }.getOrElse { t ->
        "SAF sync error: ${t.message ?: t.javaClass.simpleName}"
    }
}

@Composable
private fun ModsTab(
    modifier: Modifier,
    config: OpenBrosConfig,
    dlcs: List<BBDlcStatus>,
    mods: List<BBModEntry>,
    onSelectProfile: (String) -> Unit,
    onToggleMod: (BBModEntry, Boolean) -> Unit
) {
    val colors = LocalObsColors.current
    LazyColumn(
        modifier = modifier.padding(18.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        item {
            Text(
                "Mods & Official DLCs",
                style = MaterialTheme.typography.titleLarge,
                color = colors.accent,
                fontWeight = FontWeight.Bold
            )
            Text(
                "Non-destructive VFS hide-list: toggling off a data/*.zip mod hides it from PhysFS without deleting or moving your files.",
                color = colors.textSecondary,
                style = MaterialTheme.typography.bodySmall
            )
        }

        item {
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                BBModManager.DEFAULT_PROFILES.forEach { profile ->
                    val selected = config.activeProfile.equals(profile, ignoreCase = true)
                    OutlinedButton(onClick = { onSelectProfile(profile) }) {
                        Text(if (selected) "✓ $profile" else profile)
                    }
                }
            }
        }

        item {
            ProgressiveDisclosureCard(
                title = "Official DLCs (${dlcs.count { it.installed }} / ${dlcs.size})",
                summary = "Detected DRM-free GOG data_001.dat..data_010.dat archives"
            ) {
                dlcs.forEach { dlc ->
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Text("${dlc.displayName} (${dlc.archiveName})", color = colors.textPrimary)
                        Text(
                            if (dlc.installed) "Installed" else "Missing",
                            color = if (dlc.installed) colors.ok else colors.textSecondary
                        )
                    }
                }
            }
        }

        if (mods.isEmpty()) {
            item {
                Text(
                    "No community data/*.zip mods detected yet. Drop mod_hooks, MSU, Legends, or QoL .zip files into data/.",
                    color = colors.textSecondary
                )
            }
        } else {
            items(mods, key = { it.fileName }) { mod ->
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(10.dp))
                        .background(colors.surface)
                        .border(1.dp, colors.border, RoundedCornerShape(10.dp))
                        .padding(horizontal = 14.dp, vertical = 10.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            mod.displayName + if (mod.isFramework) " [Framework]" else "",
                            color = colors.textPrimary,
                            fontWeight = FontWeight.Medium
                        )
                        Text(
                            "${mod.fileName} • ${mod.sizeBytes / 1024} KB",
                            color = colors.textSecondary,
                            style = MaterialTheme.typography.bodySmall
                        )
                    }
                    Switch(
                        checked = mod.enabled,
                        enabled = !config.activeProfile.equals("Vanilla", ignoreCase = true),
                        onCheckedChange = { onToggleMod(mod, it) }
                    )
                }
            }
        }
    }
}

@Composable
private fun SettingsTab(
    modifier: Modifier,
    config: OpenBrosConfig,
    selectedLangTag: String,
    onConfigChange: (OpenBrosConfig) -> Unit,
    onLanguageChange: (String) -> Unit,
    onPickMirror: () -> Unit
) {
    val colors = LocalObsColors.current
    LazyColumn(
        modifier = modifier.padding(18.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        item {
            Text(
                "Settings",
                style = MaterialTheme.typography.titleLarge,
                color = colors.accent,
                fontWeight = FontWeight.Bold
            )
        }

        item {
            ProgressiveDisclosureCard(
                title = "Display, Widescreen Aspect & UI Scale",
                summary = "Aspect: ${config.aspectMode} • Coherent UI: ${config.uiScalePercent}% • FPS: ${if (config.fpsCap == 0) "Uncapped" else config.fpsCap}",
                initiallyExpanded = true
            ) {
                Text("Coherent UI Scale: ${config.uiScalePercent}%", color = colors.textPrimary)
                Slider(
                    value = config.uiScalePercent.toFloat(),
                    onValueChange = { onConfigChange(config.copy(uiScalePercent = it.toInt())) },
                    valueRange = 100f..175f
                )
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    listOf(30, 60, 0).forEach { cap ->
                        OutlinedButton(onClick = { onConfigChange(config.copy(fpsCap = cap)) }) {
                            val lbl = if (cap == 0) "Uncapped" else "${cap} FPS"
                            Text(if (config.fpsCap == cap) "✓ $lbl" else lbl)
                        }
                    }
                }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text("Auto-Scale to Device Aspect Ratio", color = colors.textPrimary)
                    Switch(
                        checked = config.aspectMode == "auto_widescreen",
                        onCheckedChange = {
                            onConfigChange(config.copy(aspectMode = if (it) "auto_widescreen" else "fit_16_9"))
                        }
                    )
                }
            }
        }

        item {
            ProgressiveDisclosureCard(
                title = "Input, Haptics & Ironman Safety",
                summary = "Combat haptics: ${if (config.combatHaptics) "On" else "Off"} • Ironman crash backup: ${if (config.ironmanCrashBackup) "On" else "Off"}"
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text("Combat Sound-Driven Haptics", color = colors.textPrimary)
                    Switch(
                        checked = config.combatHaptics,
                        onCheckedChange = { onConfigChange(config.copy(combatHaptics = it)) }
                    )
                }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text("Crash-Safe Ironman Auto-Backup (.bak1..3)", color = colors.textPrimary)
                    Switch(
                        checked = config.ironmanCrashBackup,
                        onCheckedChange = { onConfigChange(config.copy(ironmanCrashBackup = it)) }
                    )
                }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Text("Show Combat Hotkey Dock", color = colors.textPrimary)
                    Switch(
                        checked = config.showCombatHotkeyDock,
                        onCheckedChange = { onConfigChange(config.copy(showCombatHotkeyDock = it)) }
                    )
                }
                OutlinedButton(onClick = onPickMirror) {
                    Text(if (config.saveMirrorTreeUri.isBlank()) "Configure Auto-Sync SAF Save Mirror" else "Change SAF Save Mirror Folder")
                }
            }
        }

        item {
            ProgressiveDisclosureCard(
                title = "App Language",
                summary = AppLanguage.OPTIONS.firstOrNull { it.tag == selectedLangTag }?.let {
                    AppLanguage.optionLabel(it)
                } ?: "System default"
            ) {
                AppLanguage.OPTIONS.forEach { opt ->
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { onLanguageChange(opt.tag) }
                            .padding(vertical = 6.dp),
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Text(AppLanguage.optionLabel(opt), color = colors.textPrimary)
                        if (selectedLangTag == opt.tag) {
                            Text("✓", color = colors.accent, fontWeight = FontWeight.Bold)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun AdvancedTab(
    modifier: Modifier,
    context: Context,
    refreshTick: Int,
    onOpenSaves: () -> Unit,
    onCleared: () -> Unit
) {
    val colors = LocalObsColors.current
    val safCacheBytes = remember(refreshTick) {
        UserStorage.dirSizeBytes(UserStorage.safCacheDir(context.filesDir))
    }
    val soCacheBytes = remember(refreshTick) {
        UserStorage.dirSizeBytes(UserStorage.recompSoCacheDir(context.filesDir))
    }
    val backupBytes = remember(refreshTick) {
        SaveManager.backupBytesUsed(context.filesDir)
    }

    LazyColumn(
        modifier = modifier.padding(18.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        item {
            Text(
                "Storage, Caches & Diagnostics",
                style = MaterialTheme.typography.titleLarge,
                color = colors.accent,
                fontWeight = FontWeight.Bold
            )
        }
        item {
            CacheActionRow(
                title = "SAF Read-Through Asset Cache",
                detail = "${safCacheBytes / (1024 * 1024)} MB cached in filesDir/recomp/cache/saf_vfs",
                buttonLabel = "Clear",
                onClick = {
                    UserStorage.clearDirContents(UserStorage.safCacheDir(context.filesDir))
                    onCleared()
                }
            )
        }
        item {
            CacheActionRow(
                title = "Recompiled ARM64 .so Cache",
                detail = "${soCacheBytes / (1024 * 1024)} MB in filesDir/recomp/cache/arm64_so",
                buttonLabel = "Clear",
                onClick = {
                    UserStorage.clearDirContents(UserStorage.recompSoCacheDir(context.filesDir))
                    onCleared()
                }
            )
        }
        item {
            CacheActionRow(
                title = "Ironman & Save Rolling Backups (.bak1..3)",
                detail = "${backupBytes / 1024} KB under Documents/Battle Brothers/savegames",
                buttonLabel = "Clear Backups",
                onClick = {
                    SaveManager.clearAllBackups(context.filesDir)
                    onCleared()
                }
            )
        }
        item {
            OutlinedButton(onClick = onOpenSaves, modifier = Modifier.fillMaxWidth()) {
                Text("Open Save Manager")
            }
        }
    }
}

@Composable
private fun CacheActionRow(
    title: String,
    detail: String,
    buttonLabel: String,
    onClick: () -> Unit
) {
    val colors = LocalObsColors.current
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(10.dp))
            .background(colors.surface)
            .border(1.dp, colors.border, RoundedCornerShape(10.dp))
            .padding(14.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween
    ) {
        Column(modifier = Modifier.weight(1f)) {
            Text(title, color = colors.textPrimary, fontWeight = FontWeight.SemiBold)
            Text(detail, color = colors.textSecondary, style = MaterialTheme.typography.bodySmall)
        }
        Spacer(Modifier.width(12.dp))
        OutlinedButton(onClick = onClick) { Text(buttonLabel) }
    }
}
