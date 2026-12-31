package org.openbros.android

import android.annotation.SuppressLint
import android.content.Context
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.os.Process
import android.os.SystemClock
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.util.Log
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewConfiguration
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.webkit.WebView
import android.widget.FrameLayout
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.ComposeView
import org.openbros.android.launcher.BBModManager
import org.openbros.android.launcher.EditorFiles
import org.openbros.android.launcher.QuickOptionsStore
import org.openbros.android.launcher.UserStorage
import org.openbros.android.launcher.ui.GameMenuArt
import org.openbros.android.launcher.ui.LauncherGamepadKeys
import org.openbros.android.launcher.ui.OpenBrosTheme
import org.openbros.recomp.CoherentWebViewBridge
import org.openbros.recomp.CoherentWebViewBridge.WorldPointer
import java.io.File
import java.util.concurrent.atomic.AtomicInteger
import kotlin.concurrent.thread
import kotlin.math.roundToInt
import org.openbros.android.GameController.Companion.VK_ESCAPE

/**
 * Isolated `:recomp` game host activity (M3–M8 + Full ARM64 Runtime, Compose Overlays & Gamepad).
 *
 * Layered architecture:
 *  1. Bottom layer: `SurfaceView` hosting the native Android OpenGL ES 3.2 context + ARM64
 *     Battle Brothers `GuestSession` via `OpenBrosNative` (`libopenbros_jni.so`) with automatic
 *     widescreen/aspect-ratio scaling and low-latency AAudio playback.
 *  2. Middle layer: Transparent hardware-accelerated `WebView` powered by `CoherentWebViewBridge`
 *     streaming `coui://` assets straight out of `data_001.dat..data_010.dat` and enabled mods,
 *     bridging `window.engine.call` / `trigger` bidirectionally with the guest Squirrel VM.
 *  3. Top layer: Compose container for the quick options (F11, or View held on a controller). The game is
 *     played with touch alone, or with a controller ([GameController]), or with mouse and keyboard.
 */
class RecompGameActivity : ComponentActivity(), SurfaceHolder.Callback, OpenBrosNative.NativeCallback {

    private lateinit var rootContainer: FrameLayout
    private lateinit var gameSurfaceView: SurfaceView
    private lateinit var coherentWebView: WebView
    private lateinit var coherentBridge: CoherentWebViewBridge
    private lateinit var overlayContainer: FrameLayout
    private lateinit var inputRouter: GameInputRouter
    private lateinit var composeHud: ComposeView
    private lateinit var controller: GameController

    private var requestedFpsCap: Int = 60
    private var activeProfile: String = "Vanilla"
    private var currentSurfaceWidth: Int = 1920
    private var currentSurfaceHeight: Int = 1080
    private var nativeSession: Int = 0
    private var ironmanBackup: Boolean = true

    private var textFieldY = 0f // of the page's height
    private var keyboardHeight = 0

    private val deadKeyAccumulator = NativeKeyboardMapper.DeadKeyAccumulator()

    private var quickOptionsState by mutableStateOf(QuickOptionsState())
    private var showQuickOptions by mutableStateOf(false)
    private var showKeyboard by mutableStateOf(false)
    private var realKeyboard by mutableStateOf(false)
    private var editorOpen by mutableStateOf(false)
    private var keyboardDown by mutableStateOf(emptySet<Int>())
    private val heldKeys = HeldKeys(KEYBOARD_MODIFIERS, ::sendKeyboardKey)
    private var fastCode = true // as it was when this game started
    private var stopReason by mutableStateOf<String?>(null)
    private var loading by mutableStateOf(true)
    private var art by mutableStateOf(GameMenuArt())

    internal companion object {
        /** Game screens that exist in this process. */
        val openScreens = AtomicInteger()

        /** Name of a save, without `.sav`, to load and to open in OpenBreditor. */
        const val EXTRA_EDIT_SAVE = "edit_save"
    }

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    @SuppressLint("SetJavaScriptEnabled", "ClickableViewAccessibility")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        openScreens.incrementAndGet()
        if (savedInstanceState != null) {
            // Android ended the process in the background and reopens this screen, but the game is gone.
            // Back to the launcher instead of a new game that looks like a lost one.
            finish()
            return
        }

