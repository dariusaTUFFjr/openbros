package org.openbros.android

import android.annotation.SuppressLint
import android.content.Context
import android.content.res.Configuration
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.util.Log
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.webkit.WebView
import android.widget.FrameLayout
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color as ComposeColor
import androidx.compose.ui.platform.ComposeView
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.openbros.android.launcher.BBModManager
import org.openbros.android.launcher.GamepadBindings
import org.openbros.android.launcher.UserStorage
import org.openbros.recomp.CoherentWebViewBridge
import java.io.File
import kotlin.math.abs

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
 *  3. Top layer: Safe-area-inset-aware Compose overlay container hosting the Battle Brothers
 *     Combat/World Hotkey Dock and 4-tab Iron & Gold `QuickOptionsOverlay`.
 */
class RecompGameActivity : ComponentActivity(), SurfaceHolder.Callback, OpenBrosNative.NativeCallback {

    private lateinit var rootContainer: FrameLayout
    private lateinit var gameSurfaceView: SurfaceView
    private lateinit var coherentWebView: WebView
    private lateinit var coherentBridge: CoherentWebViewBridge
    private lateinit var overlayContainer: FrameLayout
    private lateinit var statusBanner: TextView

    private var requestedFpsCap: Int = 60
    private var requestedUiScalePercent: Int = 125
    private var activeProfile: String = "Vanilla"
    private var currentSurfaceWidth: Int = 1920
    private var currentSurfaceHeight: Int = 1080
    private var nativeSurfaceReady: Boolean = false

    private val deadKeyAccumulator = NativeKeyboardMapper.DeadKeyAccumulator()
    private val pointerTracker = CapturedPointerTracker()
    private val gamepadBindings = GamepadBindings()
    private var virtualCursorX: Float = 960f
    private var virtualCursorY: Float = 540f

    private var quickOptionsState by mutableStateOf(QuickOptionsState())
    private var showQuickOptions by mutableStateOf(false)
    private var dockSceneWorld by mutableStateOf(false)

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    @SuppressLint("SetJavaScriptEnabled", "ClickableViewAccessibility")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        requestedFpsCap = intent.getIntExtra("fps_cap", 60)
        requestedUiScalePercent = intent.getIntExtra("ui_scale_percent", 125).coerceIn(100, 175)
        activeProfile = intent.getStringExtra("profile").orEmpty().ifBlank { "Vanilla" }
        quickOptionsState = QuickOptionsState(
            uiScale = (requestedUiScalePercent / 100f).coerceIn(0.75f, 1.50f),
            fpsCap = requestedFpsCap
        )

        configureFullscreenAndCutouts()
        applyPreferredRefreshRate(requestedFpsCap)
        GameKeepAliveService.start(this)

        val installDir = File(filesDir, "bb/install")
        OpenBrosNative.callback = this
        if (OpenBrosNative.loaded) {
            val hidden = BBModManager.computeEffectiveHideList(installDir, filesDir, activeProfile)
            OpenBrosNative.nativeSetHiddenMods(hidden.toTypedArray())
        }

        rootContainer = FrameLayout(this)

