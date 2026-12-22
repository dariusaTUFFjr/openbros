package org.openbros.android

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color as AndroidColor
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.KeyEvent as AndroidKeyEvent
import android.view.WindowInsetsController
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.Crossfade
import androidx.compose.animation.SizeTransform
import androidx.compose.animation.animateContentSize
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.requiredSize
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.coerceIn
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.documentfile.provider.DocumentFile
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.compose.LocalLifecycleOwner
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.openbros.android.launcher.BBConfigCodec
import org.openbros.android.launcher.BBDlcStatus
import org.openbros.android.launcher.BBModEntry
import org.openbros.android.launcher.BBModManager
import org.openbros.android.launcher.OpenBrosConfig
import org.openbros.android.launcher.PreparedZipVerifier
import org.openbros.android.launcher.QuickOptionsStore
import org.openbros.android.launcher.SaveManager
import org.openbros.android.launcher.SaveSlotEntry
import org.openbros.android.launcher.UserStorage
import org.openbros.android.launcher.ui.GameMenuArt
import org.openbros.android.launcher.ui.LauncherFocusBridge
import org.openbros.android.launcher.ui.LauncherGamepadKeys
import org.openbros.android.launcher.ui.LocalGameMenuArt
import org.openbros.android.launcher.ui.LocalObsColors
import org.openbros.android.launcher.ui.MenuBackground
import org.openbros.android.launcher.ui.MenuButton
import org.openbros.android.launcher.ui.MenuCard
import org.openbros.android.launcher.ui.MenuDialog
import org.openbros.android.launcher.ui.MenuIntro
import org.openbros.android.launcher.ui.OpenBrosLogo
import org.openbros.android.launcher.ui.OpenBrosTheme
import org.openbros.android.launcher.ui.ProgressiveDisclosureCard
import org.openbros.android.launcher.ui.SaveGamesPage
import org.openbros.android.launcher.ui.SmallButton
import org.openbros.android.launcher.ui.SwitchRow
import org.openbros.android.launcher.ui.introDrop
import org.openbros.android.launcher.ui.isControllerConnected
import org.openbros.android.launcher.ui.menuBanner
import org.openbros.android.launcher.ui.obsDialogGamepadKeys
import org.openbros.android.launcher.ui.rememberMenuIntro
import java.io.File
import java.io.InputStream
import kotlin.math.roundToInt
import kotlin.random.Random

private class Confirmation(val title: String, val text: String, val button: String, val action: () -> Unit)

private enum class LauncherStage { LOADING, SETUP, MENU }

/** The main menu and the pages its buttons open, in menu order. */
private enum class LauncherPage(val title: String) {
    MENU(""),
    SAVES("Saved Games"),
    MODS("Mods"),
    OPTIONS("Options"),
    FILES("Game Files"),
    STORAGE("Storage")
}