        requestedFpsCap = intent.getIntExtra("fps_cap", 60)
        ironmanBackup = intent.getBooleanExtra("ironman_crash_backup", true)
        activeProfile = intent.getStringExtra("profile").orEmpty().ifBlank { "Vanilla" }
        quickOptionsState = (QuickOptionsStore.load(filesDir) ?: QuickOptionsState()).copy(
            uiScale = intent.getIntExtra("ui_scale_percent", 100).coerceIn(60, 100) / 100f,
            scaledUi = intent.getBooleanExtra("scaled_ui", true),
            battleButtons = intent.getIntExtra("battle_button_percent", 100).coerceIn(100, 200) / 100f,
            fpsCap = requestedFpsCap,
            hapticsEnabled = intent.getBooleanExtra("combat_haptics", true),
            fitWindows = intent.getBooleanExtra("fit_windows", true),
            fastCode = intent.getBooleanExtra("fast_code", true),
            editorInGame = intent.getBooleanExtra("editor_in_game", false)
        )

        configureFullscreenAndCutouts()
        ScreenRates.apply(this, requestedFpsCap)
        GameKeepAliveService.start(this)

        val installDir = File(filesDir, "bb/install")
        // Only when it is wanted: some mods refuse to run together with an editor.
        val withEditor = quickOptionsState.editorInGame || intent.getStringExtra(EXTRA_EDIT_SAVE) != null
        val editor = if (withEditor) EditorFiles.load(this) else EditorFiles.Editor(ByteArray(0), "")
        EditorFiles.install(installDir, editor.script)
        val fitWindows = quickOptionsState.fitWindows
        fastCode = quickOptionsState.fastCode
        OpenBrosNative.callback = this
        if (OpenBrosNative.loaded) {
            val hidden = BBModManager.computeEffectiveHideList(installDir, filesDir, activeProfile)
            OpenBrosNative.nativeSetHiddenMods(hidden.toTypedArray())
        }

        thread(name = "MenuArt") {
            val mods = BBModManager.scanMods(installDir, filesDir, activeProfile)
            val loaded = GameMenuArt.load(installDir, mods, File(cacheDir, "menu_fonts"), intent.getIntExtra("art_seed", 0), inGame = true)
            runOnUiThread { art = if (loading) loaded else loaded.copy(background = null) }
        }

        rootContainer = AspectFrameLayout(this, intent.getStringExtra("aspect_mode") == "fit_16_9")
        rootContainer.setBackgroundColor(Color.BLACK)
        onBackPressedDispatcher.addCallback(this) {
            when {
                stopReason != null -> finish()
                showQuickOptions -> toggleQuickOptions()
                showKeyboard -> hideKeyboard()
                coherentBridge.editorOpen -> coherentBridge.editorBack()
                // Escape closes a dialog of the game or opens its own menu.
                nativeSession != 0 && coherentBridge.pageReady -> sendSyntheticKeyTap(VK_ESCAPE)
                else -> showQuickOptions = true // still loading: the way out
            }
        }

