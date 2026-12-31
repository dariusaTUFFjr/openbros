package org.openbros.android

import android.Manifest
import android.app.ActivityManager
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color as AndroidColor
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.Process
import android.widget.Toast
import android.text.format.DateUtils
import android.text.format.Formatter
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
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.ExperimentalFoundationApi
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
import androidx.compose.foundation.layout.union
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.relocation.BringIntoViewRequester
import androidx.compose.foundation.relocation.bringIntoViewRequester
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLayoutDirection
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
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.openbros.android.launcher.BBConfigCodec
import org.openbros.android.launcher.BBDlcStatus
import org.openbros.android.launcher.BBModEntry
import org.openbros.android.launcher.BBModManager
import org.openbros.android.launcher.AvailableUpdate
import org.openbros.android.launcher.EditorFiles
import org.openbros.android.launcher.GameProgram
import org.openbros.android.launcher.ModCompat
import org.openbros.android.launcher.ModIssue
import org.openbros.android.launcher.ModPacks
import org.openbros.android.launcher.ModRulesReader
import org.openbros.android.launcher.OpenBrosConfig
import org.openbros.android.launcher.PackCheck
import org.openbros.android.launcher.PartState
import org.openbros.android.launcher.PhoneTranslator
import org.openbros.android.launcher.PreparedZipVerifier
import org.openbros.android.launcher.QuickOptionsStore
import org.openbros.android.launcher.SaveManager
import org.openbros.android.launcher.SaveSlotEntry
import org.openbros.android.launcher.UpdateChecker
import org.openbros.android.launcher.ModUpdate
import org.openbros.android.launcher.ModUpdates
import org.openbros.android.launcher.UserStorage
import org.openbros.android.launcher.ui.EditProblem
import org.openbros.android.launcher.ui.EditorPage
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
import org.openbros.android.launcher.ui.MenuSlider
import org.openbros.android.launcher.ui.OpenBrosLogo
import org.openbros.android.launcher.ui.OpenBrosTheme
import org.openbros.android.launcher.ui.ProgressiveDisclosureCard
import org.openbros.android.launcher.ui.SaveGamesPage
import org.openbros.android.launcher.ui.SmallButton
import org.openbros.android.launcher.ui.SmallIconButton
import org.openbros.android.launcher.ui.SwitchRow
import org.openbros.android.launcher.ui.TextShadow
import org.openbros.android.launcher.ui.introDrop
import org.openbros.android.launcher.ui.isControllerConnected
import org.openbros.android.launcher.ui.menuBanner
import org.openbros.android.launcher.ui.obsDialogGamepadKeys
import org.openbros.android.launcher.ui.rememberMenuIntro
import java.io.File
import java.io.FileOutputStream
import java.io.InputStream
import kotlin.math.roundToInt
import kotlin.random.Random

private class Confirmation(val title: String, val text: String, val button: String, val action: () -> Unit)

private enum class LauncherStage { LOADING, SETUP, MENU }

/** The main menu and the pages its buttons open, in menu order. */
private fun counted(n: Int, what: String) = "$n $what" + if (n == 1) "" else "s"

/** Whether the mods of a save are there. [lacking]: how many parts each profile still needs. */
private class EditorMods(private val lacking: Map<String, Int>, private val customIsSet: Boolean, private val inCustom: Set<String>?) {
    /** With what a save opens. Before Custom was set up, the big mod it was made with is the nearest there is. */
    fun profileFor(slot: SaveSlotEntry): String {
        val profile = slot.header.profile
        return if (profile == BBModManager.CUSTOM && !customIsSet) ModPacks.packOf(slot.header.mods)?.name ?: profile else profile
    }

    private fun without(mods: List<String>, profile: String): EditProblem? {
        if (mods.isEmpty()) return null
        val names = mods.take(3).joinToString { ModPacks.nameOfId(it) ?: it } + if (mods.size > 3) " and ${mods.size - 3} more" else ""
        return EditProblem("Made with mods that $profile does not have on: $names", false)
    }

    fun problemOf(slot: SaveSlotEntry): EditProblem? {
        val profile = profileFor(slot)
        val parts = lacking[profile] ?: 0
        if (parts > 0) return EditProblem("$profile needs ${counted(parts, "more part")}: see Mods", true)
        ModPacks.of(profile)?.let { return without(ModPacks.notIn(it, slot.header.mods), profile) }
        if (profile != BBModManager.CUSTOM) return null
        if (!customIsSet) return EditProblem("Made with other mods than Legends or Reforged have. Choose them in Mods, under Custom.", true)
        val on = inCustom ?: return null
        val helpers = ModPacks.packOf(slot.header.mods)?.helpers.orEmpty()
        return without(slot.header.mods.filter { it != "vanilla" && !it.startsWith("dlc_") && it !in on && it !in helpers }.sorted(), profile)
    }

    companion object {
        fun read(installDir: File, filesDir: File, dlcs: List<BBDlcStatus>): EditorMods {
            val lacking = BBModManager.DEFAULT_PROFILES.filter { ModPacks.of(it) != null }.associateWith { name ->
                ModPacks.check(name, BBModManager.scanMods(installDir, filesDir, name), dlcs).sumOf { it.problems }
            }
            val rules = BBModManager.scanMods(installDir, filesDir, BBModManager.CUSTOM).filter { it.enabled }
                .map { ModRulesReader.read(File(installDir, "data/${it.fileName}")) }
            return EditorMods(
                lacking, BBModManager.hiddenModsFile(filesDir, BBModManager.CUSTOM).isFile,
                if (rules.any { it.hidden }) null else rules.flatMapTo(HashSet()) { it.ids.keys },
            )
        }
    }
}

private enum class LauncherPage(val title: String) {
    MENU(""),
    SAVES("Saved Games"),
    EDITOR("OpenBreditor"),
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

    private var startingGame = false