        gameSurfaceView = SurfaceView(this).apply {
            holder.addCallback(this@RecompGameActivity)
            setOnTouchListener { _, ev -> handleSurfaceTouch(ev) }
            setOnGenericMotionListener { _, ev -> handleGenericMotion(ev) }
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

        overlayContainer = FrameLayout(this)
        val composeHud = ComposeView(this).apply {
            setContent {
                GameHudOverlay(
                    options = quickOptionsState,
                    showMenu = showQuickOptions,
                    worldMode = dockSceneWorld,
                    onToggleMenu = { showQuickOptions = !showQuickOptions },
                    onToggleScene = { dockSceneWorld = !dockSceneWorld },
                    onToggleRightClick = {
                        applyQuickOptions(quickOptionsState.copy(rightClickMode = !quickOptionsState.rightClickMode))
                    },
                    onPressHotkey = { vk -> sendSyntheticKeyTap(vk) },
                    onUpdateOptions = { next -> applyQuickOptions(next) },
                    onOpenKeyboard = { openSoftKeyboard() },
                    onExit = { finish() }
                )
            }
        }
        overlayContainer.addView(
            composeHud,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        statusBanner = TextView(this).apply {
            setBackgroundColor(Color.argb(210, 20, 17, 14))
            setTextColor(Color.rgb(212, 168, 83))
            textSize = 14f
            setPadding(28, 18, 28, 18)
            visibility = View.GONE
        }
        overlayContainer.addView(
            statusBanner,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        )
        rootContainer.addView(
            overlayContainer,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        rootContainer.setOnApplyWindowInsetsListener { _, insets ->
            val cutout = insets.displayCutout
            if (cutout != null) {
                overlayContainer.setPadding(
                    cutout.safeInsetLeft,
                    cutout.safeInsetTop,
                    cutout.safeInsetRight,
                    cutout.safeInsetBottom
                )
            } else {
                overlayContainer.setPadding(0, 0, 0, 0)
            }
            insets
        }

        setContentView(rootContainer)
    }

    private fun applyQuickOptions(next: QuickOptionsState) {
        quickOptionsState = next
        requestedFpsCap = next.fpsCap
        applyPreferredRefreshRate(next.fpsCap)
        applySurfaceFrameRate(gameSurfaceView.holder.surface, next.fpsCap)
        coherentBridge.setUiScale(next.uiScale)
        coherentBridge.setRightClickMode(next.rightClickMode)
        if (OpenBrosNative.loaded) {
            OpenBrosNative.nativeUpdateRuntimeSettings(
                next.fpsCap,
                next.hoverHoldMs,
                next.rightClickMode,
                next.masterVolume
            )
        }
    }

    private fun sendSyntheticKeyTap(vk: Int) {
        if (!OpenBrosNative.loaded || vk == 0) return
        OpenBrosNative.nativeOnKeyEvent(vk, true)
        OpenBrosNative.nativeOnKeyEvent(vk, false)
    }

    private fun openSoftKeyboard() {
        val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager ?: return
        coherentWebView.requestFocus()
        @Suppress("DEPRECATION")
        imm.toggleSoftInput(InputMethodManager.SHOW_FORCED, 0)
    }

    override fun onPause() {
        super.onPause()
        if (OpenBrosNative.loaded) OpenBrosNative.nativeSetAudioPaused(true)
    }

    override fun onResume() {
        super.onResume()
        if (OpenBrosNative.loaded) OpenBrosNative.nativeSetAudioPaused(false)
    }

    override fun onDestroy() {
        OpenBrosNative.callback = null
        if (nativeSurfaceReady && OpenBrosNative.loaded) {
            OpenBrosNative.nativeDestroySurface()
            nativeSurfaceReady = false
        }
        GameKeepAliveService.stop(this)
        super.onDestroy()
    }

    // --- OpenBrosNative.NativeCallback (called from native C++ game thread) ---

    override fun onLoadUrl(url: String) {
        Log.i("OpenBros", "Coherent LoadURL: $url")
        runOnUiThread {
            statusBanner.visibility = View.GONE
            coherentBridge.loadCouiUrl(url)
            coherentBridge.setUiScale(quickOptionsState.uiScale)
        }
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
        runCatching {
            val report = UserStorage.crashReportFile(filesDir)
            report.parentFile?.mkdirs()
            report.appendText("GuestSession stopped: $reason\n")
        }
        runOnUiThread {
            statusBanner.text = "OpenBros: $reason"
            statusBanner.visibility = View.VISIBLE
        }
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        configureFullscreenAndCutouts()
    }

    override fun onMultiWindowModeChanged(isInMultiWindowMode: Boolean, newConfig: Configuration) {
        super.onMultiWindowModeChanged(isInMultiWindowMode, newConfig)
        if (!isInMultiWindowMode) configureFullscreenAndCutouts()
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val down = event.action == KeyEvent.ACTION_DOWN
        val up = event.action == KeyEvent.ACTION_UP
        if (down && (event.keyCode == KeyEvent.KEYCODE_BUTTON_START ||
                NativeKeyboardMapper.isLauncherQuickMenuShortcut(
                    event.keyCode, event.isShiftPressed, event.isCtrlPressed, event.isAltPressed
                ))) {
            showQuickOptions = !showQuickOptions
            return true
        }
        if (OpenBrosNative.loaded && (down || up)) {
            if (handleGamepadButton(event.keyCode, down)) return true
            val vk = NativeKeyboardMapper.mapKey(event.keyCode, event.scanCode).vk
            if (vk != 0) {
                OpenBrosNative.nativeOnKeyEvent(vk, down)
                if (down) {
                    for (cp in deadKeyAccumulator.consume(event.unicodeChar)) {
                        OpenBrosNative.nativeOnCharEvent(cp)
                    }
                }
                return true
            }
        }
        return super.dispatchKeyEvent(event)
    }

    private fun handleGamepadButton(keyCode: Int, down: Boolean): Boolean {
        return when (keyCode) {
            KeyEvent.KEYCODE_BUTTON_A -> {
                OpenBrosNative.nativeOnMouseButton(0, down, virtualCursorX, virtualCursorY); true
            }
            KeyEvent.KEYCODE_BUTTON_B -> {
                OpenBrosNative.nativeOnMouseButton(1, down, virtualCursorX, virtualCursorY); true
            }
            KeyEvent.KEYCODE_BUTTON_X -> {
                OpenBrosNative.nativeOnKeyEvent(0x0D /*VK_RETURN*/, down); true
            }
            KeyEvent.KEYCODE_BUTTON_Y -> {
                OpenBrosNative.nativeOnKeyEvent(0x20 /*VK_SPACE*/, down); true
            }
            KeyEvent.KEYCODE_BUTTON_L1 -> {
                OpenBrosNative.nativeOnKeyEvent(0x31 /*1*/, down); true
            }
            KeyEvent.KEYCODE_BUTTON_R1 -> {
                OpenBrosNative.nativeOnKeyEvent(0x32 /*2*/, down); true
            }
            KeyEvent.KEYCODE_BUTTON_THUMBL -> {
                OpenBrosNative.nativeOnKeyEvent(0x43 /*C*/, down); true
            }
            KeyEvent.KEYCODE_BUTTON_SELECT -> {
                OpenBrosNative.nativeOnKeyEvent(0x1B /*VK_ESCAPE*/, down); true
            }
            else -> false
        }
    }

    override fun onGenericMotionEvent(event: MotionEvent): Boolean {
        if (OpenBrosNative.loaded &&
            (event.source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK &&
            event.actionMasked == MotionEvent.ACTION_MOVE
        ) {
            val rawX = event.getAxisValue(MotionEvent.AXIS_X)
            val rawY = event.getAxisValue(MotionEvent.AXIS_Y)
            if (abs(rawX) > 0.14f || abs(rawY) > 0.14f) {
                val speed = 18f * gamepadBindings.cursorSpeed
                virtualCursorX = (virtualCursorX + rawX * speed).coerceIn(0f, currentSurfaceWidth.toFloat())
                virtualCursorY = (virtualCursorY + rawY * speed).coerceIn(0f, currentSurfaceHeight.toFloat())
                OpenBrosNative.nativeOnMouseMove(virtualCursorX, virtualCursorY)
            }
            val rt = event.getAxisValue(MotionEvent.AXIS_RTRIGGER)
            val lt = event.getAxisValue(MotionEvent.AXIS_LTRIGGER)
            if (rt > 0.55f) OpenBrosNative.nativeOnMouseWheel(120, virtualCursorX, virtualCursorY)
            else if (lt > 0.55f) OpenBrosNative.nativeOnMouseWheel(-120, virtualCursorX, virtualCursorY)
            return true
        }
        return super.onGenericMotionEvent(event)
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
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_CANCEL -> {
                OpenBrosNative.nativeOnTouchEvent(1, ev.getPointerId(idx), ev.getX(idx), ev.getY(idx), ev.eventTime)
            }
        }
        return true
    }

    private fun handleGenericMotion(ev: MotionEvent): Boolean {
        if (!OpenBrosNative.loaded) return false
        pointerTracker.resolveEffectiveButtonState(ev.actionMasked, ev.buttonState, ev.actionButton)
        when (ev.actionMasked) {
            MotionEvent.ACTION_HOVER_MOVE -> {
                virtualCursorX = ev.x
                virtualCursorY = ev.y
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
        virtualCursorX = currentSurfaceWidth * 0.5f
        virtualCursorY = currentSurfaceHeight * 0.5f
        applySurfaceFrameRate(holder.surface, requestedFpsCap)
        if (!OpenBrosNative.loaded) return
        val installDir = File(filesDir, "bb/install").absolutePath
        val userDocsDir = File(UserStorage.userDir(filesDir), "Documents").apply { mkdirs() }.absolutePath
        val recompCacheDir = UserStorage.recompSoCacheDir(filesDir).apply { mkdirs() }.absolutePath
        if (!nativeSurfaceReady) {
            nativeSurfaceReady = OpenBrosNative.nativeInitSurface(
                holder.surface,
                width,
                height,
                quickOptionsState.uiScale,
                requestedFpsCap,
                installDir,
                userDocsDir,
                recompCacheDir
            )
        } else {
            OpenBrosNative.nativeResizeSurface(width, height)
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        if (nativeSurfaceReady && OpenBrosNative.loaded) {
            OpenBrosNative.nativeDestroySurface()
            nativeSurfaceReady = false
        }
    }

    private fun configureFullscreenAndCutouts() {
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val lp = window.attributes
        lp.layoutInDisplayCutoutMode =
            WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        window.attributes = lp
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.let { ctrl ->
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

    private fun applyPreferredRefreshRate(fpsCap: Int) {
        if (fpsCap <= 0) return
        val lp = window.attributes
        lp.preferredRefreshRate = fpsCap.toFloat()
        window.attributes = lp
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

@Composable
private fun GameHudOverlay(
    options: QuickOptionsState,
    showMenu: Boolean,
    worldMode: Boolean,
    onToggleMenu: () -> Unit,
    onToggleScene: () -> Unit,
    onToggleRightClick: () -> Unit,
    onPressHotkey: (Int) -> Unit,
    onUpdateOptions: (QuickOptionsState) -> Unit,
    onOpenKeyboard: () -> Unit,
    onExit: () -> Unit
) {
    Box(modifier = Modifier.fillMaxSize()) {
        // Top-right quick menu pill (Shift+Esc / F11 / Gamepad START also toggles it).
        Box(
            modifier = Modifier
                .align(Alignment.TopEnd)
                .padding(10.dp)
                .clip(RoundedCornerShape(8.dp))
                .background(ComposeColor(0xB814110E))
                .border(1.dp, ComposeColor(0xFFD99B38), RoundedCornerShape(8.dp))
                .clickable(onClick = onToggleMenu)
                .padding(horizontal = 10.dp, vertical = 6.dp)
        ) {
            Text("Menu", color = ComposeColor(0xFFD99B38), fontSize = 12.sp, fontWeight = FontWeight.Bold)
        }

        // Bottom Combat / World Hotkey Dock (with Right-Click mode toggle).
        if (options.showHotkeyDock && !showMenu) {
            val buttons = if (worldMode) HotkeyDockButton.DEFAULT_WORLD else HotkeyDockButton.DEFAULT_TACTICAL
            Row(
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .padding(bottom = 8.dp)
                    .clip(RoundedCornerShape(10.dp))
                    .background(ComposeColor(0xAA14110E))
                    .border(1.dp, ComposeColor(0x88D99B38), RoundedCornerShape(10.dp))
                    .padding(horizontal = 8.dp, vertical = 5.dp),
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                DockChip(
                    label = if (worldMode) "World" else "Battle",
                    highlighted = false,
                    onClick = onToggleScene
                )
                buttons.forEach { btn ->
                    DockChip(label = btn.label, highlighted = false, onClick = { onPressHotkey(btn.vkCode) })
                }
                DockChip(
                    label = "R-Click",
                    highlighted = options.rightClickMode,
                    onClick = onToggleRightClick
                )
            }
        }

        if (showMenu) {
            QuickOptionsOverlay(
                state = options,
                onUpdate = onUpdateOptions,
                onOpenSoftKeyboard = onOpenKeyboard,
                onDismiss = onToggleMenu,
                onExitToLauncher = onExit
            )
        }
    }
}

@Composable
private fun DockChip(label: String, highlighted: Boolean, onClick: () -> Unit) {
    Box(
        modifier = Modifier
            .clip(RoundedCornerShape(6.dp))
            .background(if (highlighted) ComposeColor(0xFFD99B38) else ComposeColor(0xCC241E18))
            .border(1.dp, ComposeColor(0x99D99B38), RoundedCornerShape(6.dp))
            .clickable(onClick = onClick)
            .padding(horizontal = 9.dp, vertical = 5.dp)
    ) {
        Text(
            text = label,
            color = if (highlighted) ComposeColor(0xFF14110E) else ComposeColor(0xFFECE4D8),
            fontSize = 11.sp,
            fontWeight = FontWeight.SemiBold
        )
    }
}