        gameSurfaceView = SurfaceView(this).apply {
            holder.addCallback(this@RecompGameActivity)
        }
        rootContainer.addView(
            gameSurfaceView,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        coherentWebView = WebView(this).apply {
            setBackgroundColor(Color.TRANSPARENT)
        }
        coherentBridge = CoherentWebViewBridge(
            webView = coherentWebView,
            assetLoader = { vpath ->
                if (OpenBrosNative.loaded) OpenBrosNative.nativeReadCouiAsset(vpath) else null
            },
            onEngineCall = { callId, name, argsJson ->
                if (OpenBrosNative.loaded) {
                    OpenBrosNative.nativeOnCoherentCall(callId, name, argsJson)
                }
            },
            editorPage = { editor.page },
            fitWindows = fitWindows,
            onTextFocus = ::showSoftKeyboard,
            onPageLost = {
                loading = false
                stopReason = "Android ended the game's menus. This happens when the phone runs out of memory."
                GameKeepAliveService.stop(this)
                // The game must not go on without its menus: it could end the campaign and delete an Ironman save.
                val session = nativeSession
                if (session != 0) Thread { OpenBrosNative.nativeStopSession(session) }.start()
            },
            onReady = {
                // `endLoading` normally comes with the main menu. This is for a page that never says it is there.
                rootContainer.postDelayed(::endLoading, 180_000)
                intent.getStringExtra(EXTRA_EDIT_SAVE)?.let(coherentBridge::startEditor)
                intent.removeExtra(EXTRA_EDIT_SAVE) // once, not each time the page loads
                // The window may have changed its size while the game started.
                coherentBridge.logicalWidth = OpenBrosNative.nativeLogicalWidth(currentSurfaceWidth, currentSurfaceHeight)
            }
        )
        coherentBridge.attach()

        rootContainer.addView(
            coherentWebView,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        inputRouter = GameInputRouter(
            context = this,
            webView = coherentWebView,
            bridge = coherentBridge,
            toGame = ::sendPointerToGame,
            onCursorMoved = { _, _ ->
                controller.leave()
            },
            onPointerOverPage = { x, y ->
                coherentBridge.setWorldPointer(WorldPointer.OFF)
                if (OpenBrosNative.loaded) OpenBrosNative.nativeOnPointerOverPage(x, y)
            }
        )
        rootContainer.addView(
            inputRouter,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        val cursorSize = (18 * resources.displayMetrics.density).toInt()
        val padCursor = View(this).apply {
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(Color.argb(70, 240, 185, 78))
                setStroke((2.5f * resources.displayMetrics.density).roundToInt(), Color.rgb(240, 185, 78))
            }
            visibility = View.GONE
        }
        rootContainer.addView(padCursor, FrameLayout.LayoutParams(cursorSize, cursorSize))
        controller = GameController(
            context = this,
            bridge = coherentBridge,
            cursor = padCursor,
            openQuickOptions = { if (!showQuickOptions) toggleQuickOptions() },
            screen = { currentSurfaceWidth to currentSurfaceHeight },
        )

        coherentBridge.onFirstScreen = ::endLoading
        coherentBridge.onOpenOptions = { if (!showQuickOptions) toggleQuickOptions() }
        coherentBridge.onEditor = { open ->
            editorOpen = open
            letKeysGo() // the editor gets them now, the game never hears that they were let go
        }

        overlayContainer = FrameLayout(this)
        composeHud = ComposeView(this).apply {
            setContent {
                OpenBrosTheme(art) {
                    GameLoadingOverlay(visible = loading && stopReason == null)
                    stopReason?.let { GameStoppedOverlay(details = it, onLeave = { finish() }) }
                    val gameInFront = !loading && !showQuickOptions && stopReason == null
                    ScreenKeyboardButton(gameInFront && !editorOpen && quickOptionsState.keyboardButton && !showKeyboard && !realKeyboard) { showKeyboard = true }
                    ScreenKeyboard(
                        visible = gameInFront && showKeyboard,
                        down = keyboardDown,
                        onKey = ::onKeyboardKey,
                        onHide = { hideKeyboard() },
                    )
                    QuickOptionsOverlay(
                        visible = showQuickOptions && stopReason == null,
                        state = quickOptionsState,
                        onUpdate = ::applyQuickOptions,
                        onDismiss = { if (showQuickOptions) toggleQuickOptions() },
                        onShowKeyboard = {
                            showKeyboard = true
                            if (showQuickOptions) toggleQuickOptions()
                        },
                        onExitToLauncher = { finish() }
                    )
                }
            }
        }
        overlayContainer.addView(
            composeHud,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        rootContainer.addView(
            overlayContainer,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            rootContainer.setOnApplyWindowInsetsListener { _, insets ->
                val before = keyboardHeight
                keyboardHeight = insets.getInsets(WindowInsets.Type.ime()).bottom
                if (before > 0 && keyboardHeight == 0) softKeyboardAsked = false // put away with Back: the next tap brings it again
                keepTextFieldVisible()
                insets
            }
        }

        setContentView(rootContainer)
        lookForRealKeyboard(resources.configuration)
        applyQuickOptions(quickOptionsState)
        getSystemService(PowerManager::class.java)?.addThermalStatusListener(mainExecutor, onHeat)
    }

    private var heat = PowerManager.THERMAL_STATUS_NONE

    /** The native side then draws fewer frames, until the phone has cooled down. */
    private val onHeat = PowerManager.OnThermalStatusChangedListener { status ->
        if (OpenBrosNative.loaded) OpenBrosNative.nativeSetThermalStatus(status)
        fun limit(at: Int) = when {
            at >= PowerManager.THERMAL_STATUS_CRITICAL -> 30
            at >= PowerManager.THERMAL_STATUS_SEVERE -> 60
            else -> Int.MAX_VALUE
        }
        val wanted = if (requestedFpsCap == 0) Int.MAX_VALUE else requestedFpsCap
        if (limit(status) < minOf(wanted, limit(heat))) say("The phone is hot: ${limit(status)} FPS until it has cooled down.")
        heat = status
    }

    private fun say(text: String) = Toast.makeText(this, text, Toast.LENGTH_LONG).show()

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        // Without the input focus the page never says that one of its text fields got it.
        if (hasFocus && ::coherentWebView.isInitialized) coherentWebView.requestFocus()
        if (!hasFocus && ::controller.isInitialized && OpenBrosNative.loaded) {
            letKeysGo()
            controller.leave() // or a stick that is held keeps moving the camera behind the other window
        }
    }

    private fun applyQuickOptions(next: QuickOptionsState) {
        quickOptionsState = next
        requestedFpsCap = next.fpsCap
        ScreenRates.apply(this, next.fpsCap)
        applySurfaceFrameRate(gameSurfaceView.holder.surface, next.fpsCap)
        coherentBridge.setPageSettings(next.scaledUi, next.uiScale, next.battleButtons, next.hoverHoldMs)
        coherentBridge.touchFeedback = next.hapticsEnabled
        if (OpenBrosNative.loaded) {
            OpenBrosNative.nativeUpdateRuntimeSettings(
                next.fpsCap,
                next.hoverHoldMs,
                next.masterVolume,
                ViewConfiguration.get(this).scaledTouchSlop
            )
        }
    }

    private fun sendSyntheticKeyTap(vk: Int) {
        if (!OpenBrosNative.loaded || vk == 0) return
        OpenBrosNative.nativeOnKeyEvent(vk, true)
        OpenBrosNative.nativeOnKeyEvent(vk, false)
    }

    private fun onKeyboardKey(code: Int, down: Boolean) {
        if (down) heldKeys.press(code) else heldKeys.release(code)
        keyboardDown = heldKeys.down
    }

    private fun hideKeyboard() {
        showKeyboard = false
        if (OpenBrosNative.loaded) letKeysGo()
    }

    private fun letKeysGo() {
        heldKeys.releaseAll()
        keyboardDown = emptySet()
        // The same for a real keyboard: what is let go in another window is never reported here.
        for ((vk, meta) in keysDown.toList()) {
            OpenBrosNative.nativeOnKeyEvent(vk, false)
            coherentBridge.key(vk, false, meta and KeyEvent.META_CTRL_ON != 0, meta and KeyEvent.META_SHIFT_ON != 0, meta and KeyEvent.META_ALT_ON != 0)
        }
        keysDown.clear()
        coherentBridge.releaseModifiers()
    }

    /** A key of the on-screen keyboard, sent on as if a real keyboard had it. */
    private fun sendKeyboardKey(code: Int, down: Boolean) {
        val held = heldKeys.down
        var meta = 0
        if (KeyEvent.KEYCODE_CTRL_LEFT in held) meta = meta or KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON
        if (KeyEvent.KEYCODE_ALT_LEFT in held) meta = meta or KeyEvent.META_ALT_ON or KeyEvent.META_ALT_LEFT_ON
        if (KeyEvent.KEYCODE_SHIFT_LEFT in held) meta = meta or KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        val now = SystemClock.uptimeMillis()
        sendKey(
            KeyEvent(
                now, now, if (down) KeyEvent.ACTION_DOWN else KeyEvent.ACTION_UP, code, 0, meta,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, KeyEvent.FLAG_SOFT_KEYBOARD, InputDevice.SOURCE_KEYBOARD
            )
        )
    }

    /** What is down for the game, with the modifiers it went down with. */
    private val keysDown = HashMap<Int, Int>()

    /** Follows the focus of the game's text fields, for example a company name. */
    private fun showSoftKeyboard(show: Boolean, fieldY: Float) {
        rootContainer.removeCallbacks(hideSoftKeyboard)
        if (!show) {
            // Asking for the keyboard takes the focus from the field for a moment. Answered each time, that
            // never ends, and the game selects the text again and again, so that each letter replaces the last.
            rootContainer.postDelayed(hideSoftKeyboard, 150)
            return
        }
        textFieldY = fieldY
        if (::controller.isInitialized) controller.rest() // from here on it hears nothing of its sticks
        keepTextFieldVisible()
        if (softKeyboardAsked) return
        softKeyboardAsked = true
        focusPage()
        getSystemService(InputMethodManager::class.java)?.showSoftInput(coherentWebView, 0)
    }

    private var softKeyboardAsked = false
    private val hideSoftKeyboard = Runnable {
        softKeyboardAsked = false
        keepTextFieldVisible()
        getSystemService(InputMethodManager::class.java)?.hideSoftInputFromWindow(coherentWebView.windowToken, 0)
    }

    private fun focusPage() {
        if (!coherentWebView.isFocused) coherentWebView.requestFocus()
    }

    /** Moves the picture up while the keyboard would cover the text field. */
    private fun keepTextFieldVisible() {
        val height = rootContainer.height
        val shift = if (keyboardHeight > 0 && coherentBridge.textFieldFocused) {
            ((height - keyboardHeight) / 2f - textFieldY * height).coerceIn(-keyboardHeight.toFloat(), 0f)
        } else {
            0f
        }
        rootContainer.translationY = shift
    }

    override fun onPause() {
        super.onPause()
        if (::controller.isInitialized) { // what is held now is let go somewhere else
            controller.leave()
            if (OpenBrosNative.loaded) letKeysGo()
        }
        QuickOptionsStore.save(filesDir, quickOptionsState)
        if (OpenBrosNative.loaded) OpenBrosNative.nativeSetAudioPaused(true)
    }

    override fun onResume() {
        super.onResume()
        if (OpenBrosNative.loaded) OpenBrosNative.nativeSetAudioPaused(false)
    }

    override fun onRestart() {
        super.onRestart()
        if (stopReason != null) finish() // the game is gone: back to the launcher, not to a dead screen
    }

    override fun onDestroy() {
        // The next game screen may exist already: leave its callback and session alone.
        if (OpenBrosNative.callback === this) OpenBrosNative.callback = null
        val session = nativeSession
        nativeSession = 0
        val screensLeft = openScreens.decrementAndGet()
        if (screensLeft == 0) GameKeepAliveService.stop(this) // before the process ends below
        Thread {
            if (session != 0) OpenBrosNative.nativeStopSession(session)
            // The next run starts in a fresh process, unless its screen is here already.
            if (screensLeft == 0 && openScreens.get() == 0) Process.killProcess(Process.myPid())
        }.start()
        getSystemService(PowerManager::class.java)?.removeThermalStatusListener(onHeat)
        if (::controller.isInitialized) controller.close()
        if (::coherentWebView.isInitialized) {
            rootContainer.removeView(coherentWebView)
            coherentWebView.destroy()
        }
        super.onDestroy()
    }

    // --- OpenBrosNative.NativeCallback (called from native C++ game thread) ---

    override fun onLoadUrl(url: String) {
        Log.i("OpenBros", "Coherent LoadURL: $url")
        runOnUiThread { coherentBridge.loadCouiUrl(url) }
    }

    override fun onTriggerEvent(name: String, argsJson: String) {
        coherentBridge.triggerEvent(name, argsJson)
    }

    override fun onResolveCall(callId: Int, resultJson: String) {
        coherentBridge.resolveEngineCall(callId, resultJson)
    }

    override fun onHapticPulse(durationMs: Int, amplitude: Int) {
        if (!quickOptionsState.hapticsEnabled || durationMs <= 0 || amplitude <= 0) return
        val scaledAmp = (amplitude * (quickOptionsState.hapticsStrength / 100f)).toInt().coerceIn(1, 255)
        val dur = durationMs.coerceIn(10, 120).toLong()
        if (controller.rumble(dur.toInt(), scaledAmp)) return
        runCatching {
            val vib = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                getSystemService(VibratorManager::class.java)?.defaultVibrator
            } else {
                @Suppress("DEPRECATION")
                getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator
            }
            vib?.vibrate(VibrationEffect.createOneShot(dur, scaledAmp))
        }
    }