    /** The game needs a fresh process: the one of a game that was just left may still be closing. */
    private fun startGame(intent: Intent) {
        if (startingGame) return
        startingGame = true
        lifecycleScope.launch {
            val manager = getSystemService(ActivityManager::class.java)
            fun oldGame() = manager.runningAppProcesses?.firstOrNull { it.processName == "$packageName:recomp" }
            for (attempt in 0 until 50) {
                if (oldGame() == null) break
                delay(100)
            }
            oldGame()?.let {
                Process.killProcess(it.pid)
                delay(300)
            }
            startActivity(intent)
            startingGame = false
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (!isTaskRoot && intent.action == Intent.ACTION_MAIN && intent.hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish() // some home screens start a second launcher on top of a running game: show the game
            return
        }
        enableEdgeToEdge(SystemBarStyle.dark(AndroidColor.TRANSPARENT), SystemBarStyle.dark(AndroidColor.TRANSPARENT))
        lifecycleScope.launch {
            // Reads new mods, which can take a second: not on the thread that draws. Later it is known.
            withContext(Dispatchers.IO) {
                runCatching { BBModManager.scanMods(File(filesDir, "bb/install"), filesDir, "Vanilla") }
            }
            showScreen()
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.decorView.windowInsetsController?.let { bars ->
                bars.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                bars.hide(android.view.WindowInsets.Type.systemBars())
            }
        }
    }

    private fun showScreen() {
        setContent {
            OpenBrosLauncherScreen(
                context = this,
                onLaunchGame = { cfg, artSeed, editSave ->
                    val intent = Intent(this, RecompGameActivity::class.java).apply {
                        putExtra("profile", cfg.activeProfile)
                        putExtra(RecompGameActivity.EXTRA_EDIT_SAVE, editSave)
                        putExtra("art_seed", artSeed)
                        putExtra("ui_scale_percent", cfg.uiScalePercent)
                        putExtra("scaled_ui", cfg.scaledUi)
                        putExtra("battle_button_percent", cfg.battleButtonPercent)
                        putExtra("aspect_mode", cfg.aspectMode)
                        putExtra("fps_cap", cfg.fpsCap)
                        putExtra("combat_haptics", cfg.combatHaptics)
                        putExtra("ironman_crash_backup", cfg.ironmanCrashBackup)
                        putExtra("fit_windows", cfg.fitWindows)
                        putExtra("fast_code", cfg.fastCode)
                        putExtra("editor_in_game", cfg.editorInGame)
                    }
                    startGame(intent)
                },
                onQuit = { finish() }
            )
        }
    }
}

@Composable
private fun OpenBrosLauncherScreen(
    context: Context,
    /** With the name of a save, that one opens in OpenBreditor. */
    onLaunchGame: (config: OpenBrosConfig, artSeed: Int, editSave: String?) -> Unit,
    onQuit: () -> Unit
) {
    var page by rememberSaveable { mutableStateOf(LauncherPage.MENU) }
    // Where the gamepad focus returns to when a page closes.
    var lastPage by rememberSaveable { mutableStateOf(LauncherPage.MENU) }
    var config by remember {
        val saved = BBConfigCodec.load(context)
        val profile = BBModManager.moveOldChanges(File(context.filesDir, "bb/install"), context.filesDir, saved.activeProfile)
        val now = saved.copy(activeProfile = profile)
        if (now != saved) BBConfigCodec.save(context, now)
        mutableStateOf(now)
    }
    // Saveable: Android may recreate the launcher while the file picker is open.
    var exportPendingSave by rememberSaveable { mutableStateOf<String?>(null) }
    var confirm by remember { mutableStateOf<Confirmation?>(null) }

    val installDir = remember(config.installTreeUri) {
        File(context.filesDir, "bb/install")
    }
    // Files of two versions of the game may be mixed: see `importGameFolder`.
    val halfImported = remember(LauncherWork.changes) { unfinishedImport(installDir).exists() }
    val hasGogBinaries = remember(installDir, LauncherWork.changes) {
        val w = File(installDir, "win32")
        File(w, "BattleBrothers.exe").isFile &&
            File(w, "msvcp140.dll").isFile &&
            File(w, "vcruntime140.dll").isFile
    }
    val arm64BatchCount = remember(LauncherWork.changes) {
        PreparedZipVerifier.partsIn(UserStorage.recompSoCacheDir(context.filesDir))
    }
    val dlcs: List<BBDlcStatus> = remember(installDir, LauncherWork.changes) {
        BBModManager.detectOfficialDlcs(installDir)
    }
    val mods: List<BBModEntry> = remember(installDir, config.activeProfile, LauncherWork.changes) {
        BBModManager.scanMods(installDir, context.filesDir, config.activeProfile)
    }
    val checks: List<PackCheck> = remember(mods, dlcs) { ModPacks.check(config.activeProfile, mods, dlcs) }
    // Reads the mods' own scripts, so not on this thread.
    val issues by produceState(emptyList<ModIssue>(), mods, dlcs) {
        // What the list of required mods shows is not said twice.
        val listed = checks.filter { it.problems > 0 }.flatMap { c -> c.pack.mods.map { it.id } }
        value = withContext(Dispatchers.IO) { ModCompat.of(installDir, mods, dlcs).issues() }.filter {
            val id = it.missing
            id == null || listed.isEmpty() || (id !in listed && !id.startsWith("dlc_"))
        }
    }
    val saves: List<SaveSlotEntry> by produceState(emptyList(), LauncherWork.changes) {
        value = withContext(Dispatchers.IO) { SaveManager.listSaves(context.filesDir).filter { !it.header.settings } }
    }
    // The menu pictures come from the player's own game files; reload when those change.
    val artSeed = rememberSaveable { Random.nextInt() }
    val archiveSize = remember(LauncherWork.changes) { File(installDir, "data/data_001.dat").length() }
    val activeMods = remember(mods) { mods.filter { it.enabled } }
    val art by produceState<GameMenuArt?>(null, archiveSize, activeMods, LauncherWork.folderImports) {
        if (archiveSize > 0L) {
            value = withContext(Dispatchers.IO) {
                GameMenuArt.load(installDir, activeMods, File(context.cacheDir, "menu_fonts"), artSeed)
            }
        }
    }

    fun goTo(next: LauncherPage) {
        lastPage = if (next == LauncherPage.MENU) page else next
        page = next
    }

    // File work off the main thread.
    fun inBackground(work: () -> String, longTask: String? = null, done: (String) -> Unit) =
        LauncherWork.start(context, longTask, work, done)

    fun copySaves(quiet: Boolean) {
        val folder = config.saveMirrorTreeUri
        if (folder.isNotBlank()) LauncherWork.copySaves(context, Uri.parse(folder), quiet)
    }

    fun importZip(uri: Uri, stamp: String) {
        LauncherWork.importStatus = "Checking and unpacking the zip..."
        inBackground({
            val stream = context.contentResolver.openInputStream(uri)
            if (stream == null) "Could not open that file." else stream.use { importPreparedCode(context, it, installDir, stamp) }
        }, longTask = "Unpacking the translated code") { LauncherWork.importStatus = it }
    }

    val canPrepareHere = remember { translator(context).canExecute() }
    fun prepareHere() {
        LauncherWork.importStatus = PREPARING
        inBackground({ prepareOnPhone(context, installDir) }, longTask = PREPARING) { LauncherWork.importStatus = it }
    }

    // Back from the game: show its new saves and the options changed there.
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    DisposableEffect(lifecycle) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_RESUME) {
                config = QuickOptionsStore.mergeInto(context.filesDir, config)
                BBConfigCodec.save(context, config)
                ++LauncherWork.changes
                copySaves(quiet = true)
            }
        }
        lifecycle.addObserver(observer)
        onDispose { lifecycle.removeObserver(observer) }
    }

    val scope = rememberCoroutineScope()
    val releaseFile = remember { File(context.filesDir, "latest_release.json") }
    var update by remember { mutableStateOf<AvailableUpdate?>(null) }
    var updateStatus by remember { mutableStateOf("") }
    val modVersionsFile = remember { File(context.filesDir, "mod_versions.json") }
    var modUpdates by remember { mutableStateOf<List<ModUpdate>>(emptyList()) }
    var modsWithoutPage by remember { mutableStateOf(0) }

    /** False if a check was needed and neither site answered. */
    suspend fun lookForModUpdates(asked: Boolean): Boolean {
        val installed = withContext(Dispatchers.IO) { ModUpdates.installed(installDir, mods) }
        modUpdates = withContext(Dispatchers.IO) { ModUpdates.known(modVersionsFile, installed) }
        val due = asked && installed.isNotEmpty() || ModUpdates.isDue(modVersionsFile, installed, System.currentTimeMillis())
        if (!due) return true
        val reached = withContext(Dispatchers.IO) { ModUpdates.refresh(modVersionsFile, installed) }
        modsWithoutPage = withContext(Dispatchers.IO) { ModUpdates.unknown(modVersionsFile, installed) }
        modUpdates = withContext(Dispatchers.IO) { ModUpdates.known(modVersionsFile, installed) }
        return reached
    }

    suspend fun lookForUpdate(asked: Boolean) {
        if (asked) updateStatus = "Looking for new versions..."
        val reached = withContext(Dispatchers.IO) {
            (asked || UpdateChecker.isDue(releaseFile, System.currentTimeMillis())) &&
                UpdateChecker.refresh(releaseFile, BuildConfig.VERSION_NAME)
        }
        update = withContext(Dispatchers.IO) { UpdateChecker.known(releaseFile, BuildConfig.VERSION_NAME) }
        if (!asked) return
        val modsReached = lookForModUpdates(asked = true)
        val own = when {
            !reached -> "GitHub could not be reached."
            update == null -> "You have the newest version of OpenBros."
            else -> ""
        }
        val ofMods = when {
            !modsReached -> "The pages of your mods could not be reached."
            modUpdates.isNotEmpty() -> "${counted(modUpdates.size, "mod update")}: see Mods."
            mods.isNotEmpty() -> "No newer mods found."
            else -> ""
        }
        val unknown = if (modsReached && modsWithoutPage > 0) "No page is known for ${counted(modsWithoutPage, "mod")}." else ""
        updateStatus = listOf(own, ofMods, unknown).filter { it.isNotEmpty() }.joinToString(" ")
    }
    LaunchedEffect(config.updateCheck) {
        if (!config.updateCheck) {
            update = null
            return@LaunchedEffect
        }
        update = withContext(Dispatchers.IO) { UpdateChecker.known(releaseFile, BuildConfig.VERSION_NAME) }
        lookForUpdate(asked = false)
    }
    LaunchedEffect(config.updateCheck, mods) {
        if (config.updateCheck) lookForModUpdates(asked = false) else modUpdates = emptyList()
    }
    fun showModUpdate(found: ModUpdate, name: String) {
        confirm = Confirmation(
            "$name ${found.newest} is available",
            "You have ${found.has}. Its page on ${found.page.site} opens in your browser. Read there whether the new version " +
                "works with your saves and your other mods. To use it, put its zip in the game's data folder in place of " +
                "the old one and use Sync Again in Game Files.",
            "Open Page"
        ) {
            runCatching { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(found.page.url))) }
                .onFailure { Toast.makeText(context, "No browser found. The page is ${found.page.url}", Toast.LENGTH_LONG).show() }
        }
    }
    fun showUpdate(found: AvailableUpdate) {
        confirm = Confirmation(
            "OpenBros ${found.versionLabel} is available",
            "You have v${BuildConfig.VERSION_NAME}. The download page opens in your browser. Install the new version over " +
                "this one: your game and saves stay." + if (found.notes.isBlank()) "" else "\n\n${found.notes}",
            "Open Page"
        ) {
            runCatching { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(found.releaseUrl))) }
                .onFailure { updateStatus = "No browser found. The page is ${found.releaseUrl}" }
        }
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
            LauncherWork.importStatus = "Copying the game into the app. Keep it open."
            val again = art?.complete == false // damaged copy: replace files even if their size matches
            inBackground({
                importGameFolder(context, uri, installDir, again)
            }, longTask = "Copying the game into the app") {
                LauncherWork.importStatus = it
                ++LauncherWork.folderImports // read the pictures again, also when the file size is the same
            }
        }
    }

    val importPreparedZip = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            importZip(uri, "")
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
            copySaves(quiet = false)
            goTo(LauncherPage.SAVES) // says there how it went
        }
    }

    val importSaveLauncher = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            inBackground({
                val name = DocumentFile.fromSingleUri(context, uri)?.name ?: "imported_company.sav"
                SaveManager.importSaveFromUri(context, uri, context.filesDir, name).second
            }) { LauncherWork.saveStatus = it }
        }
    }

    val exportSaveLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/octet-stream")
    ) { uri ->
        val name = exportPendingSave
        if (uri != null && name != null) {
            val file = File(UserStorage.savegamesDir(context.filesDir), name)
            inBackground({ SaveManager.exportSaveToUri(context, file, uri).second }) { LauncherWork.saveStatus = it }
        }
        exportPendingSave = null
    }

    val exportAllLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/zip")
    ) { uri ->
        if (uri != null) inBackground({ SaveManager.exportAllToUri(context, context.filesDir, uri).second }) { LauncherWork.saveStatus = it }
    }

    fun updateConfig(next: OpenBrosConfig) {
        config = next
        BBConfigCodec.save(context, next)
        // The newer choice wins: hand it to the in-game menu too.
        QuickOptionsStore.save(
            context.filesDir,
            (QuickOptionsStore.load(context.filesDir) ?: QuickOptionsState()).copy(
                uiScale = next.uiScalePercent / 100f,
                scaledUi = next.scaledUi,
                battleButtons = next.battleButtonPercent / 100f,
                fpsCap = next.fpsCap,
                hapticsEnabled = next.combatHaptics,
                fitWindows = next.fitWindows,
                fastCode = next.fastCode,
                editorInGame = next.editorInGame
            )
        )
    }

    val inCustom = config.activeProfile.equals(BBModManager.CUSTOM, ignoreCase = true)

    /** Whether the mods that the player had on in Custom would be lost. */
    fun replacesCustom(hidden: Set<String>) = !inCustom && BBModManager.wouldReplaceCustom(context.filesDir, mods, hidden)

    fun useInCustom(hidden: Set<String>) {
        BBModManager.saveHiddenMods(context.filesDir, BBModManager.CUSTOM, hidden)
        if (!inCustom) updateConfig(config.copy(activeProfile = BBModManager.CUSTOM))
        ++LauncherWork.changes
    }

    BackHandler(enabled = page != LauncherPage.MENU) { goTo(LauncherPage.MENU) }

    val imported = hasGogBinaries && archiveSize > 0L && arm64BatchCount > 0 && !halfImported
    // The menu opens once everything is imported. A later sync from inside the menu does not close it.
    var unlocked by remember { mutableStateOf(false) }
    LaunchedEffect(imported, LauncherWork.busy, art) {
        if (!imported) unlocked = false else if (!LauncherWork.busy && art?.complete == true) unlocked = true
    }
    val stage = when {
        unlocked -> LauncherStage.MENU
        imported && !LauncherWork.busy && art == null -> LauncherStage.LOADING
        else -> LauncherStage.SETUP
    }
    val view = LocalView.current
    DisposableEffect(LauncherWork.busy) {
        view.keepScreenOn = LauncherWork.busy
        onDispose { view.keepScreenOn = false }
    }

    val importSteps: @Composable () -> Unit = {
        ImportSteps(
            folderDone = hasGogBinaries && archiveSize > 0L && !halfImported,
            oldCode = remember(LauncherWork.changes) { UserStorage.oldTranslationMark(context.filesDir).exists() },
            parts = arm64BatchCount,
            busy = LauncherWork.busy,
            progress = LauncherWork.progress,
            status = if (!LauncherWork.busy && art?.complete == false) "The game files could not be read. Choose the folder again."
            else if (!LauncherWork.busy && halfImported && LauncherWork.importStatus.isBlank())
                "The last import did not finish. Choose the folder again."
            else LauncherWork.importStatus,
            onPickInstall = { pickInstallFolder.launch(null) },
            onImportPreparedZip = { importPreparedZip.launch(arrayOf("application/zip", "*/*")) },
            onPrepareHere = if (canPrepareHere) ::prepareHere else null
        )
    }

    OpenBrosTheme(art ?: GameMenuArt()) {
        confirm?.let { ask -> ConfirmDialog(ask) { confirm = null } }
        LauncherWork.foundZip?.let { zip ->
            ConfirmDialog(
                Confirmation(
                    if (arm64BatchCount > 0) "Replace the translated code?" else "Use the prepared zip?",
                    "There is an openbros-prepared.zip in the folder, from " +
                        "${DateUtils.formatDateTime(context, zip.modifiedMs, DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_SHOW_TIME)}. " +
                        "It holds program code, so take it only if you made it yourself on your PC." +
                        if (arm64BatchCount == 0 && canPrepareHere) " Otherwise use Prepare Here." else "",
                    if (arm64BatchCount > 0) "Replace" else "Use It"
                ) { importZip(zip.uri, zip.stamp) }
            ) { LauncherWork.foundZip = null }
        }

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
                    modifier = Modifier.fillMaxSize().windowInsetsPadding(evenSafeInsets()),
                    label = "page"
                ) { current ->
                    when (current) {
                        LauncherPage.MENU -> MainMenu(
                            intro = intro,
                            focusOn = lastPage,
                            onPlay = { if (!LauncherWork.busy) onLaunchGame(config, artSeed, null) }, // not with half a game
                            onOpen = ::goTo,
                            onQuit = onQuit
                        ) { modifier ->
                            StatusLine(
                                modifier, config, activeMods.size, checks, issues.count { it.breaks },
                                LauncherWork.busy, LauncherWork.progress, LauncherWork.importStatus,
                                update, ::showUpdate,
                                modUpdates.count { new -> activeMods.any { it.fileName == new.fileName } }
                            ) { goTo(LauncherPage.MODS) }
                        }
                        LauncherPage.SAVES -> PageDialog(
                            current, counted(saves.count { !it.deleted }, "save"), { goTo(LauncherPage.MENU) }
                        ) {
                            SaveGamesPage(
                                saves = saves,
                                statusMessage = LauncherWork.saveStatus,
                                mirrorConfigured = config.saveMirrorTreeUri.isNotBlank(),
                                lastCopiedMs = remember(LauncherWork.changes) { SaveManager.lastMirrorTime(context) },
                                onImportSave = { importSaveLauncher.launch(arrayOf("*/*")) },
                                onExportSave = { slot ->
                                    exportPendingSave = slot.fileName
                                    exportSaveLauncher.launch(slot.fileName)
                                },
                                onExportAll = { exportAllLauncher.launch("openbros-saves.zip") },
                                onRestoreBackup = { slot, bak ->
                                    confirm = Confirmation(
                                        "Restore this backup?",
                                        "${slot.fileName} goes back to an older state. Its current version is kept as a backup.",
                                        "Restore"
                                    ) {
                                        inBackground({ SaveManager.restoreBackup(bak.file, slot.file).second }) {
                                            LauncherWork.saveStatus = it
                                        }
                                    }
                                },
                                onDeleteSlot = { slot ->
                                    confirm = Confirmation(
                                        "Delete ${slot.fileName}?",
                                        "It stays in the list as a backup that you can restore." +
                                            if (slot.backups.size == 3) " The oldest of its backups is removed." else "",
                                        "Delete"
                                    ) {
                                        inBackground({
                                            if (SaveManager.deleteSlotKeepingBackup(slot.file)) {
                                                "Deleted ${slot.fileName} (kept as a backup)"
                                            } else {
                                                "Delete failed"
                                            }
                                        }) { LauncherWork.saveStatus = it }
                                    }
                                },
                                onSyncMirror = { copySaves(quiet = false) }
                            )
                        }
                        LauncherPage.EDITOR -> PageDialog(
                            current, "Edit the brothers of a save", { goTo(LauncherPage.MENU) }
                        ) {
                            val state by produceState<EditorMods?>(null, installDir, dlcs, LauncherWork.changes) {
                                value = withContext(Dispatchers.IO) { EditorMods.read(installDir, context.filesDir, dlcs) }
                            }
                            EditorPage(
                                saves = remember(saves) { saves.filter { !it.deleted && it.header.valid } },
                                problemOf = { slot -> state.let { if (it == null) EditProblem("Looking at your mods...", true) else it.problemOf(slot) } },
                                onEdit = { slot ->
                                    val known = state
                                    if (!LauncherWork.busy && known != null) onLaunchGame(
                                        config.copy(activeProfile = known.profileFor(slot)), artSeed, slot.fileName.dropLast(4)
                                    )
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
                                checks = checks,
                                issues = issues,
                                updates = modUpdates,
                                onUpdate = ::showModUpdate,
                                onSelectProfile = { profile ->
                                    if (profile == BBModManager.CUSTOM) BBModManager.startCustom(context.filesDir, mods)
                                    updateConfig(config.copy(activeProfile = profile))
                                    ++LauncherWork.changes
                                },
                                onToggleMod = { mod, enabled ->
                                    // Only the player's own profile changes. The others hand their mods over to it.
                                    val hidden = BBModManager.hiddenAfterToggle(mods, mod.fileName, enabled)
                                    if (replacesCustom(hidden)) {
                                        confirm = Confirmation(
                                            "Replace your Custom profile?",
                                            "${config.activeProfile} itself stays as it is, so this change goes into Custom. " +
                                                "Custom has other mods on now, and that choice would be lost.",
                                            "Replace"
                                        ) { useInCustom(hidden) }
                                    } else {
                                        useInCustom(hidden)
                                    }
                                }
                            )
                        }
                        LauncherPage.OPTIONS -> PageDialog(
                            current, "Display, controls, saves and updates", { goTo(LauncherPage.MENU) }
                        ) {
                            OptionsPage(
                                config, ::updateConfig, { pickMirrorFolder.launch(null) },
                                update, updateStatus, ::showUpdate
                            ) { scope.launch { lookForUpdate(asked = true) } }
                        }
                        LauncherPage.FILES -> PageDialog(
                            current, "Import and prepare the game", { goTo(LauncherPage.MENU) }
                        ) {
                            PageList { item(key = "steps") { importSteps() } }
                        }
                        LauncherPage.STORAGE -> PageDialog(
                            current, "Caches and backups", { goTo(LauncherPage.MENU) }
                        ) {
                            StoragePage(context, LauncherWork.changes, { confirm = it }) { clear ->
                                // One job at a time: an import may be writing there.
                                inBackground({ clear(); "" }) { if (it.isNotEmpty()) Toast.makeText(context, it, Toast.LENGTH_LONG).show() }
                            }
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
        text = { Text(ask.text, Modifier.verticalScroll(rememberScrollState())) },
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
    statusLine: @Composable (Modifier) -> Unit
) {
    val art = LocalGameMenuArt.current
    BoxWithConstraints(Modifier.fillMaxSize()) {
        if (maxHeight < 540.dp && maxWidth > maxHeight) {
            val rowHeight = ((maxHeight - 50.dp) / 8.3f).coerceIn(38.dp, 52.dp)
            Row(Modifier.fillMaxSize()) {
                Column(
                    Modifier.weight(1f).fillMaxHeight().padding(16.dp),
                    horizontalAlignment = Alignment.CenterHorizontally
                ) {
                    OpenBrosLogo(Modifier.weight(1f).fillMaxWidth().introDrop(intro, 0, 14.dp))
                    statusLine(Modifier.introDrop(intro, 5, 0.dp))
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
                    MenuButtons(intro, focusOn, unit * 3.85f, textSize, onPlay, onOpen, onQuit)
                }
            }
            statusLine(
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
    Entry(LauncherPage.entries.size + 1, "Quit", null, onQuit)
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

/** One quiet line under the logo; a running import shows its progress there. */
@Composable
private fun StatusLine(
    modifier: Modifier,
    config: OpenBrosConfig,
    enabledMods: Int,
    checks: List<PackCheck>,
    clashes: Int,
    busy: Boolean,
    progress: Float,
    status: String,
    update: AvailableUpdate?,
    onUpdate: (AvailableUpdate) -> Unit,
    modUpdates: Int,
    onModUpdates: () -> Unit
) {
    val mods = when (enabledMods) {
        0 -> "No mods"
        1 -> "1 mod"
        else -> "$enabledMods mods"
    }
    Column(
        modifier.widthIn(max = 340.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        Text(
            if (busy && status.isNotBlank()) status
            else "${config.activeProfile}  •  $mods  •  v${BuildConfig.VERSION_NAME}",
            color = LocalObsColors.current.textPrimary,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            style = MaterialTheme.typography.bodySmall.copy(shadow = TextShadow)
        )
        val check = checks.firstOrNull { it.problems > 0 }
        if (!busy && (check != null || clashes > 0)) {
            Text(
                if (check != null) "${check.pack.name} needs ${check.problems} more ${if (check.problems == 1) "part" else "parts"}: see Mods"
                else "$clashes mod ${if (clashes == 1) "problem" else "problems"}: see Mods",
                color = LocalObsColors.current.danger,
                style = MaterialTheme.typography.bodySmall.copy(shadow = TextShadow)
            )
        }
        if (busy) BusyBar(progress)
        if (update != null && !busy) SmallButton("Update: ${update.versionLabel}", { onUpdate(update) })
        else if (modUpdates > 0 && !busy) SmallButton(counted(modUpdates, "mod update"), onModUpdates)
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

/** The camera is on one side only; both sides get its room, so that everything stays in the middle. */
@Composable
private fun evenSafeInsets(): WindowInsets {
    val safe = WindowInsets.safeDrawing
    val density = LocalDensity.current
    val direction = LocalLayoutDirection.current
    val side = maxOf(safe.getLeft(density, direction), safe.getRight(density, direction))
    return safe.union(WindowInsets(left = side, right = side))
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
            .windowInsetsPadding(evenSafeInsets())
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

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun ImportSteps(
    folderDone: Boolean,
    oldCode: Boolean,
    parts: Int,
    busy: Boolean,
    progress: Float,
    status: String,
    onPickInstall: () -> Unit,
    onImportPreparedZip: () -> Unit,
    onPrepareHere: (() -> Unit)?
) {
    val colors = LocalObsColors.current

    @Composable
    fun Step(title: String, text: String, state: String, done: Boolean, buttons: @Composable () -> Unit) {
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
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) { buttons() }
            }
        }
    }
    // It opens above the buttons that start the work, which may be further down the page.
    val progressCard = remember { BringIntoViewRequester() }
    LaunchedEffect(busy) {
        if (!busy && status.isBlank()) return@LaunchedEffect
        delay(400) // until the card has opened
        progressCard.bringIntoView()
    }
    Column {
        AnimatedVisibility(busy || status.isNotBlank(), Modifier.bringIntoViewRequester(progressCard)) {
            MenuCard(Modifier.padding(bottom = 10.dp).fillMaxWidth()) {
                if (status.isNotBlank()) {
                    Text(status, color = colors.textPrimary, style = MaterialTheme.typography.bodyMedium)
                }
                if (busy) BusyBar(progress)
                if (busy && LauncherWork.stoppable) {
                    SmallButton("Stop", LauncherWork::stop, Modifier.padding(top = 10.dp).align(Alignment.End))
                }
            }
        }
        Step(
            "1. Your game",
            if (onPrepareHere != null) "Choose your Battle Brothers folder (GOG version). OpenBros then prepares the game by itself."
            else "Choose your Battle Brothers folder (GOG version). OpenBros asks before it uses a prepared zip inside it.",
            if (folderDone) "Game files are in place" else "Not imported yet",
            folderDone
        ) {
            SmallButton(if (folderDone) "Sync Again" else "Choose Folder", onPickInstall, Modifier.width(158.dp), enabled = !busy)
        }
        Spacer(Modifier.height(10.dp))
        Step(
            "2. Translated code",
            when {
                oldCode -> "Made with an older OpenBros. It works, but some mods can crash it until you prepare it again, here or on your PC."
                onPrepareHere != null -> "Prepare the game on this device, or import the openbros-prepared.zip you made on your PC."
                else -> "Import the openbros-prepared.zip you made on your PC from the same copy of the game."
            },
            if (parts > 0) "$parts parts installed" else "Not prepared yet",
            parts > 0
        ) {
            if (onPrepareHere != null) {
                SmallButton("Prepare Here", onPrepareHere, Modifier.width(158.dp), enabled = !busy && folderDone)
            }
            SmallButton("Import Zip", onImportPreparedZip, Modifier.width(158.dp), enabled = !busy)
        }
    }
}

/** Unpacks a prepared zip that belongs to the imported game. Returns what to tell the player. */
private fun importPreparedCode(context: Context, stream: InputStream, installDir: File, stamp: String): String {
    val res = PreparedZipVerifier.verifyAndExtract(
        zipStream = stream,
        soDir = UserStorage.recompSoCacheDir(context.filesDir),
        expectedSourceHashes = PreparedZipVerifier.installedSourceHashes(installDir),
        isCancelled = { LauncherWork.stopped },
        pgoProfileDest = UserStorage.pgoProfileFile(context.filesDir)
    )
    if (!res.ok) return "The zip was refused: ${res.error}"
    UserStorage.oldTranslationMark(context.filesDir).delete()
    UserStorage.importedZipMark(context.filesDir).writeText(stamp)
    return "Translated code imported (${res.partsImported} parts)."
}

private const val PREPARING = "Preparing the game for this device. This takes several minutes."

private fun translator(context: Context) = PhoneTranslator.program(context.applicationInfo.nativeLibraryDir)

/** Translates the imported game here, without a PC. Returns what to tell the player. */
private fun prepareOnPhone(context: Context, installDir: File): String {
    val memory = ActivityManager.MemoryInfo()
    context.getSystemService(ActivityManager::class.java).getMemoryInfo(memory)
    LauncherWork.report(-1f, PREPARING)
    val result = PhoneTranslator.run(
        program = translator(context),
        installDir = installDir,
        workDir = PhoneTranslator.workDir(context.filesDir),
        soDir = UserStorage.recompSoCacheDir(context.filesDir),
        jobs = PhoneTranslator.jobs(Runtime.getRuntime().availableProcessors(), memory.availMem, memory.totalMem),
        isCancelled = { LauncherWork.stopped }
    ) { done, all, secondsLeft ->
        val left = when {
            secondsLeft < 0 -> ""
            secondsLeft < 60 -> " Less than a minute left."
            else -> " About ${(secondsLeft + 59) / 60} min left."
        }
        LauncherWork.report(done.toFloat() / all.coerceAtLeast(1), "Preparing the game: $done of $all parts.$left")
        PrepForegroundService.updateProgress(context, "$done of $all parts.$left")
    }
    if (result.ok) {
        UserStorage.oldTranslationMark(context.filesDir).delete()
        UserStorage.importedZipMark(context.filesDir).delete()
    }
    return result.message
}

/** Is there while game files are replaced: until that is done, they may be of two versions. */
private fun unfinishedImport(installDir: File) = File(installDir, "import_unfinished")

private val PROGRAMS = listOf("BattleBrothers.exe", "msvcp140.dll", "vcruntime140.dll")

/** Copies the needed game files into the app, then the prepared zip if it lies next to them. */
private fun importGameFolder(context: Context, treeUri: Uri, destInstallDir: File, replaceAll: Boolean): String {
    val root = DocumentFile.fromTreeUri(context, treeUri) ?: return "Could not open that folder."
    val top = root.listFiles()
    fun filesIn(folder: String) = top.firstOrNull { it.isDirectory && it.name.equals(folder, ignoreCase = true) }
        ?.listFiles().orEmpty().filter { it.isFile }

    // The game's own files get the names that the game and the native code look for, whatever case they have.
    val binaries = filesIn("win32").mapNotNull { doc ->
        PROGRAMS.firstOrNull { it.equals(doc.name, ignoreCase = true) }?.let { doc to it }
    }.distinctBy { it.second }
    val data = filesIn("data").mapNotNull { doc ->
        val name = doc.name.orEmpty()
        when {
            '/' in name || '\\' in name -> null // a folder app that names a file so means another place
            name.endsWith(".dat", ignoreCase = true) -> doc to name.lowercase()
            EditorFiles.isOurs(name) -> null // each version of the app brings its own
            name.endsWith(".zip", ignoreCase = true) -> doc to name
            else -> null
        }
    }.distinctBy { it.second.lowercase() }
    val program = binaries.firstOrNull { it.second == PROGRAMS[0] }?.first
    if (program != null && context.contentResolver.openInputStream(program.uri)?.use(GameProgram::isSteamLocked) == true) return GameProgram.STEAM_COPY
    if (binaries.size < PROGRAMS.size || data.none { it.second == "data_001.dat" }) {
        return "This is not the game folder. Choose the one that contains \"win32\" and \"data\"."
    }

    val dataDir = File(destInstallDir, "data")
    val todo = (binaries.map { (doc, name) -> doc to File(destInstallDir, "win32/$name") } +
        data.map { (doc, name) -> doc to File(dataDir, name) })
        .filter { (src, dst) ->
            replaceAll || !dst.isFile || dst.length() != src.length() ||
                (dst.name.endsWith(".zip", ignoreCase = true) && src.lastModified() > dst.lastModified()) // an updated mod
        }
    val total = todo.sumOf { (src, _) -> src.length() }.coerceAtLeast(1L)
    destInstallDir.mkdirs()
    if (total > destInstallDir.usableSpace) {
        return "Not enough free space: ${(total - destInstallDir.usableSpace) / 1048576 + 1} MB more are needed."
    }
    val zipsBefore = dataDir.list().orEmpty().filterTo(HashSet()) { it.endsWith(".zip", ignoreCase = true) }
    val mods = data.map { it.second }.toSet()
    BBModManager.keepOff(context.filesDir, zipsBefore, mods.filterTo(HashSet()) { it.endsWith(".zip", ignoreCase = true) })
    val unfinished = unfinishedImport(destInstallDir)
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
                FileOutputStream(part).use { out ->
                    while (true) {
                        if (LauncherWork.stopped) return "Stopped. Choose the folder again to go on."
                        val n = input.read(buf)
                        if (n <= 0) break
                        out.write(buf, 0, n)
                        done += n
                        val percent = done * 100L / total
                        if (percent != shown) {
                            shown = percent
                            LauncherWork.report((percent / 100f).coerceAtMost(1f))
                            PrepForegroundService.updateProgress(context, "Copying the game into the app: $percent%")
                        }
                    }
                    out.fd.sync()
                }
            }
            if (src.length() > 0L && part.length() != src.length()) return "Could not read all of ${src.name}."
            if (!dst.name.endsWith(".zip", ignoreCase = true)) unfinished.createNewFile()
            if (!part.renameTo(dst)) return "Could not store ${src.name}."
        } finally {
            part.delete()
        }
    }
    unfinished.delete()
    // A mod that was updated or removed there: with both versions here, the older one could win.
    val zipsNow = dataDir.listFiles().orEmpty().filter { it.name.endsWith(".zip", ignoreCase = true) && !EditorFiles.isOurs(it.name) }
    val gone = zipsNow.filter { it.name !in mods }
        .count { it.delete() }
    BBModManager.scanMods(destInstallDir, context.filesDir, "Vanilla") // reads the new ones here, not when they are shown

    val copied = "Game folder synced (${counted(todo.size, "file")} copied" + (if (gone > 0) ", ${counted(gone, "old mod")} removed" else "") + ")."
    val has = PreparedZipVerifier.partsIn(UserStorage.recompSoCacheDir(context.filesDir)) > 0
    val zip = top.firstOrNull { it.isFile && it.name.equals("openbros-prepared.zip", ignoreCase = true) }
    if (zip == null) {
        val fits = has && todo.none { (_, dst) -> dst.name in PROGRAMS }
        return if (fits || !translator(context).canExecute()) copied else "$copied ${prepareOnPhone(context, destInstallDir)}"
    }
    val stamp = "${zip.length()}:${zip.lastModified()}"
    val same = has && runCatching { UserStorage.importedZipMark(context.filesDir).readText() == stamp }.getOrDefault(false)
    if (!same || todo.any { (_, dst) -> dst.name in PROGRAMS }) {
        // Never without asking: it is program code, and a mod's download could have brought it along.
        val found = LauncherWork.FoundZip(zip.uri, stamp, zip.lastModified())
        Handler(Looper.getMainLooper()).post { LauncherWork.foundZip = found }
    }
    return copied
}

@Composable
private fun ModsPage(
    config: OpenBrosConfig,
    dlcs: List<BBDlcStatus>,
    mods: List<BBModEntry>,
    checks: List<PackCheck>,
    issues: List<ModIssue>,
    updates: List<ModUpdate>,
    onUpdate: (ModUpdate, String) -> Unit,
    onSelectProfile: (String) -> Unit,
    onToggleMod: (BBModEntry, Boolean) -> Unit
) {
    val colors = LocalObsColors.current
    val vanilla = config.activeProfile.equals("Vanilla", ignoreCase = true)
    val preset = ModPacks.of(config.activeProfile) != null
    val custom = !vanilla && !preset // where two versions of a mod are told apart
    val context = LocalContext.current
    PageList {
        item(key = "profiles") {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                // Not an item of its own: one that comes in later would be above what is shown. Mods that are on come first.
                val newer = mods.sortedByDescending { it.enabled }.mapNotNull { mod -> updates.firstOrNull { it.fileName == mod.fileName }?.let { mod to it } }
                if (newer.isNotEmpty()) ModUpdatesCard(newer, onUpdate)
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
                    when {
                        vanilla -> "Vanilla plays without mods. Pick another profile to switch mods on."
                        preset -> "${config.activeProfile} has just the mods that it needs on. If you switch one, your " +
                            "change goes into Custom and this profile stays as it is."
                        else -> "Your own choice of mods. Turning one off never deletes it."
                    },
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
        if (issues.isNotEmpty()) item(key = "issues") { CompatCard(issues) }
        // In Custom, where both big mods can be on, only what is wrong with them.
        items(checks.filter { preset || it.problems > 0 }, key = { "pack/${it.pack.name}" }) { PackCard(it) }
        items(mods, key = { "mod/${it.fileName}" }) { mod ->
            MenuCard(Modifier.fillMaxWidth().animateItem()) {
                SwitchRow(
                    label = mod.displayName + if (mod.isFramework) " (framework)" else "",
                    checked = mod.enabled,
                    onChange = { onToggleMod(mod, it) },
                    detail = (if (custom) "${mod.fileName} • " else "") + Formatter.formatShortFileSize(context, mod.sizeBytes),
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
private fun ModUpdatesCard(updates: List<Pair<BBModEntry, ModUpdate>>, onUpdate: (ModUpdate, String) -> Unit) {
    val colors = LocalObsColors.current
    MenuCard(Modifier.fillMaxWidth()) {
        Text("${counted(updates.size, "mod update")} available", color = colors.accent, style = MaterialTheme.typography.titleMedium)
        updates.forEach { (mod, new) ->
            Row(
                Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(Modifier.weight(1f)) {
                    Text(mod.displayName + if (mod.enabled) "" else " (off)", color = colors.textPrimary)
                    Text(
                        "${new.has} to ${new.newest}  \u2022  ${new.pages.joinToString(" or ") { it.site }}",
                        color = colors.textSecondary,
                        style = MaterialTheme.typography.bodySmall
                    )
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    new.pages.forEach { page ->
                        SmallIconButton(
                            if (page.onNexus) R.drawable.ic_nexus_mods else R.drawable.ic_github,
                            "${mod.displayName} on ${page.site}",
                            { onUpdate(new.copy(page = page), mod.displayName) }
                        )
                    }
                }
            }
        }
    }
}

/** Mods that do not go together. It only tells: the player decides. */
@Composable
private fun CompatCard(issues: List<ModIssue>) {
    val colors = LocalObsColors.current
    val breaks = issues.count { it.breaks }
    MenuCard(Modifier.fillMaxWidth()) {
        Text(
            when {
                breaks == 1 -> "1 problem can keep the game from starting"
                breaks > 1 -> "$breaks problems can keep the game from starting"
                else -> "These mods may behave oddly"
            },
            color = if (breaks > 0) colors.danger else colors.textPrimary,
            style = MaterialTheme.typography.titleMedium
        )
        issues.sortedByDescending { it.breaks }.forEach {
            Text("•  ${it.text}", color = if (it.breaks) colors.textPrimary else colors.textSecondary)
        }
    }
}

/** What a big mod needs, and what of it is missing. */
@Composable
private fun PackCard(check: PackCheck) {
    val colors = LocalObsColors.current
    val missing = check.parts.count { it.state == PartState.MISSING }
    val off = check.parts.count { it.state == PartState.OFF }
    MenuCard(Modifier.fillMaxWidth()) {
        Text(
            when {
                missing > 0 -> "${check.pack.name}: $missing of ${check.parts.size} required parts missing"
                off > 0 -> "${check.pack.name}: $off required ${if (off == 1) "mod is" else "mods are"} off"
                else -> "${check.pack.name}: everything it needs is there"
            },
            color = if (check.problems > 0) colors.danger else colors.ok,
            style = MaterialTheme.typography.titleMedium
        )
        if (check.problems > 0) {
            check.parts.forEach { part ->
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween) {
                    Text(part.name, color = colors.textPrimary)
                    Text(
                        when (part.state) { PartState.ON -> "Found"; PartState.OFF -> "Off"; PartState.MISSING -> "Missing" },
                        color = if (part.state == PartState.ON) colors.ok else colors.danger
                    )
                }
            }
            Text(
                if (missing > 0) "Put the missing mod zips into the game's data folder, then use Sync Again in Game Files."
                else "Switch them on below.",
                color = colors.textSecondary,
                style = MaterialTheme.typography.bodySmall
            )
        }
    }
}

@Composable
private fun OptionsPage(
    config: OpenBrosConfig,
    onConfigChange: (OpenBrosConfig) -> Unit,
    onPickMirror: () -> Unit,
    update: AvailableUpdate?,
    updateStatus: String,
    onUpdate: (AvailableUpdate) -> Unit,
    onLookForUpdate: () -> Unit
) {
    val colors = LocalObsColors.current
    PageList {
        item(key = "display") {
            MenuCard(Modifier.fillMaxWidth()) {
                Text("Display", color = colors.accent, style = MaterialTheme.typography.titleMedium)
                // Saved when the finger lifts, so dragging stays smooth.
                var scale by remember(config.uiScalePercent) { mutableFloatStateOf(config.uiScalePercent.toFloat()) }
                SwitchRow(
                    "Scaled menus", config.scaledUi, { onConfigChange(config.copy(scaledUi = it)) },
                    "The game's menus fit this screen. Off: the size they have on a PC"
                )
                if (config.scaledUi) {
                    MenuSlider(
                        "Game menu size", "${scale.roundToInt()}%", scale, 60f..100f, { scale = it },
                        onDone = { onConfigChange(config.copy(uiScalePercent = scale.roundToInt())) }
                    )
                    var battle by remember(config.battleButtonPercent) { mutableFloatStateOf(config.battleButtonPercent.toFloat()) }
                    MenuSlider(
                        "Battle buttons", "${battle.roundToInt()}%", battle, 100f..200f, { battle = (it / 5f).roundToInt() * 5f },
                        onDone = { onConfigChange(config.copy(battleButtonPercent = battle.roundToInt())) }
                    )
                }
                Text("Frame rate", color = colors.textPrimary)
                val screen = LocalContext.current
                val rates = remember { ScreenRates.choices(screen) + 0 }
                ButtonRow {
                    rates.forEach { cap ->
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
            }
        }
        item(key = "safe") {
            MenuCard(Modifier.fillMaxWidth()) {
                Text("If something goes wrong", color = colors.accent, style = MaterialTheme.typography.titleMedium)
                val safe = !config.fitWindows && !config.fastCode && !config.editorInGame
                SwitchRow(
                    "Safe mode", safe,
                    { onConfigChange(config.copy(fitWindows = !it, fastCode = !it, editorInGame = false)) },
                    "Turns off what OpenBros adds to the game: slower, but closest to the PC"
                )
                SwitchRow(
                    "Fit windows to the screen", config.fitWindows, { onConfigChange(config.copy(fitWindows = it)) },
                    "Moves and shrinks windows that are cut off, also those of mods"
                )
                SwitchRow(
                    "Speed-ups", config.fastCode, { onConfigChange(config.copy(fastCode = it)) },
                    "Native code for slow parts of the game, and a store of unpacked pictures"
                )
                SwitchRow(
                    "OpenBreditor in the game's menu", config.editorInGame, { onConfigChange(config.copy(editorInGame = it)) },
                    "Off: it is loaded only when you open a save in OpenBreditor. Some mods refuse to start with an editor"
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
        item(key = "updates") {
            MenuCard(Modifier.fillMaxWidth()) {
                Text("Updates", color = colors.accent, style = MaterialTheme.typography.titleMedium)
                SwitchRow(
                    "Tell me about new versions", config.updateCheck, { onConfigChange(config.copy(updateCheck = it)) },
                    "For OpenBros and your mods. Asks GitHub and Nexus Mods at most twice a day. You have v${BuildConfig.VERSION_NAME}"
                )
                if (updateStatus.isNotBlank()) {
                    Text(updateStatus, color = colors.textSecondary, style = MaterialTheme.typography.bodySmall)
                }
                if (update != null) SmallButton("Update: ${update.versionLabel}", { onUpdate(update) })
                else SmallButton("Check Now", onLookForUpdate)
            }
        }
    }
}

private class StorageSizes(val pictures: Long, val code: Long, val unfinished: Long, val backups: Long)

@Composable
private fun StoragePage(
    context: Context,
    refreshTick: Int,
    onConfirm: (Confirmation) -> Unit,
    /** Runs this off the main thread. */
    onClear: (() -> Unit) -> Unit
) {
    val sizes by produceState<StorageSizes?>(null, refreshTick) {
        value = withContext(Dispatchers.IO) {
            StorageSizes(
                UserStorage.dirSizeBytes(UserStorage.pictureCacheDir(context.cacheDir)),
                UserStorage.dirSizeBytes(UserStorage.recompSoCacheDir(context.filesDir)),
                UserStorage.dirSizeBytes(PhoneTranslator.workDir(context.filesDir)),
                SaveManager.backupBytesUsed(context.filesDir)
            )
        }
    }

    fun megabytes(bytes: Long?): String = if (bytes == null) "…" else "%.1f MB".format(bytes / 1048576.0)
    PageList {
        item(key = "assets") {
            StorageCard("Unpacked pictures", megabytes(sizes?.pictures), "Make the game start faster. Made again when needed", "Clear") {
                onClear { UserStorage.clearDirContents(UserStorage.pictureCacheDir(context.cacheDir)) }
            }
        }
        if ((sizes?.unfinished ?: 0L) > 0L) item(key = "unfinished") {
            StorageCard("Unfinished preparation", megabytes(sizes?.unfinished), "Lets Prepare Here go on where it stopped", "Clear") {
                onClear { PhoneTranslator.workDir(context.filesDir).deleteRecursively() }
            }
        }
        item(key = "code") {
            StorageCard("Translated code", megabytes(sizes?.code), "Needed to play", "Remove") {
                onConfirm(Confirmation(
                    "Remove the translated game code?",
                    "The game cannot start until you prepare it again in Game Files, or import a prepared zip.",
                    "Remove"
                ) {
                    onClear { UserStorage.clearDirContents(UserStorage.recompSoCacheDir(context.filesDir)) }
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
                    onClear { SaveManager.clearAllBackups(context.filesDir) }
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