/**
 * The launcher, laid out like Battle Brothers' own main menu: painting, hanging banner, logo and a column
 * of buttons that open wooden dialogs. The pictures and fonts are read at run time from the game copy the
 * player imported ([GameMenuArt]). Until then there is only the setup screen.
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
        enableEdgeToEdge(SystemBarStyle.dark(AndroidColor.TRANSPARENT), SystemBarStyle.dark(AndroidColor.TRANSPARENT))
        setContent {
            OpenBrosLauncherScreen(
                context = this,
                onLaunchGame = { cfg ->
                    val intent = Intent(this, RecompGameActivity::class.java).apply {
                        putExtra("profile", cfg.activeProfile)
                        putExtra("ui_scale_percent", cfg.uiScalePercent)
                        putExtra("aspect_mode", cfg.aspectMode)
                        putExtra("fps_cap", cfg.fpsCap)
                        putExtra("combat_haptics", cfg.combatHaptics)
                        putExtra("ironman_crash_backup", cfg.ironmanCrashBackup)
                        putExtra("show_hotkey_dock", cfg.showCombatHotkeyDock)
                    }
                    startActivity(intent)
                },
                onQuit = { finish() }
            )
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.decorView.windowInsetsController?.let { bars ->
                bars.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                bars.hide(android.view.WindowInsets.Type.systemBars())
            }
        }
    }
}

@Composable
private fun OpenBrosLauncherScreen(
    context: Context,
    onLaunchGame: (OpenBrosConfig) -> Unit,
    onQuit: () -> Unit
) {
    var page by rememberSaveable { mutableStateOf(LauncherPage.MENU) }
    // Where the gamepad focus returns to when a page closes.
    var lastPage by rememberSaveable { mutableStateOf(LauncherPage.MENU) }
    var config by remember { mutableStateOf(BBConfigCodec.load(context)) }
    var refreshTick by remember { mutableIntStateOf(0) }
    var saveDialogStatus by remember { mutableStateOf("") }
    var prepStatus by remember { mutableStateOf("") }
    // Saveable: Android may recreate the launcher while the file picker is open.
    var exportPendingSave by rememberSaveable { mutableStateOf<String?>(null) }
    var confirm by remember { mutableStateOf<Confirmation?>(null) }
    var busy by remember { mutableStateOf(false) }
    var progress by remember { mutableFloatStateOf(-1f) } // 0..1, or negative when unknown
    var folderImports by remember { mutableIntStateOf(0) }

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
    // The menu pictures come from the player's own game files; reload when those change.
    val artSeed = rememberSaveable { Random.nextInt() }
    val archiveSize = remember(refreshTick) { File(installDir, "data/data_001.dat").length() }
    val activeMods = remember(mods) { mods.filter { it.enabled } }
    val art by produceState<GameMenuArt?>(null, archiveSize, activeMods, folderImports) {
        if (archiveSize > 0L) {
            value = withContext(Dispatchers.IO) {
                GameMenuArt.load(installDir, activeMods, File(context.cacheDir, "menu_fonts"), artSeed)
            }
        }
    }

    val mainHandler = remember { Handler(Looper.getMainLooper()) }

    // File work off the main thread. One at a time: the jobs change the same folders.
    fun inBackground(work: () -> String, done: (String) -> Unit) {
        if (busy) {
            done("Please wait until the current task is done.")
            return
        }
        busy = true
        Thread {
            val msg = runCatching(work).getOrElse { "Failed: ${it.message ?: it.javaClass.simpleName}" }
            mainHandler.post {
                busy = false
                progress = -1f
                done(msg)
                ++refreshTick
            }
        }.start()
    }

    // Back from the game: show its new saves and the options changed there.
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    DisposableEffect(lifecycle) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_RESUME) {
                config = QuickOptionsStore.mergeInto(context.filesDir, config)
                BBConfigCodec.save(context, config)
                ++refreshTick
            }
        }
        lifecycle.addObserver(observer)
        onDispose { lifecycle.removeObserver(observer) }
    }

    // Android 13+: without it the "OpenBros is running" notification stays hidden.
    val askNotifications = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) {}
    LaunchedEffect(Unit) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            context.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            askNotifications.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
    }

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
            prepStatus = "Copying the game into the app. Keep it open."
            val again = art?.complete == false // damaged copy: replace files even if their size matches
            inBackground({
                importGameFolder(context, uri, installDir, again) { part -> mainHandler.post { progress = part } }
            }) {
                prepStatus = it
                ++folderImports // read the pictures again, also when the file size is the same
            }
        }
    }

    val importPreparedZip = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            prepStatus = "Checking and unpacking the zip..."
            inBackground({
                val stream = context.contentResolver.openInputStream(uri)
                if (stream == null) "Could not open that file." else stream.use { importPreparedCode(context, it, installDir) }
            }) { prepStatus = it }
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
            inBackground({
                val name = DocumentFile.fromSingleUri(context, uri)?.name ?: "imported_company.sav"
                SaveManager.importSaveFromUri(context, uri, context.filesDir, name).second
            }) { saveDialogStatus = it }
        }
    }

    val exportSaveLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/octet-stream")
    ) { uri ->
        val name = exportPendingSave
        if (uri != null && name != null) {
            val file = File(UserStorage.savegamesDir(context.filesDir), name)
            inBackground({ SaveManager.exportSaveToUri(context, file, uri).second }) { saveDialogStatus = it }
        }
        exportPendingSave = null
    }

    fun updateConfig(next: OpenBrosConfig) {
        config = next
        BBConfigCodec.save(context, next)
        // The newer choice wins: hand it to the in-game menu too.
        QuickOptionsStore.save(
            context.filesDir,
            (QuickOptionsStore.load(context.filesDir) ?: QuickOptionsState()).copy(
                uiScale = next.uiScalePercent / 100f,
                fpsCap = next.fpsCap,
                hapticsEnabled = next.combatHaptics,
                showHotkeyDock = next.showCombatHotkeyDock
            )
        )
    }

    fun goTo(next: LauncherPage) {
        lastPage = if (next == LauncherPage.MENU) page else next
        page = next
    }
    BackHandler(enabled = page != LauncherPage.MENU) { goTo(LauncherPage.MENU) }

    val imported = hasGogBinaries && archiveSize > 0L && arm64BatchCount > 0
    // The menu opens once everything is imported. A later sync from inside the menu does not close it.
    var unlocked by remember { mutableStateOf(false) }
    LaunchedEffect(imported, busy, art) {
        if (!imported) unlocked = false else if (!busy && art?.complete == true) unlocked = true
    }
    val stage = when {
        unlocked -> LauncherStage.MENU
        imported && !busy && art == null -> LauncherStage.LOADING
        else -> LauncherStage.SETUP
    }
    val view = LocalView.current
    DisposableEffect(busy) {
        view.keepScreenOn = busy
        onDispose { view.keepScreenOn = false }
    }

    val importSteps: @Composable () -> Unit = {
        ImportSteps(
            folderDone = hasGogBinaries && archiveSize > 0L,
            parts = arm64BatchCount,
            busy = busy,
            progress = progress,
            status = if (!busy && art?.complete == false) "The game files could not be read. Choose the folder again."
            else prepStatus,
            onPickInstall = { pickInstallFolder.launch(null) },
            onImportPreparedZip = { importPreparedZip.launch(arrayOf("application/zip", "*/*")) }
        )
    }

    OpenBrosTheme(art ?: GameMenuArt()) {
        confirm?.let { ask -> ConfirmDialog(ask) { confirm = null } }

        Crossfade(stage, Modifier.fillMaxSize().background(Color.Black), tween(450), label = "stage") { now ->
            if (now != LauncherStage.MENU) {
                if (now == LauncherStage.SETUP) SetupScreen(importSteps)
                return@Crossfade
            }
            Box(Modifier.fillMaxSize()) {
                MenuBackground(dim = if (page == LauncherPage.MENU) 0f else 0.55f)
                // The start-up animation plays once, not each time a page closes.
                var shown by rememberSaveable { mutableStateOf(false) }
                LaunchedEffect(Unit) { shown = true }
                val intro = rememberMenuIntro(shown)

                AnimatedContent(
                    targetState = page,
                    transitionSpec = {
                        (fadeIn(tween(220, delayMillis = 70)) + scaleIn(tween(260, delayMillis = 70), initialScale = 0.97f))
                            .togetherWith(fadeOut(tween(110)))
                            .using(SizeTransform(clip = false))
                    },
                    modifier = Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.safeDrawing),
                    label = "page"
                ) { current ->
                    when (current) {
                        LauncherPage.MENU -> MainMenu(
                            intro = intro,
                            focusOn = lastPage,
                            onPlay = { onLaunchGame(config) },
                            onOpen = ::goTo,
                            onQuit = onQuit
                        ) { modifier ->
                            StatusBox(
                                modifier, config, latestSave, mods.count { it.enabled }, dlcs, busy, progress, prepStatus
                            )
                        }
                        LauncherPage.SAVES -> PageDialog(
                            current, "${saves.count { !it.deleted }} saves", { goTo(LauncherPage.MENU) }
                        ) {
                            SaveGamesPage(
                                saves = saves,
                                statusMessage = saveDialogStatus,
                                mirrorConfigured = config.saveMirrorTreeUri.isNotBlank(),
                                onImportSave = { importSaveLauncher.launch(arrayOf("*/*")) },
                                onExportSave = { slot ->
                                    exportPendingSave = slot.fileName
                                    exportSaveLauncher.launch(slot.fileName)
                                },
                                onRestoreBackup = { slot, bak ->
                                    confirm = Confirmation(
                                        "Restore this backup?",
                                        "${slot.fileName} goes back to an older state. The current version becomes " +
                                            "backup 1 and the oldest backup is removed.",
                                        "Restore"
                                    ) {
                                        inBackground({ SaveManager.restoreBackup(bak.file, slot.file).second }) {
                                            saveDialogStatus = it
                                        }
                                    }
                                },
                                onDeleteSlot = { slot ->
                                    confirm = Confirmation(
                                        "Delete ${slot.fileName}?",
                                        "It stays in the list as a backup that you can restore. The oldest backup is removed.",
                                        "Delete"
                                    ) {
                                        inBackground({
                                            if (SaveManager.deleteSlotKeepingBackup(slot.file)) {
                                                "Deleted ${slot.fileName} (kept as a backup)"
                                            } else {
                                                "Delete failed"
                                            }
                                        }) { saveDialogStatus = it }
                                    }
                                },
                                onSyncMirror = {
                                    val mirror = Uri.parse(config.saveMirrorTreeUri)
                                    inBackground({
                                        SaveManager.syncSavesToMirror(context, context.filesDir, mirror).second
                                    }) { saveDialogStatus = it }
                                }
                            )
                        }
                        LauncherPage.MODS -> PageDialog(
                            current, "Profile: ${config.activeProfile}", { goTo(LauncherPage.MENU) }
                        ) {
                            ModsPage(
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
                        }
                        LauncherPage.OPTIONS -> PageDialog(
                            current, "Display, controls and saves", { goTo(LauncherPage.MENU) }
                        ) {
                            OptionsPage(config, ::updateConfig) { pickMirrorFolder.launch(null) }
                        }
                        LauncherPage.FILES -> PageDialog(
                            current, "Ready to play", { goTo(LauncherPage.MENU) }
                        ) {
                            PageList { item(key = "steps") { importSteps() } }
                        }
                        LauncherPage.STORAGE -> PageDialog(
                            current, "Caches and backups", { goTo(LauncherPage.MENU) }
                        ) {
                            StoragePage(context, refreshTick, { confirm = it }) { ++refreshTick }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ConfirmDialog(ask: Confirmation, onClose: () -> Unit) {
    val colors = LocalObsColors.current
    AlertDialog(
        onDismissRequest = onClose,
        modifier = Modifier
            .border(1.dp, colors.accentDim, RoundedCornerShape(2.dp))
            .obsDialogGamepadKeys(onClose),
        shape = RoundedCornerShape(2.dp),
        containerColor = colors.surfaceHigh,
        titleContentColor = colors.accent,
        textContentColor = colors.textPrimary,
        title = { Text(ask.title, style = MaterialTheme.typography.titleLarge) },
        text = { Text(ask.text) },
        confirmButton = { SmallButton(ask.button, { onClose(); ask.action() }) },
        dismissButton = { SmallButton("Cancel", onClose) }
    )
}

/**
 * The game's main menu: banner with logo and buttons. On a phone held sideways the logo moves beside the
 * banner, so that the buttons stay big enough to touch.
 */
@Composable
private fun MainMenu(
    intro: MenuIntro,
    focusOn: LauncherPage,
    onPlay: () -> Unit,
    onOpen: (LauncherPage) -> Unit,
    onQuit: () -> Unit,
    statusBox: @Composable (Modifier) -> Unit
) {
    val art = LocalGameMenuArt.current
    BoxWithConstraints(Modifier.fillMaxSize()) {
        if (maxHeight < 540.dp && maxWidth > maxHeight) {
            val rowHeight = ((maxHeight - 50.dp) / 7.3f).coerceIn(38.dp, 52.dp)
            Row(Modifier.fillMaxSize()) {
                Column(
                    Modifier.weight(1f).fillMaxHeight().padding(16.dp),
                    horizontalAlignment = Alignment.CenterHorizontally
                ) {
                    OpenBrosLogo(Modifier.weight(1f).fillMaxWidth().introDrop(intro, 0, 14.dp))
                    statusBox(Modifier.introDrop(intro, 5, 0.dp))
                }
                Box(
                    Modifier
                        .padding(end = 28.dp)
                        .width(250.dp)
                        .fillMaxHeight()
                        .introDrop(intro, 0, 32.dp)
                        .menuBanner(art)
                ) {
                    Column(
                        Modifier
                            .fillMaxSize()
                            .verticalScroll(rememberScrollState())
                            .padding(start = 9.dp, end = 5.dp, top = 22.dp, bottom = 28.dp)
                    ) {
                        MenuButtons(intro, focusOn, rowHeight, 17.sp, onPlay, onOpen, onQuit)
                    }
                }
            }
        } else {
            // One unit is the game's "rem": the banner is 24.4 x 59.5 of them, the logo 40 x 35.
            val wide = maxWidth >= 840.dp
            val belowMenu = if (wide) 24.dp else 150.dp
            val unit = minOf(maxWidth / 41f, (maxHeight - belowMenu) / 63f, 13.dp)
            Box(
                Modifier
                    .align(if (wide) Alignment.Center else Alignment.TopCenter)
                    .padding(top = unit * 2f)
                    .requiredSize(unit * 40f, unit * 61f)
            ) {
                Box(
                    Modifier
                        .align(Alignment.TopCenter)
                        .size(unit * 24.4f, unit * 59.5f)
                        .introDrop(intro, 0, 32.dp)
                        .menuBanner(art)
                )
                OpenBrosLogo(
                    Modifier
                        .align(Alignment.TopCenter)
                        .offset(y = unit * -4.5f)
                        .size(unit * 40f, unit * 35f)
                        .introDrop(intro, 1, 14.dp)
                )
                val textSize = with(LocalDensity.current) { (unit * 1.95f).toSp() }
                Column(
                    Modifier
                        .align(Alignment.TopCenter)
                        .padding(top = unit * 26.5f)
                        .width(unit * 23f)
                ) {
                    MenuButtons(intro, focusOn, unit * 4.4f, textSize, onPlay, onOpen, onQuit)
                }
            }
            statusBox(
                Modifier
                    .align(if (wide) Alignment.BottomStart else Alignment.BottomCenter)
                    .padding(12.dp)
                    .introDrop(intro, 5, 0.dp)
            )
        }
    }
}

@Composable
private fun MenuButtons(
    intro: MenuIntro,
    focusOn: LauncherPage,
    rowHeight: Dp,
    fontSize: TextUnit,
    onPlay: () -> Unit,
    onOpen: (LauncherPage) -> Unit,
    onQuit: () -> Unit
) {
    val focus = remember { FocusRequester() }
    FocusWithController(focus)

    @Composable
    fun Entry(index: Int, text: String, target: LauncherPage?, onClick: () -> Unit) {
        MenuButton(
            text,
            onClick,
            Modifier
                .fillMaxWidth()
                .height(rowHeight)
                .introDrop(intro, index, 8.dp)
                .then(if (target == focusOn) Modifier.focusRequester(focus) else Modifier),
            fontSize
        )
    }
    Entry(1, "Play", LauncherPage.MENU, onPlay)
    LauncherPage.entries.filter { it != LauncherPage.MENU }.forEachIndexed { i, item ->
        Entry(i + 2, item.title, item) { onOpen(item) }
    }
    Spacer(Modifier.height(rowHeight * 0.3f))
    Entry(7, "Quit", null, onQuit)
}

/** Puts the focus on an element when a gamepad is connected; touch users never see a stray highlight. */
@Composable
private fun FocusWithController(focus: FocusRequester) {
    LaunchedEffect(Unit) {
        if (isControllerConnected()) runCatching { focus.requestFocus() }
    }
}

@Composable
private fun PageDialog(
    page: LauncherPage,
    subtitle: String,
    onBack: () -> Unit,
    content: @Composable () -> Unit
) {
    val focus = remember { FocusRequester() }
    FocusWithController(focus)
    Box(Modifier.fillMaxSize().padding(8.dp), contentAlignment = Alignment.Center) {
        MenuDialog(
            title = page.title,
            subtitle = subtitle,
            modifier = Modifier.widthIn(max = 720.dp).heightIn(max = 760.dp).fillMaxSize(),
            footer = { SmallButton("Back", onBack, Modifier.width(170.dp).focusRequester(focus)) }
        ) { content() }
    }
}

/** Dark box with the state of the installation, where the game shows its news. */
@Composable
private fun StatusBox(
    modifier: Modifier,
    config: OpenBrosConfig,
    latestSave: SaveSlotEntry?,
    enabledMods: Int,
    dlcs: List<BBDlcStatus>,
    busy: Boolean,
    progress: Float,
    status: String
) {
    val colors = LocalObsColors.current
    val icons = LocalGameMenuArt.current.dlcIcons
    MenuCard(modifier.widthIn(max = 380.dp).fillMaxWidth().animateContentSize(tween(220))) {
        Text(
            "Profile: ${config.activeProfile} • " + when (enabledMods) {
                0 -> "no mods on"
                1 -> "1 mod on"
                else -> "$enabledMods mods on"
            },
            color = colors.textPrimary,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis
        )
        if (latestSave != null) {
            Text(
                "Latest save: ${latestSave.fileName}",
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                color = colors.textSecondary,
                style = MaterialTheme.typography.bodySmall
            )
        }
        if (status.isNotBlank()) Text(status, color = colors.textPrimary, style = MaterialTheme.typography.bodySmall)
        if (busy) BusyBar(progress)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
            dlcs.forEach { dlc ->
                val icon = icons[dlc.archiveName]
                if (icon != null && dlc.installed) {
                    Image(icon, contentDescription = dlc.displayName, modifier = Modifier.size(32.dp))
                }
            }
            Spacer(Modifier.weight(1f))
            Text(
                "v${BuildConfig.VERSION_NAME}",
                maxLines = 1,
                softWrap = false,
                color = colors.textSecondary,
                style = MaterialTheme.typography.bodySmall
            )
        }
    }
}

/** [progress] is 0..1, or negative when it is not known. */
@Composable
private fun BusyBar(progress: Float) {
    val colors = LocalObsColors.current
    val bar = Modifier.fillMaxWidth().height(4.dp)
    if (progress < 0f) {
        LinearProgressIndicator(bar, color = colors.accent, trackColor = colors.border)
    } else {
        val shown by animateFloatAsState(progress, tween(300), label = "progress")
        LinearProgressIndicator(progress = { shown }, modifier = bar, color = colors.accent, trackColor = colors.border)
    }
}

@Composable
private fun PageList(content: LazyListScope.() -> Unit) {
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = PaddingValues(vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
        content = content
    )
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ButtonRow(content: @Composable () -> Unit) {
    FlowRow(
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) { content() }
}

/** First start: nothing else is reachable until the player's own game is imported. */
@Composable
private fun SetupScreen(steps: @Composable () -> Unit) {
    val colors = LocalObsColors.current

    @Composable
    fun Welcome(modifier: Modifier) = Column(modifier, horizontalAlignment = Alignment.CenterHorizontally) {
        OpenBrosLogo(Modifier.fillMaxWidth().height(190.dp))
        Spacer(Modifier.height(12.dp))
        Text(
            "Import your game to get started",
            color = colors.textPrimary,
            textAlign = TextAlign.Center,
            style = MaterialTheme.typography.titleMedium
        )
    }
    BoxWithConstraints(
        Modifier
            .fillMaxSize()
            .background(Brush.verticalGradient(listOf(Color(0xFF1C130C), Color.Black)))
            .windowInsetsPadding(WindowInsets.safeDrawing)
            .padding(horizontal = 24.dp),
        contentAlignment = Alignment.Center
    ) {
        if (maxWidth > 600.dp) {
            Row(
                Modifier.widthIn(max = 980.dp),
                horizontalArrangement = Arrangement.spacedBy(24.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Welcome(Modifier.weight(0.42f))
                Column(Modifier.weight(0.58f).verticalScroll(rememberScrollState()).padding(vertical = 16.dp)) { steps() }
            }
        } else { // a narrow split-screen window
            Column(Modifier.verticalScroll(rememberScrollState()).padding(vertical = 16.dp)) {
                Welcome(Modifier.fillMaxWidth())
                Spacer(Modifier.height(16.dp))
                steps()
            }
        }
    }
}

@Composable
private fun ImportSteps(
    folderDone: Boolean,
    parts: Int,
    busy: Boolean,
    progress: Float,
    status: String,
    onPickInstall: () -> Unit,
    onImportPreparedZip: () -> Unit
) {
    val colors = LocalObsColors.current

    @Composable
    fun Step(title: String, text: String, state: String, done: Boolean, button: String, onClick: () -> Unit) {
        MenuCard(Modifier.fillMaxWidth()) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f).padding(end = 12.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(title, color = colors.accent, style = MaterialTheme.typography.titleMedium)
                    Text(text, color = colors.textSecondary, style = MaterialTheme.typography.bodyMedium)
                    Text(
                        state,
                        color = if (done) colors.ok else colors.danger,
                        style = MaterialTheme.typography.bodySmall
                    )
                }
                SmallButton(button, onClick, Modifier.width(158.dp), enabled = !busy)
            }
        }
    }
    Column {
        AnimatedVisibility(busy || status.isNotBlank()) {
            MenuCard(Modifier.padding(bottom = 10.dp).fillMaxWidth()) {
                if (status.isNotBlank()) {
                    Text(status, color = colors.textPrimary, style = MaterialTheme.typography.bodyMedium)
                }
                if (busy) BusyBar(progress)
            }
        }
        Step(
            "1. Your game",
            "Choose your Battle Brothers folder (GOG version). A prepared zip inside it is imported too.",
            if (folderDone) "Game files are in place" else "Not imported yet",
            folderDone,
            if (folderDone) "Sync Again" else "Choose Folder",
            onPickInstall
        )
        Spacer(Modifier.height(10.dp))
        Step(
            "2. Translated code",
            "Import the openbros-prepared.zip you made on your PC from the same copy of the game.",
            if (parts > 0) "$parts parts installed" else "Not imported yet",
            parts > 0,
            "Import Zip",
            onImportPreparedZip
        )
    }
}

/** Unpacks a prepared zip that belongs to the imported game. Returns what to tell the player. */
private fun importPreparedCode(context: Context, stream: InputStream, installDir: File): String {
    val res = PreparedZipVerifier.verifyAndExtract(
        zipStream = stream,
        soDir = UserStorage.recompSoCacheDir(context.filesDir),
        expectedSourceHashes = PreparedZipVerifier.installedSourceHashes(installDir),
        pgoProfileDest = UserStorage.pgoProfileFile(context.filesDir)
    )
    return if (res.ok) "Translated code imported (${res.partsImported} parts)." else "The zip was refused: ${res.error}"
}

/** Copies the needed game files into the app, then the prepared zip if it lies next to them. */
private fun importGameFolder(
    context: Context,
    treeUri: Uri,
    destInstallDir: File,
    replaceAll: Boolean,
    onProgress: (Float) -> Unit
): String {
    val root = DocumentFile.fromTreeUri(context, treeUri) ?: return "Could not open that folder."
    val binaries = root.findFile("win32")?.listFiles().orEmpty()
        .filter { it.isFile && it.name?.lowercase() in setOf("battlebrothers.exe", "msvcp140.dll", "vcruntime140.dll") }
    val data = root.findFile("data")?.listFiles().orEmpty()
        .filter { it.isFile && (it.name.orEmpty().endsWith(".dat", true) || it.name.orEmpty().endsWith(".zip", true)) }
    if (binaries.size < 3 || data.none { it.name.equals("data_001.dat", ignoreCase = true) }) {
        return "This is not the game folder. Choose the one that contains \"win32\" and \"data\"."
    }
    val todo = (binaries.map { it to File(destInstallDir, "win32/${it.name}") } +
        data.map { it to File(destInstallDir, "data/${it.name}") })
        .filter { (src, dst) -> replaceAll || !dst.isFile || dst.length() != src.length() }
    val total = todo.sumOf { (src, _) -> src.length() }.coerceAtLeast(1L)
    var done = 0L
    var shown = -1L
    val buf = ByteArray(1 shl 18)
    for ((src, dst) in todo) {
        dst.parentFile?.mkdirs()
        // An interrupted copy must not look like a finished file.
        val part = File(dst.parentFile, dst.name + ".part")
        try {
            val input = context.contentResolver.openInputStream(src.uri) ?: return "Could not read ${src.name}."
            input.use {
                part.outputStream().use { out ->
                    while (true) {
                        val n = input.read(buf)
                        if (n <= 0) break
                        out.write(buf, 0, n)
                        done += n
                        val percent = done * 100L / total
                        if (percent != shown) {
                            shown = percent
                            onProgress((percent / 100f).coerceAtMost(1f))
                        }
                    }
                }
            }
            if (!part.renameTo(dst)) return "Could not store ${src.name}."
        } finally {
            part.delete()
        }
    }
    val copied = "Game folder synced (${todo.size} file(s) copied)."
    val zip = root.findFile("openbros-prepared.zip") ?: return copied
    onProgress(-1f)
    val code = context.contentResolver.openInputStream(zip.uri)?.use { importPreparedCode(context, it, destInstallDir) }
    return if (code == null) copied else "$copied $code"
}

@Composable
private fun ModsPage(
    config: OpenBrosConfig,
    dlcs: List<BBDlcStatus>,
    mods: List<BBModEntry>,
    onSelectProfile: (String) -> Unit,
    onToggleMod: (BBModEntry, Boolean) -> Unit
) {
    val colors = LocalObsColors.current
    val vanilla = config.activeProfile.equals("Vanilla", ignoreCase = true)
    PageList {
        item(key = "profiles") {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                ButtonRow {
                    BBModManager.DEFAULT_PROFILES.forEach { profile ->
                        SmallButton(
                            profile,
                            { onSelectProfile(profile) },
                            selected = config.activeProfile.equals(profile, ignoreCase = true)
                        )
                    }
                }
                Text(
                    if (vanilla) "Vanilla plays without mods. Pick another profile to switch mods on."
                    else "Each profile remembers which mods are on. Turning one off never deletes it.",
                    color = colors.textSecondary,
                    style = MaterialTheme.typography.bodySmall
                )
            }
        }
        if (mods.isEmpty()) {
            item(key = "none") {
                Text(
                    "No mods found. Put mod .zip files into the game's data folder and sync it in Game Files.",
                    color = colors.textSecondary
                )
            }
        }
        items(mods, key = { "mod/${it.fileName}" }) { mod ->
            MenuCard(Modifier.fillMaxWidth().animateItem()) {
                SwitchRow(
                    label = mod.displayName + if (mod.isFramework) " (framework)" else "",
                    checked = mod.enabled,
                    onChange = { onToggleMod(mod, it) },
                    detail = "${mod.fileName} • ${mod.sizeBytes / 1024} KB",
                    enabled = !vanilla
                )
            }
        }
        item(key = "dlcs") {
            ProgressiveDisclosureCard(
                title = "Expansions (${dlcs.count { it.installed }} of ${dlcs.size})",
                summary = "Game archives found in your copy"
            ) {
                dlcs.forEach { dlc ->
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                        Text(dlc.displayName, color = colors.textPrimary)
                        Text(
                            if (dlc.installed) "Installed" else "Missing",
                            color = if (dlc.installed) colors.ok else colors.textSecondary
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun OptionsPage(config: OpenBrosConfig, onConfigChange: (OpenBrosConfig) -> Unit, onPickMirror: () -> Unit) {
    val colors = LocalObsColors.current
    PageList {
        item(key = "display") {
            MenuCard(Modifier.fillMaxWidth()) {
                Text("Display", color = colors.accent, style = MaterialTheme.typography.titleMedium)
                // Saved when the finger lifts, so dragging stays smooth.
                var scale by remember(config.uiScalePercent) { mutableFloatStateOf(config.uiScalePercent.toFloat()) }
                Text("Game menu size: ${scale.roundToInt()}%", color = colors.textPrimary)
                Slider(
                    value = scale,
                    onValueChange = { scale = it },
                    onValueChangeFinished = { onConfigChange(config.copy(uiScalePercent = scale.roundToInt())) },
                    valueRange = 75f..175f,
                    colors = SliderDefaults.colors(
                        thumbColor = colors.accent,
                        activeTrackColor = colors.accentDim,
                        inactiveTrackColor = colors.border
                    )
                )
                Text("Frame rate", color = colors.textPrimary)
                ButtonRow {
                    listOf(30, 60, 0).forEach { cap ->
                        SmallButton(
                            if (cap == 0) "No Limit" else "$cap FPS",
                            { onConfigChange(config.copy(fpsCap = cap)) },
                            selected = config.fpsCap == cap
                        )
                    }
                }
                SwitchRow(
                    "Fill the whole screen",
                    config.aspectMode == "auto_widescreen",
                    { onConfigChange(config.copy(aspectMode = if (it) "auto_widescreen" else "fit_16_9")) },
                    "Off keeps the PC's 16:9 picture"
                )
            }
        }
        item(key = "controls") {
            MenuCard(Modifier.fillMaxWidth()) {
                Text("Controls", color = colors.accent, style = MaterialTheme.typography.titleMedium)
                SwitchRow(
                    "Vibrate on hits", config.combatHaptics, { onConfigChange(config.copy(combatHaptics = it)) }
                )
                SwitchRow(
                    "Show hotkey buttons",
                    config.showCombatHotkeyDock,
                    { onConfigChange(config.copy(showCombatHotkeyDock = it)) }
                )
            }
        }
        item(key = "saves") {
            MenuCard(Modifier.fillMaxWidth()) {
                Text("Saves", color = colors.accent, style = MaterialTheme.typography.titleMedium)
                SwitchRow(
                    "Back up before each save",
                    config.ironmanCrashBackup,
                    { onConfigChange(config.copy(ironmanCrashBackup = it)) },
                    "Keeps the last three versions, also for Ironman"
                )
                SmallButton(
                    if (config.saveMirrorTreeUri.isBlank()) "Copy Saves To Folder" else "Change Copy Folder",
                    onPickMirror
                )
            }
        }
    }
}

private class StorageSizes(val assets: Long, val code: Long, val backups: Long)

@Composable
private fun StoragePage(
    context: Context,
    refreshTick: Int,
    onConfirm: (Confirmation) -> Unit,
    onCleared: () -> Unit
) {
    val sizes by produceState<StorageSizes?>(null, refreshTick) {
        value = withContext(Dispatchers.IO) {
            StorageSizes(
                UserStorage.dirSizeBytes(UserStorage.safCacheDir(context.filesDir)),
                UserStorage.dirSizeBytes(UserStorage.recompSoCacheDir(context.filesDir)),
                SaveManager.backupBytesUsed(context.filesDir)
            )
        }
    }

    fun megabytes(bytes: Long?): String = if (bytes == null) "…" else "%.1f MB".format(bytes / 1048576.0)
    PageList {
        item(key = "assets") {
            StorageCard("Asset cache", megabytes(sizes?.assets), "Rebuilt when needed", "Clear") {
                UserStorage.clearDirContents(UserStorage.safCacheDir(context.filesDir))
                onCleared()
            }
        }
        item(key = "code") {
            StorageCard("Translated code", megabytes(sizes?.code), "Needed to play", "Remove") {
                onConfirm(Confirmation(
                    "Remove the translated game code?",
                    "The game cannot start until you import a prepared zip from the PC again.",
                    "Remove"
                ) {
                    UserStorage.clearDirContents(UserStorage.recompSoCacheDir(context.filesDir))
                    onCleared()
                })
            }
        }
        item(key = "backups") {
            StorageCard("Save backups", megabytes(sizes?.backups), "Older versions of your saves", "Delete") {
                onConfirm(Confirmation(
                    "Delete all save backups?",
                    "Your current saves stay. Backups, including those of deleted saves, are gone for good.",
                    "Delete Backups"
                ) {
                    SaveManager.clearAllBackups(context.filesDir)
                    onCleared()
                })
            }
        }
    }
}

@Composable
private fun StorageCard(title: String, size: String, detail: String, button: String, onClick: () -> Unit) {
    val colors = LocalObsColors.current
    MenuCard(Modifier.fillMaxWidth()) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f).padding(end = 12.dp)) {
                Text(title, color = colors.accent, style = MaterialTheme.typography.titleMedium)
                Text("$size • $detail", color = colors.textSecondary, style = MaterialTheme.typography.bodySmall)
            }
            SmallButton(button, onClick, Modifier.width(120.dp))
        }
    }
}