    override fun onGameStopped(reason: String) {
        Log.w("OpenBros", "GuestSession stopped: $reason")
        if (reason == "Guest exited with code 0") { // "Quit" in the game's own menu
            runOnUiThread { finish() }
            return
        }
        runCatching {
            val report = UserStorage.crashReportFile(filesDir)
            report.parentFile?.mkdirs()
            report.appendText("GuestSession stopped: $reason\n")
        }
        runOnUiThread {
            stopReason = reason
            GameKeepAliveService.stop(this)
        }
    }

    override fun onNotice(kind: Int, detail: String) {
        Log.w("OpenBros", "Notice $kind: $detail")
        when (kind) {
            OpenBrosNative.NOTICE_SAVE_FAILED -> runOnUiThread {
                say("$detail could not be saved. Is the phone's storage full? The save before it is still there.")
            }
            OpenBrosNative.NOTICE_UNKNOWN_GAME -> runOnUiThread {
                say("OpenBros was never tested with this version of the game. Some things may not work.")
            }
            // The launcher tells the player.
            OpenBrosNative.NOTICE_OLD_TRANSLATION -> runCatching { UserStorage.oldTranslationMark(filesDir).createNewFile() }
        }
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        configureFullscreenAndCutouts()
        lookForRealKeyboard(newConfig)
    }

    /** With a real keyboard connected ours goes away. The options still open it, for keys that a small one lacks. */
    private fun lookForRealKeyboard(config: Configuration) {
        val connected = config.keyboard == Configuration.KEYBOARD_QWERTY &&
            config.hardKeyboardHidden != Configuration.HARDKEYBOARDHIDDEN_YES
        if (connected && !realKeyboard && showKeyboard) hideKeyboard()
        realKeyboard = connected
    }

    override fun onMultiWindowModeChanged(isInMultiWindowMode: Boolean, newConfig: Configuration) {
        super.onMultiWindowModeChanged(isInMultiWindowMode, newConfig)
        if (!isInMultiWindowMode) configureFullscreenAndCutouts()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val down = event.action == KeyEvent.ACTION_DOWN
        val up = event.action == KeyEvent.ACTION_UP
        if (down && NativeKeyboardMapper.isLauncherQuickMenuShortcut(
                event.keyCode, event.isShiftPressed, event.isCtrlPressed, event.isAltPressed
            )) {
            if (event.repeatCount == 0) toggleQuickOptions()
            return true
        }
        if (controller.isFrom(event)) {
            if (ownWindowOpen) return controlOwnWindow(event) || super.dispatchKeyEvent(event)
            val typing = coherentBridge.textFieldFocused && !event.isGamepadKey // on Android's keyboard
            if (!typing && OpenBrosNative.loaded && (down || up)) return controller.onKey(event)
        }
        if (ownWindowOpen) {
            if (virtualKey(event) != VK_ESCAPE) return super.dispatchKeyEvent(event)
            if (down && event.repeatCount == 0) onBackPressedDispatcher.onBackPressed()
            return true
        }
        return sendKey(event) || super.dispatchKeyEvent(event)
    }

    private fun virtualKey(event: KeyEvent) = NativeKeyboardMapper.mapKey(event.keyCode, event.scanCode).vk

    /** To the text field that is being filled in, or to the game and its page. */
    private fun sendKey(event: KeyEvent): Boolean {
        val down = event.action == KeyEvent.ACTION_DOWN
        val up = event.action == KeyEvent.ACTION_UP
        val vk = virtualKey(event)
        // The game hears that a key is let go exactly when it heard that it went down, whatever has the focus by then.
        if (up && OpenBrosNative.loaded && keysDown.remove(vk) != null) {
            OpenBrosNative.nativeOnKeyEvent(vk, false)
            coherentBridge.key(vk, false, event.isCtrlPressed, event.isShiftPressed, event.isAltPressed)
            return true
        }
        if (coherentBridge.editorOpen && vk == VK_ESCAPE) {
            if (down && event.repeatCount == 0) coherentBridge.editorBack()
            return true
        }
        // Typing into a text field of the game's HTML UI, for example a company name.
        if (coherentBridge.textFieldFocused && !KeyEvent.isGamepadButton(event.keyCode)) {
            focusPage()
            super.dispatchKeyEvent(event)
            return true
        }
        // The game under OpenBreditor must not hear any key.
        if (coherentBridge.editorOpen && (down || up)) return vk != 0
        if (!OpenBrosNative.loaded || vk == 0 || !(down || up)) return false
        // The rest of a key that went down for a text field or a window of OpenBros.
        if (up || event.repeatCount > 0 && vk !in keysDown) return true
        OpenBrosNative.nativeOnKeyEvent(vk, true)
        keysDown[vk] = event.metaState
        // Mods also listen for keys in the game's menus, and look at Ctrl, Shift and Alt when something is clicked.
        coherentBridge.key(vk, true, event.isCtrlPressed, event.isShiftPressed, event.isAltPressed)
        for (cp in deadKeyAccumulator.consume(event.unicodeChar)) OpenBrosNative.nativeOnCharEvent(cp)
        return true
    }

    // Before the page sees it: a focused page would scroll with the stick.
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        // Unhandled, Android turns the D-pad and the stick into arrow keys: for our own windows and the keyboard.
        if (OpenBrosNative.loaded && !ownWindowOpen && !coherentBridge.textFieldFocused && controller.onMotion(event)) {
            return true
        }
        return super.dispatchGenericMotionEvent(event)
    }

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (::controller.isInitialized) controller.leave()
        return super.dispatchTouchEvent(event)
    }

    private val ownWindowOpen get() = showQuickOptions || stopReason != null

    private fun endLoading() {
        if (!loading) return
        loading = false
        // Until the first touch the pointer is nowhere, with which the map's scripts fail in every frame.
        if (OpenBrosNative.loaded) OpenBrosNative.nativeOnPointerOverPage(rootContainer.width / 2f, rootContainer.height / 2f)
        // Large, and not shown again once it has faded.
        rootContainer.postDelayed({ art = art.copy(background = null) }, 1000)
    }

    private fun toggleQuickOptions() {
        if (stopReason != null) return // the game is gone, there is nothing to change
        showQuickOptions = !showQuickOptions
        if (OpenBrosNative.loaded) letKeysGo()
        if (showQuickOptions) {
            controller.leave()
            composeHud.requestFocus()
        } else {
            QuickOptionsStore.save(filesDir, quickOptionsState)
            coherentWebView.requestFocus()
        }
    }

    /** A controller's button in one of our own windows, as the launcher has it. */
    private fun controlOwnWindow(event: KeyEvent): Boolean {
        composeHud.requestFocus()
        val key = LauncherGamepadKeys.translate(event) ?: return event.isGamepadKey && super.dispatchKeyEvent(event)
        if (key.keyCode != KeyEvent.KEYCODE_BACK) return super.dispatchKeyEvent(key)
        if (event.action == KeyEvent.ACTION_UP) onBackPressedDispatcher.onBackPressed()
        return true
    }

    private val KeyEvent.isGamepadKey get() = KeyEvent.isGamepadButton(keyCode)

    /** Pointer events that [GameInputRouter] found to be meant for the game world. */
    private fun sendPointerToGame(ev: MotionEvent) {
        val mouse = ev.isFromSource(InputDevice.SOURCE_MOUSE)
        val lifted = ev.actionMasked == MotionEvent.ACTION_UP || ev.actionMasked == MotionEvent.ACTION_CANCEL
        coherentBridge.setWorldPointer(if (mouse || !lifted) WorldPointer.ON else WorldPointer.LIFTED)
        if (!mouse) {
            handleSurfaceTouch(ev)
        } else if (ev.actionMasked == MotionEvent.ACTION_MOVE) { // dragging with a button held
            if (OpenBrosNative.loaded) OpenBrosNative.nativeOnMouseMove(ev.x, ev.y)
        } else if (ev.actionMasked == MotionEvent.ACTION_CANCEL) { // no button event follows
            if (OpenBrosNative.loaded) for (button in 0..2) OpenBrosNative.nativeOnMouseButton(button, false, ev.x, ev.y)
        } else {
            handleGenericMotion(ev) // ACTION_DOWN and ACTION_UP repeat the button events: ignored
        }
    }

    private fun handleSurfaceTouch(ev: MotionEvent): Boolean {
        if (!OpenBrosNative.loaded) return false
        val masked = ev.actionMasked
        val idx = ev.actionIndex
        when (masked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                OpenBrosNative.nativeOnTouchEvent(0, ev.getPointerId(idx), ev.getX(idx), ev.getY(idx), ev.eventTime)
            }
            MotionEvent.ACTION_MOVE -> {
                for (i in 0 until ev.pointerCount) {
                    OpenBrosNative.nativeOnTouchEvent(2, ev.getPointerId(i), ev.getX(i), ev.getY(i), ev.eventTime)
                }
            }
            MotionEvent.ACTION_CANCEL -> {
                OpenBrosNative.nativeOnTouchEvent(3, 0, 0f, 0f, ev.eventTime)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                OpenBrosNative.nativeOnTouchEvent(1, ev.getPointerId(idx), ev.getX(idx), ev.getY(idx), ev.eventTime)
            }
        }
        return true
    }

    private fun handleGenericMotion(ev: MotionEvent): Boolean {
        if (!OpenBrosNative.loaded) return false
        when (ev.actionMasked) {
            MotionEvent.ACTION_HOVER_MOVE -> {
                OpenBrosNative.nativeOnMouseMove(ev.x, ev.y)
                return true
            }
            MotionEvent.ACTION_BUTTON_PRESS -> {
                val btn = when (ev.actionButton) {
                    MotionEvent.BUTTON_SECONDARY -> 1
                    MotionEvent.BUTTON_TERTIARY -> 2
                    else -> 0
                }
                OpenBrosNative.nativeOnMouseButton(btn, true, ev.x, ev.y)
                return true
            }
            MotionEvent.ACTION_BUTTON_RELEASE -> {
                val btn = when (ev.actionButton) {
                    MotionEvent.BUTTON_SECONDARY -> 1
                    MotionEvent.BUTTON_TERTIARY -> 2
                    else -> 0
                }
                OpenBrosNative.nativeOnMouseButton(btn, false, ev.x, ev.y)
                return true
            }
            MotionEvent.ACTION_SCROLL -> {
                val vScroll = ev.getAxisValue(MotionEvent.AXIS_VSCROLL)
                if (vScroll != 0f) {
                    OpenBrosNative.nativeOnMouseWheel((vScroll * 120f).toInt(), ev.x, ev.y)
                    return true
                }
            }
        }
        return false
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        applySurfaceFrameRate(holder.surface, requestedFpsCap)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        currentSurfaceWidth = width.coerceAtLeast(1)
        currentSurfaceHeight = height.coerceAtLeast(1)
        applySurfaceFrameRate(holder.surface, requestedFpsCap)
        if (!OpenBrosNative.loaded) return
        val installDir = File(filesDir, "bb/install").absolutePath
        val userDocsDir = File(UserStorage.userDir(filesDir), "Documents").apply { mkdirs() }.absolutePath
        val recompCacheDir = UserStorage.recompSoCacheDir(filesDir).apply { mkdirs() }.absolutePath
        // Battlefield and world map are shown larger on a phone, in step with the page's controls.
        val large = CoherentWebViewBridge.phoneFactor(height / resources.displayMetrics.density)
        OpenBrosNative.nativeSetViewHeight((1080 - 144 * large).roundToInt())
        coherentBridge.logicalWidth = OpenBrosNative.nativeLogicalWidth(width, height)
        if (nativeSession == 0) {
            nativeSession = OpenBrosNative.nativeStartSession(
                holder.surface,
                width,
                height,
                requestedFpsCap,
                installDir,
                userDocsDir,
                recompCacheDir,
                UserStorage.pictureCacheDir(cacheDir).path,
                ironmanBackup,
                fastCode
            )
        } else {
            OpenBrosNative.nativeSurfaceChanged(holder.surface, width, height)
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        // The game keeps its state and waits until the surface is back.
        if (nativeSession != 0) OpenBrosNative.nativeSurfaceDestroyed(holder.surface)
    }

    private fun configureFullscreenAndCutouts() {
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val lp = window.attributes
        lp.layoutInDisplayCutoutMode =
            WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        window.attributes = lp
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            // Through the decor view, which this creates: `window.insetsController` crashes before that.
            window.decorView.windowInsetsController?.let { ctrl ->
                ctrl.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
                ctrl.systemBarsBehavior =
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = (
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                    View.SYSTEM_UI_FLAG_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                )
        }
    }

    private fun applySurfaceFrameRate(surface: Surface?, fpsCap: Int) {
        if (surface == null || !surface.isValid) return
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            val rate = if (fpsCap > 0) fpsCap.toFloat() else 0f
            runCatching {
                surface.setFrameRate(rate, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT)
            }
        }
    }
}

/** Fills its parent, or the largest centred 16:9 area of it. */
private class AspectFrameLayout(context: Context, private val fit16by9: Boolean) : FrameLayout(context) {
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec)
        val h = MeasureSpec.getSize(heightMeasureSpec)
        if (fit16by9) {
            val barX = ((w - h * 16 / 9) / 2).coerceAtLeast(0)
            val barY = ((h - w * 9 / 16) / 2).coerceAtLeast(0)
            setPadding(barX, barY, barX, barY)
        }
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }
}
