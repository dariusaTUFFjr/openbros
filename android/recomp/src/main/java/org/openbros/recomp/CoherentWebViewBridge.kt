package org.openbros.recomp

import android.annotation.SuppressLint
import android.graphics.Color
import android.net.Uri
import android.util.Log
import android.view.HapticFeedbackConstants
import android.webkit.JavascriptInterface
import android.webkit.RenderProcessGoneDetail
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import java.io.ByteArrayInputStream
import java.util.Locale
import kotlin.math.roundToInt

/**
 * Transparent Android WebView host for Battle Brothers' `CoherentUIGT.dll` v1.11.0.0 UI (`ui/main.html`).
 *
 * Bridges:
 *  - `coui://` virtual asset streaming straight out of PhysFS / VFS (`data_001.dat` + DLCs + mods).
 *  - `ui/screens.js` `engine.call` (`registerScreen`, `registrationFinished`, `logText`, `openURL`,
 *    `callSQ` with Promise return, `asyncCallSQ`) and `engine.on` (`callFromSQ`, `callFromSQNoArgs`,
 *    `preloadImage`, `setUIScale`).
 *  - Mobile Touch -> Mouse / Drag / Scroll / Hover Tooltip / 2-Finger Right-Click bridge for
 *    Battle Brothers' jQuery 2.1.4 + `jquery.event.drag-2.2` + `aciScrollBar` mouse-only UI, plus
 *    DOM hit-test pass-through to the underlying GLES 3.2 world/hex SurfaceView.
 */
class CoherentWebViewBridge(
    private val webView: WebView,
    private val assetLoader: (virtualPath: String) -> ByteArray?,
    private val onEngineCall: (callId: Int, name: String, argsJson: String) -> Unit,
    /** OpenBreditor's part of the page, as HTML for its head. */
    private val editorPage: () -> String = { "" },
    /** Off: windows and texts stay as the game and its mods put them. */
    private val fitWindows: Boolean = true,
    private val onTextFocus: (focused: Boolean, fieldY: Float) -> Unit,
    private val onReady: () -> Unit,
    /** Android ended the page's process, or it crashed. The page cannot come back. */
    private val onPageLost: () -> Unit,
) {
    /** Layout width of the page in CSS pixels: the width the game renders at. */
    @Volatile
    var logicalWidth: Int = 1920
        set(value) {
            field = value
            webView.post { applyPageSettings() }
        }

    /** True while an HTML text field has the focus: key presses then belong to the page. */
    @Volatile
    var textFieldFocused: Boolean = false
        private set

    // Main thread only. Scripts wait here until the page has loaded all of its own scripts.
    var pageReady: Boolean = false
        private set
    private val waiting = ArrayDeque<String>()
    @Volatile
    private var uiScale = 1f
    private var scaled = true
    private var hoverHoldMs = 400

    /** A short vibration when a button is pressed or a tooltip is held open. */
    var touchFeedback = true

    private var worldPointer = WorldPointer.ON // as the page has it

    @SuppressLint("SetJavaScriptEnabled")
    fun attach() {
        webView.setBackgroundColor(Color.TRANSPARENT)
        webView.addOnLayoutChangeListener { _, l, t, r, b, oldL, oldT, oldR, oldB ->
            if (r - l != oldR - oldL || b - t != oldB - oldT) webView.post { applyPageSettings() }
        }
        webView.setLayerType(WebView.LAYER_TYPE_HARDWARE, null)

        val settings = webView.settings
        settings.javaScriptEnabled = true
        settings.domStorageEnabled = true
        settings.blockNetworkLoads = true // the game and its mods have no business online
        settings.allowFileAccess = false
        settings.allowContentAccess = false
        settings.mediaPlaybackRequiresUserGesture = false
        settings.cacheMode = WebSettings.LOAD_NO_CACHE
        settings.useWideViewPort = true
        settings.loadWithOverviewMode = true
        settings.setSupportZoom(false)
        settings.builtInZoomControls = false
        settings.displayZoomControls = false
        settings.textZoom = 100 // the phone's font size would break the game's layout

        webView.addJavascriptInterface(JsBridge(), "OpenBrosNative")
        webView.webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(
                view: WebView,
                request: WebResourceRequest,
            ): WebResourceResponse? {
                val uri = request.url ?: return null
                val virtualPath = extractCouiVirtualPath(uri)
                if (virtualPath == null) { // never the network, whatever the settings let through
                    if (uri.scheme?.lowercase(Locale.US) in setOf("data", "blob", "about")) return null
                    return WebResourceResponse("text/plain", "UTF-8", 403, "Forbidden", emptyMap(), ByteArrayInputStream(ByteArray(0)))
                }
                // An exception here would end the whole game: a damaged mod is only a missing picture.
                val bytes = try {
                    assetLoader(virtualPath)
                } catch (t: Throwable) {
                    Log.e("OpenBros", "Could not read the page file $virtualPath", t)
                    null
                }
                if (bytes == null) Log.w("OpenBros", "No such page file: $virtualPath")
                if (bytes == null) return WebResourceResponse(
                    "text/plain",
                    "UTF-8",
                    404,
                    "Not Found",
                    mapOf("Access-Control-Allow-Origin" to "*"),
                    ByteArrayInputStream(ByteArray(0)),
                )
                val body = if (guessMimeType(virtualPath) == "text/html") injectBridge(bytes) else bytes
                return WebResourceResponse(
                    guessMimeType(virtualPath),
                    if (isTextMime(virtualPath)) "UTF-8" else null,
                    200,
                    "OK",
                    mapOf(
                        "Access-Control-Allow-Origin" to "*",
                        "Cache-Control" to "no-store",
                        "Content-Security-Policy" to PAGE_POLICY,
                    ),
                    ByteArrayInputStream(body),
                )
            }

            // A link in a mod's text would replace the game's menus by a web page.
            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean =
                extractCouiVirtualPath(request.url) == null

            override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
                Log.e("OpenBros", "The page's process is gone, crashed: ${detail.didCrash()}")
                pageReady = false
                onPageLost()
                return true // else Android ends the app
            }
        }
    }

    /** Loads a `coui://...` URL via our secure local virtual origin so Chromium CORS & WebFonts work cleanly. */
    fun loadCouiUrl(couiUrl: String) {
        val cleaned = couiUrl.removePrefix("coui://").trimStart('/')
        webView.post {
            pageReady = false
            worldPointer = WorldPointer.ON
            waiting.clear()
            if (textFieldFocused) {
                textFieldFocused = false
                onTextFocus(false, 0f)
            }
            if (editorOpen) {
                editorOpen = false
                onEditor(false)
            }
            webView.loadUrl("https://$VIRTUAL_HOST/$cleaned")
        }
    }

    private fun runScript(js: String) {
        webView.post {
            if (pageReady) webView.evaluateJavascript(js, null) else waiting.add(js)
        }
    }

    private fun onPageReady() {
        pageReady = true
        applyPageSettings()
        while (waiting.isNotEmpty()) webView.evaluateJavascript(waiting.removeFirst(), null)
        onReady()
    }

    private fun applyPageSettings() {
        if (!pageReady) return // `onPageReady` applies the current values
        webView.evaluateJavascript(
            "window.__obsHoverMs = $hoverHoldMs;" +
                "window.__obsDp = ${pageWidth() * webView.resources.displayMetrics.density / webView.width.coerceAtLeast(1)};" +
                "document.documentElement.style.setProperty('--obs-large', '${largeFactor()}');" +
                "document.documentElement.style.setProperty('--obs-wide', '${wideFactor()}');" +
                "window.__obsSetWidth('${viewport()}', $logicalWidth);",
            null
        )
    }

    /**
     * The page's width in CSS pixels. The tallest menus (character, town) need 784 lines and a rim around
     * them, so the page gets that height. The game's own way is `zoom`, but its scripts then mix two units: a dragged item was
     * drawn far from the finger.
     */
    private fun pageWidth(): Int {
        val w = webView.width
        val h = webView.height
        // The widest menus need 1040: a screen that is almost square gets more lines instead.
        if (w <= 0 || h <= 0) return logicalWidth
        val whole = 796f * w / h
        return (if (scaled) whole / uiScale else maxOf(whole, logicalWidth.toFloat())).coerceAtLeast(1040f).roundToInt()
    }

    /** What fits the one dialog that is wider than most screens, 1800 lines, into the page. */
    private fun wideFactor(): Float = ((pageWidth() - 14f) / 1800f).coerceAtMost(1f)

    /** How much larger the controls are, where the screen is wide enough for them. */
    private fun largeFactor(): Float = if (!scaled) 0f else
        phoneFactor(webView.height / webView.resources.displayMetrics.density) *
            ((pageWidth() - 1040f) / 300f).coerceIn(0f, 1f)

    /**
     * The page always fills the view. Without both limits Android enlarges it when a text field is tapped, and leaves it
     * so: its edges are then outside the screen.
     */
    private fun viewport(): String {
        val fit = webView.width / webView.resources.displayMetrics.density / pageWidth()
        val limits = if (fit <= 0f) "" else String.format(Locale.ROOT, ", initial-scale=%1$.5f, minimum-scale=%1$.5f, maximum-scale=%1$.5f", fit)
        return "width=${pageWidth()}$limits, user-scalable=no"
    }

    /** Puts the bridge in front of the page's own scripts, which call `engine` while they load. */
    private fun injectBridge(html: ByteArray): ByteArray {
        val text = html.toString(Charsets.UTF_8)
        val head = Regex("<head[^>]*>", RegexOption.IGNORE_CASE).find(text)
        val at = head?.range?.last?.plus(1) ?: 0
        val inject = "<meta name=\"viewport\" content=\"${viewport()}\"/>" +
            "<style>$PAGE_CSS${ControllerPage.CSS}</style>" +
            "<script>window.__obsFit=$fitWindows;$COHERENT_AND_TOUCH_BRIDGE_JS</script><script>$WINDOW_FITTER_JS</script><script>$TEXT_CENTERER_JS</script>" +
            "<script>${ControllerPage.JS}</script>" + editorPage()
        return (text.substring(0, at) + inject + text.substring(at)).toByteArray(Charsets.UTF_8)
    }

    /** Dispatches a C++ -> JS Coherent GT event (`callFromSQ`, `callFromSQNoArgs`, `preloadImage`, `setUIScale`). */
    fun triggerEvent(eventName: String, argsJsonArray: String) {
        val safeName = escapeJsString(eventName)
        val js = "window.__obsTrigger && window.__obsTrigger($safeName, $argsJsonArray);"
        runScript(js)
    }

    /** Resolves a pending `engine.call("callSQ", ...)` Promise back inside `ui/screens.js`. */
    fun resolveEngineCall(callId: Int, resultJson: String) {
        val js = "window.__obsResolve && window.__obsResolve($callId, $resultJson);"
        runScript(js)
    }

    /**
     * Main thread. [scaled]: the game's menus are sized for this screen, and [scale] is how large: 1 is the largest that
     * fits. Otherwise a pixel of the page is one of the game, as on a PC.
     */
    fun setPageSettings(scaled: Boolean, scale: Float, hoverHoldMs: Int) {
        this.scaled = scaled
        uiScale = scale.coerceIn(0.6f, 1f)
        this.hoverHoldMs = hoverHoldMs
        applyPageSettings()
    }

    /**
     * Asks the page whether an HTML element is at this position (0..1 of the view's size). A [finger]
     * also hits a button that it narrowly misses.
     */
    fun hitTestUi(fx: Float, fy: Float, finger: Boolean = false, onResult: (hitsUi: Boolean) -> Unit) {
        if (!pageReady) {
            onResult(false)
            return
        }
        webView.evaluateJavascript("window.__obsHitTest($fx, $fy, $finger)") { raw -> onResult(raw == "true") }
    }

    /** Gamepad cursor on the page. [type] is `move`, `down`, `up` or `wheel` ([value] = notches up). */
    fun pointer(type: String, fx: Float, fy: Float, value: Int) {
        if (pageReady) webView.evaluateJavascript("window.__obsPointer('$type', $fx, $fy, $value)", null)
    }

    /** Main thread. A key for the page's own scripts; [code] is the Windows key code, which `keyCode` is too. */
    fun key(code: Int, down: Boolean, ctrl: Boolean, shift: Boolean, alt: Boolean) {
        if (pageReady) webView.evaluateJavascript("window.__obsKey($code, $down, $ctrl, $shift, $alt)", null)
    }

    fun releaseModifiers() {
        if (pageReady) webView.evaluateJavascript("window.__obsReleaseModifiers()", null)
    }

    /** Main thread. Where the finger or the mouse is: the tooltips of the map depend on it. */
    fun setWorldPointer(state: WorldPointer) {
        if (!pageReady || state == worldPointer) return
        worldPointer = state
        webView.evaluateJavascript("window.__obsWorldPointer('$state')", null)
    }

    enum class WorldPointer { ON, LIFTED, OFF }

    /** What the controller does now: "menu", "character", "bar", "world" or "battle". Main thread, like the rest. */
    var onPadMode: (String) -> Unit = {}
    var onPadFocus: (fx: Float, fy: Float) -> Unit = { _, _ -> }
    var onPadBack: () -> Unit = {}

    /** The first of the game's own screens fades in: until then there is only black. */
    var onFirstScreen: () -> Unit = {}

    /** "OpenBros Options" in the game's own menu. */
    var onOpenOptions: () -> Unit = {}

    /** OpenBreditor covers the game. */
    var editorOpen = false
        private set
    var onEditor: (open: Boolean) -> Unit = {}

    /** Main thread. Closes what is on top in OpenBreditor, or asks whether the changes shall be kept. */
    fun editorBack() = webView.evaluateJavascript("window.OpenBreditor && OpenBreditor.back()", null)

    /** Main thread. Loads the save [file] when the main menu is there, and opens OpenBreditor. */
    fun startEditor(file: String) = webView.evaluateJavascript("window.OpenBreditor && OpenBreditor.start(${escapeJsString(file)})", null)
    var onPadTick: (strength: Int) -> Unit = {}

    /** A command for `ControllerPage`; `args` as JavaScript. */
    fun pad(command: String, args: String = "") {
        if (pageReady) webView.evaluateJavascript("window.__obsPad('$command'${if (args.isEmpty()) "" else ",$args"})", null)
    }

    private inner class JsBridge {
        @JavascriptInterface
        fun padMode(mode: String) {
            webView.post { onPadMode(mode) }
        }

        @JavascriptInterface
        fun padFocus(fx: Float, fy: Float) {
            webView.post { onPadFocus(fx, fy) }
        }

        @JavascriptInterface
        fun padBack() {
            webView.post { onPadBack() }
        }

        @JavascriptInterface
        fun firstScreen() {
            webView.post { onFirstScreen() }
        }

        @JavascriptInterface
        fun openOptions() {
            webView.post { onOpenOptions() }
        }

        @JavascriptInterface
        fun editor(open: Boolean) {
            webView.post {
                editorOpen = open
                onEditor(open)
            }
        }

        @JavascriptInterface
        fun padTick(strength: Int) {
            webView.post { onPadTick(strength) }
        }

        @JavascriptInterface
        fun call(callId: Int, name: String, argsJson: String) {
            onEngineCall(callId, name, argsJson)
        }

        @JavascriptInterface
        fun pageReady() {
            webView.post { onPageReady() }
        }

        @JavascriptInterface
        fun feedback(held: Boolean) {
            val kind = if (held) HapticFeedbackConstants.LONG_PRESS else HapticFeedbackConstants.VIRTUAL_KEY
            webView.post { if (touchFeedback) webView.performHapticFeedback(kind) }
        }

        @JavascriptInterface
        fun textFocus(focused: Boolean, fieldY: Float) { // middle of the field, 0 to 1 of the page's height
            textFieldFocused = focused
            webView.post { onTextFocus(focused, fieldY) }
        }
    }

    companion object {
        // The game's controls are laid out for a mouse. `--obs-large` goes from 0, their size on a computer
        // and on a tablet, to 1 on a phone. The skills stand in rows of six, not eight, to have the room.
        private const val LARGE_CONTROLS_CSS = ":root{--obs-large:0;--obs-bar:var(--obs-large)}" +
            // The three parts of the bars of the map and the battle just fit a page of 1040; they may only grow where there is room.
            "@media(max-width:1233px){:root{--obs-bar:calc(0.75*var(--obs-large))}}" +
            "@media(max-width:1179px){:root{--obs-bar:calc(0.5*var(--obs-large))}}" +
            "@media(max-width:1126px){:root{--obs-bar:calc(0.15*var(--obs-large))}}" +
            "@media(max-width:1052px){:root{--obs-bar:0}}" +
            ".turnsequencebar-module .skills-container{position:absolute!important;left:0!important;bottom:0!important;width:0!important;height:0!important;margin:0!important;transform-origin:0 100%;transform:scale(calc(1.15 + 0.25*var(--obs-large))) translateX(-10.9rem)}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(6n+1){left:11.0rem!important;bottom:0!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(6n+2){left:15.2rem!important;bottom:0!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(6n+3){left:19.4rem!important;bottom:0!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(6n+4){left:23.6rem!important;bottom:0!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(6n+5){left:27.8rem!important;bottom:0!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(6n+6){left:32.0rem!important;bottom:0!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(n+7){bottom:4.7rem!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(n+13){bottom:9.4rem!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(n+19){bottom:14.1rem!important}" +
            ".turnsequencebar-module .skills-container>.l-skill:nth-child(n+25){bottom:18.8rem!important}" +
            ".turnsequencebar-module .top-container .buttons-container{transform:scale(calc(1 + 0.3*var(--obs-bar)));transform-origin:0 100%}" +
            ".tactical-screen .turnsequencebar-module{transform:scale(calc(1 + 0.1*var(--obs-bar)));transform-origin:50% 100%;bottom:calc(2.6rem - 2rem*var(--obs-large))!important}" +
            ".tactical-screen .topbar-container>.right-module-container{transform:scale(calc(1 + 0.25*var(--obs-bar)));transform-origin:100% 0}" +
            ".tactical-screen .topbar-container>.left-module-container,.new-log-container{transform:scale(calc(1 + 0.12*var(--obs-bar)));transform-origin:0 0}" +
            // The paper of the battle log ends before the text does.
            ".tactical-screen .topbar-event-log-module .ui-control.list{background-size:100% 41.1rem!important}" +
            ".tactical-screen .topbar-container>.middle-module-container{transform:scale(calc(1 + 0.12*var(--obs-bar)));transform-origin:50% 0}" +
            ".tactical-speed-controls-container{transform:translateY(calc(0.8rem*var(--obs-large))) scale(calc(1 + 0.12*var(--obs-large)));transform-origin:50% 0}" +
            ".world-screen>.topbar-container .left-module-container{transform:scale(calc(1 + 0.18*var(--obs-bar)));transform-origin:0 0}" +
            ".world-screen>.topbar-container .right-module-container{transform:scale(calc(1 + 0.18*var(--obs-bar)));transform-origin:100% 0}" +
            ".world-screen>.topbar-container .middle-module-container{transform:scale(calc(1 + 0.2*var(--obs-bar)));transform-origin:50% 0}" +
            ".world-screen>.active-contract-panel-container{transform:scale(calc(1 + 0.15*var(--obs-large)));transform-origin:100% 0;top:calc(6rem + 1.6rem*var(--obs-large))!important}" +
            "html .default-font-very-small,html .title-font-very-small,html .text-font-very-small,html .description-font-very-small{font-size:calc(1.2rem + .12rem*var(--obs-large))}" +
            "html .default-font-small,html .title-font-small,html .text-font-small,html .description-font-small{font-size:calc(1.4rem + .12rem*var(--obs-large))}" +
            "html .default-font-medium,html .title-font-medium,html .text-font-medium,html .description-font-medium{font-size:calc(1.6rem + .12rem*var(--obs-large))}" +
            "html .default-font-normal,html .title-font-normal,html .text-font-normal,html .description-font-normal{font-size:calc(1.8rem + .12rem*var(--obs-large))}"

        private const val PAGE_CSS = "img:not([src]),img[src=''],img.obs-no-picture{opacity:0!important}" +
            // The talent stars stick out above their bars.
            ".character-screen .l-stats-row-icon-column>img.talent{top:0.2rem!important;" +
            "transform:scale(0.85);transform-origin:left top}" +
            // The statues beside the character screen are 90.6rem high, more than the page. They are part of the
            // panel's picture: that one keeps its size without them, and they are drawn again to fit the page.
            // The numbers are the game's own picture's; the window fitter measures the one that is really there.
            ".character-screen .character-screen-statuetes{box-sizing:border-box;" +
            "padding:0 var(--obs-panel-right,17.3rem) 0 var(--obs-panel-left,20.6rem);background-origin:border-box;" +
            "background-clip:content-box}" +
            ".character-screen .character-screen-statuetes:before," +
            ".character-screen .character-screen-statuetes:after{content:'';position:fixed;" +
            "top:var(--obs-statue-top,.4rem);height:var(--obs-statue-high,calc(100% - .8rem));" +
            "background-image:inherit;background-repeat:no-repeat;background-size:auto 100%}" +
            ".character-screen .character-screen-statuetes:before{right:calc(50% + var(--obs-statue-l,50.4rem));" +
            "width:var(--obs-statue-lw,17.8rem);background-position:left top}" +
            ".character-screen .character-screen-statuetes:after{left:calc(50% + var(--obs-statue-r,53.7rem));" +
            "width:var(--obs-statue-rw,14.7rem);background-position:right top}" +
            // The panel starts 12.5rem into that picture and is 78.2rem high: the same gap above and below.
            ".character-screen:not(.large) .character-screen-statuetes{top:calc(50% - 51.6rem)!important;" +
            "bottom:auto!important;margin-top:0!important;margin-bottom:0!important}" +
            // Legends' obituary is 1800 wide and starts at the page's left edge; the game's own one is not.
            ".world-obituary-screen .dialog-1800-768{transform:scale(var(--obs-wide,1));transform-origin:0 50%}" +
            // Sliders: the box is as high as its picture, or it is drawn over the text above.
            "input[type=range]{height:4rem!important}.scale-label{margin-top:-0.6rem}" +
            // Options that mean nothing here: resolution, window, VSync and the hardware mouse cursor.
            ".options-menu-module .video-panel>.column:first-child," +
            ".options-menu-module .video-panel>.column+.column>.row:first-child," +
            ".options-menu-module .controls-panel>.column+.column{display:none}" +
            // MSU tells about new versions of mods at the bottom, where the lower page here has "Quit" and the dialogs' buttons.
            ".msu-popup-small.msu-popup-main-menu-screen{left:auto!important;right:1rem;top:1rem;bottom:auto!important;" +
            "transform:none!important}" +
            // One line, as it was meant: it broke in two by a few pixels.
            ".main-menu-module .is-map-seed{white-space:nowrap;font-size:1.45rem!important}" +
            // Reforged centres these over the bars below them, but the bars are a little wider.
            ".rf_tacticalTooltipWaitContainer,.rf_tacticalTooltipReachContainer{width:19.6rem!important}" +
            // The names of the enemies float in their table, which holds them at the top of the row, above their icons.
            ".world-combat-dialog .right-column .entity-label{float:none!important;vertical-align:middle}" +
            // Both lines are wider than the box they are in, and ran out of it at the right only.
            ".world-screen .paused-label,.world-screen .paused-spacebar-label{width:30rem!important;" +
            "margin-left:calc(50% - 15rem)!important;margin-right:0!important;text-align:center}" +
            ".paused-spacebar-label,.paused-spacebar-label>div{font-size:0!important}.paused-spacebar-label:after{" +
            "content:'(Tap a speed button)';font-size:calc(1.4rem + .12rem*var(--obs-large))!important}" +
            ".obs-pressed{filter:brightness(1.35)}" + LARGE_CONTROLS_CSS

        /** 1 for a phone, 0 for a tablet, by the height of the screen in dp. */
        fun phoneFactor(heightDp: Float): Float = ((600f - heightDp) / 200f).coerceIn(0f, 1f)
        const val VIRTUAL_HOST = "coui.openbros.local"

        /** The scripts of the game and its mods reach only the game's own files, also with a WebSocket or a worker. */
        private const val PAGE_POLICY = "default-src 'self' coui: data: blob: 'unsafe-inline' 'unsafe-eval'; " +
            "connect-src 'self' coui: data: blob:; worker-src 'none'; frame-src 'none'; object-src 'none'; form-action 'none'"

        fun extractCouiVirtualPath(uri: Uri): String? {
            return when (uri.scheme?.lowercase(Locale.US)) {
                "coui" -> {
                    val host = uri.host.orEmpty()
                    val path = uri.path.orEmpty()
                    (host + path).trimStart('/')
                }
                "https", "http" -> {
                    if (uri.host.equals(VIRTUAL_HOST, ignoreCase = true)) {
                        uri.path.orEmpty().trimStart('/')
                    } else {
                        null
                    }
                }
                else -> null
            }
        }

        fun guessMimeType(path: String): String {
            if (path.startsWith("procedural/")) return "image/png" // drawn by the game
            return when (path.substringAfterLast('.', "").lowercase(Locale.US)) {
                "html", "htm" -> "text/html"
                "js" -> "application/javascript"
                "css" -> "text/css"
                "json" -> "application/json"
                "png" -> "image/png"
                "jpg", "jpeg" -> "image/jpeg"
                "webp" -> "image/webp"
                "svg" -> "image/svg+xml"
                "ttf" -> "font/ttf"
                "otf" -> "font/otf"
                "woff" -> "font/woff"
                "woff2" -> "font/woff2"
                else -> "application/octet-stream"
            }
        }

        private fun isTextMime(path: String): Boolean {
            val ext = path.substringAfterLast('.', "").lowercase(Locale.US)
            return ext in setOf("html", "htm", "js", "css", "json", "svg")
        }

        private fun escapeJsString(s: String): String {
            val sb = StringBuilder(s.length + 2)
            sb.append('"')
            for (ch in s) {
                when (ch) {
                    '"' -> sb.append("\\\"")
                    '\\' -> sb.append("\\\\")
                    '\n' -> sb.append("\\n")
                    '\u2028', '\u2029' -> sb.append("\\u").append(Integer.toHexString(ch.code))
                    '\r' -> sb.append("\\r")
                    else -> sb.append(ch)
                }
            }
            sb.append('"')
            return sb.toString()
        }

        // Runs before every script of `ui/main.html`. Connects `window.engine` to `OpenBrosNative` and
        // turns touches into the mouse events that the game's jQuery UI listens for.
        /** Fits all windows, also those of mods, to the page. Runs in the page. */
        private const val WINDOW_FITTER_JS = """
(function () {
    // Fits every window to the page when it opens or changes, so that the windows of mods need no rules of
    // their own. A window is the outermost large box with a picture behind it. Only what is certainly wrong is
    // touched, and only once the window stands still.
    if (window.__obsFit === false) return;
    var seen = new WeakMap(), timer = 0, pause = 120;
    function rem() { return parseFloat(getComputedStyle(document.documentElement).fontSize) || 10; }
    function pictured(s) { return s.content !== 'none' && s.backgroundImage !== 'none'; }
    function near(a, b) { return Math.abs(a - b) < 1; }

    // What was changed for each window, so that a window whose content changes is measured as the page made it.
    var changes = new Map();
    function change(w, e, name, value) {
        var list = changes.get(w);
        if (!list) changes.set(w, list = []);
        if (list.some(function (c) { return c.e === e && c.name === name; })) return;
        var c = { e: e, name: name, was: e.style.getPropertyValue(name), priority: e.style.getPropertyPriority(name) };
        e.style.setProperty(name, value, 'important');
        c.mine = e.style.getPropertyValue(name);
        list.push(c);
    }
    function undo(w) {
        (changes.get(w) || []).forEach(function (c) {
            if (c.e.style.getPropertyValue(c.name) !== c.mine || !c.e.style.getPropertyPriority(c.name)) return; // the page's own since
            if (c.was) c.e.style.setProperty(c.name, c.was, c.priority); else c.e.style.removeProperty(c.name);
        });
        changes.delete(w);
    }

    // Whether the page's edge cuts off something in this box. Else it is a background that reaches beyond the page.
    function cutsContent(box) {
        var W = innerWidth, H = innerHeight, all = box.getElementsByTagName('*');
        for (var i = 0; i < all.length && i < 3000; ++i) {
            var e = all[i];
            if (!/^(IMG|INPUT|BUTTON|TEXTAREA|SELECT)$/.test(e.tagName) &&
                ![].some.call(e.childNodes, function (n) { return n.nodeType === 3 && /\S/.test(n.nodeValue); })) continue;
            var b = e.getBoundingClientRect();
            if (e.closest('.velocity-animating')) continue; // still on its way in
            if (!b.width || !b.height || b.left >= -1 && b.top >= -1 && b.right <= W + 1 && b.bottom <= H + 1) continue;
            if (!e.closest('.aciSb_cnt,.jspContainer,.scroll-container,.jspPane')) return true;
        }
        return false;
    }

    // A background: it is as large as the page, or reaches beyond it with nothing that one has to see there.
    function fillsPage(c, b) {
        var W = innerWidth, H = innerHeight;
        return b.left <= 1 && b.top <= 1 && b.right >= W - 1 && b.bottom >= H - 1 && (b.width < W + 3 && b.height < H + 3 || !cutsContent(c));
    }
    // Whether it can be seen, with everything around it. A screen that fades out keeps its windows as they are.
    function shown(e) {
        for (; e && e !== document.documentElement; e = e.parentElement) {
            var s = getComputedStyle(e);
            if (s.display === 'none' || s.visibility === 'hidden' || +s.opacity < 0.95) return false;
        }
        return true;
    }

    function windows() {
        var W = innerWidth, H = innerHeight, found = [];
        (function walk(e, depth) {
            for (var c = e.firstElementChild; c; c = c.nextElementSibling) {
                if (c.tagName === 'SCRIPT' || c.tagName === 'STYLE' || c.classList.contains('aciSb_cnt') || c.id === 'openbreditor') continue; // that one fits itself
                // One that was made smaller here still counts with its own size, or it would jump back and forth.
                var b = c.getBoundingClientRect(), s, own = changes.has(c);
                var wide = own ? c.offsetWidth : b.width, high = own ? c.offsetHeight : b.height;
                if (wide >= W * (high > H || b.top < -1 || b.bottom > H + 1 ? 0.15 : 0.25) && high >= H * 0.3 && b.right > 0 && b.left < W && b.bottom > 0 && b.top < H) {
                    s = getComputedStyle(c);
                    if (s.visibility === 'hidden' || +s.opacity < 0.95) continue;
                    if (!fillsPage(c, b) && (pictured(s) || pictured(getComputedStyle(c, '::before')))) { found.push(c); continue; }
                }
                if (depth < 9 && (b.width || b.height || c.firstElementChild) && c.offsetWidth + c.offsetHeight + c.childElementCount) walk(c, depth + 1);
            }
        })(document.body, 0);
        return found;
    }

    // Larger than the page, partly outside it, or a little beside its middle.
    function place(w, r) {
        if (w.closest('.character-screen') && !w.closest('.popup-dialog')) return; // see `panel`
        var W = innerWidth, H = innerHeight, b = w.getBoundingClientRect(), rim = 0.7 * r;
        if (b.height < H * 0.4 && b.width <= W) return; // a small box may well belong at the side
        var midX = b.left + b.width / 2, midY = b.top + b.height / 2;
        if (midX < 0 || midX > W || midY < 0 || midY > H) return; // most of it is outside: put away there
        var k = Math.min(1, (W - 2 * rim) / b.width, (H - 2 * rim) / b.height);
        if (k > 0.995) k = 1;
        function shift(start, size, page) {
            var middle = start + size / 2, half = size * k / 2, off = page / 2 - middle;
            var before = middle - half, after = page - middle - half;
            if (size > page * 0.6) {
                var cut = start < -1 || start + size > page + 1;
                return cut || Math.abs(off) <= 2 * r && Math.abs(off) > 0.25 * r ? off : 0;
            }
            if (Math.min(before, after) >= -1) return 0;
            return before < after ? rim - before : after - rim; // at the side, so it stays there
        }
        var x = shift(b.left, b.width, W), y = shift(b.top, b.height, H);
        if (k === 1 && !x && !y) return;
        // Not `transform`, which many windows use themselves, around a point of their own: so the shift is measured.
        if (k !== 1) change(w, w, 'scale', k.toFixed(4));
        var now = w.getBoundingClientRect();
        x += midX - (now.left + now.width / 2);
        y += midY - (now.top + now.height / 2);
        change(w, w, 'translate', x.toFixed(1) + 'px ' + y.toFixed(1) + 'px');
        // Inside something that is itself drawn smaller it moves less than that.
        var then = w.getBoundingClientRect(), mx = then.left - now.left, my = then.top - now.top;
        var part = Math.abs(x) > Math.abs(y) ? mx / x : my / y;
        if (!(part > 0.2 && part < 5) || Math.abs(part - 1) < 0.02) return;
        w.style.setProperty('translate', (x / part).toFixed(1) + 'px ' + (y / part).toFixed(1) + 'px', 'important');
        changes.get(w).forEach(function (c) { if (c.e === w && c.name === 'translate') c.mine = w.style.getPropertyValue('translate'); });
    }

    // The game's lists scroll up and down. A row that is slightly too wide gave them a second bar.
    function lists(w) {
        [].forEach.call(w.querySelectorAll('.scroll-container,.jspPane'), function (c) {
            var room = c.parentNode.clientWidth, over = c.scrollWidth - room;
            if (!room || over < 1 || over > room * 0.15) return;
            [].forEach.call(c.children, function (e) {
                if (e.offsetLeft + e.offsetWidth > room) { change(w, e, 'max-width', '100%'); change(w, e, 'box-sizing', 'border-box'); }
            });
        });
    }

    // Text that touches the window's frame, which is part of its picture, or that its own box cuts off.
    function texts(w, r) {
        var walker = document.createTreeWalker(w, NodeFilter.SHOW_TEXT), range = document.createRange(), n, jobs = [];
        var b = w.getBoundingClientRect(), count = 0, clips = new Map();
        // Where the box around it cuts text off below, unless the text can be scrolled.
        function clip(e) {
            if (e === w || e.matches('.aciSb_cnt,.jspContainer,.scroll-container,.jspPane')) return Infinity;
            if (!clips.has(e)) {
                var cuts = getComputedStyle(e).overflowY === 'hidden';
                clips.set(e, Math.min(clip(e.parentElement), cuts ? e.getBoundingClientRect().bottom : Infinity));
            }
            return clips.get(e);
        }
        // The same at the right, where a name in a mod's wide font runs out of the card that shows it.
        var sides = new Map();
        function side(e) {
            if (e === w || e.matches('.aciSb_cnt,.jspContainer,.scroll-container,.jspPane')) return Infinity;
            if (!sides.has(e)) {
                var cuts = getComputedStyle(e).overflowX === 'hidden';
                sides.set(e, Math.min(side(e.parentElement), cuts ? e.getBoundingClientRect().right : Infinity));
            }
            return sides.get(e);
        }
        while ((n = walker.nextNode()) && count < 1500) {
            if (!/\S/.test(n.nodeValue)) continue;
            var e = n.parentElement;
            if (!e || !e.offsetWidth) continue;
            ++count;
            range.selectNodeContents(n);
            var t = range.getBoundingClientRect(), s = getComputedStyle(e);
            if (!t.width || t.right < b.left || t.left > b.right) continue;
            var block = e;
            while (block !== w && getComputedStyle(block).display === 'inline') block = block.parentElement;
            if (block === w || window.__obsTexts && block.matches(window.__obsTexts)) continue; // those have a fitter of their own
            var end = clip(block), top = block.getBoundingClientRect().top;
            if (t.bottom > end + 2 && t.height > 2 * parseFloat(s.fontSize) && end - top > 0.7 * (t.bottom - top)) {
                jobs.push([block, 'font-size', (end - top) / (t.bottom - top) * parseFloat(s.fontSize) + 'px']);
                continue;
            }
            var lines = range.getClientRects(), height = parseFloat(s.lineHeight) || 1.3 * parseFloat(s.fontSize);
            // A title with room for one line, which a mod's font broke in two: the second one is cut off.
            if (lines.length > 1 && t.bottom > end + 0.5 * height && end - top < 1.7 * height && end > top) {
                var whole = [].reduce.call(lines, function (sum, l) { return sum + l.width + 0.3 * parseFloat(s.fontSize); }, 0);
                var part = 0.97 * block.clientWidth / whole;
                if (part > 0.55) { jobs.push([block, 'font-size', Math.min(1, part) * parseFloat(s.fontSize) + 'px']); continue; }
            }
            if (s.whiteSpace === 'nowrap' || lines.length === 1) {
                var over = block.scrollWidth - block.clientWidth;
                if (over > 1 && block.childElementCount === 0 && getComputedStyle(block).overflowX === 'hidden' && !block.closest('input,textarea')) {
                    jobs.push([block, 'font-size', Math.max(0.7, block.clientWidth / block.scrollWidth) * parseFloat(s.fontSize) + 'px']);
                    continue;
                }
                var room = block.getBoundingClientRect().width;
                if (room && t.width > room + 1 && t.right > side(block) - 1 && !block.closest('input,textarea')) {
                    jobs.push([block, 'font-size', Math.max(0.65, 0.98 * room / t.width) * parseFloat(s.fontSize) + 'px']);
                    continue;
                }
                // A name in a list's row that runs into what is beside it, such as the level.
                var beside = block.nextElementSibling, by = beside && block.closest('.list-entry') && beside.getBoundingClientRect();
                if (by && by.width && by.left > t.left && by.left < t.right - 1 && by.top < t.bottom - 4 && by.bottom > t.top + 4) {
                    var free = (by.left - 0.3 * r - t.left) / t.width;
                    if (free > 0.6) { jobs.push([block, 'font-size', free * parseFloat(s.fontSize) + 'px']); continue; }
                }
                // A line that is only a little too long for its list, which gets a second scroll bar from it.
                var list = s.whiteSpace === 'nowrap' && block.closest('.aciSb_cnt');
                var past = list ? t.right + 2 - list.getBoundingClientRect().right : 0;
                if (past > 2 && past < 0.35 * t.width) jobs.push([block, 'font-size', (1 - past / t.width) * parseFloat(s.fontSize) + 'px']);
            } else {
                var edge = 2.6 * r, right = b.right - t.right, left = t.left - b.left;
                if (right < 1.7 * r && right > -r) jobs.push([block, 'padding-right', parseFloat(getComputedStyle(block).paddingRight) + edge - right + 'px']);
                if (left < 1.7 * r && left > -r) jobs.push([block, 'padding-left', parseFloat(getComputedStyle(block).paddingLeft) + edge - left + 'px']);
            }
        }
        // Of two lines in one box the longer one decides: `change` takes only the first size for it.
        jobs.sort(function (a, b) { return (a[1] === 'font-size' ? parseFloat(a[2]) : 1e4) - (b[1] === 'font-size' ? parseFloat(b[2]) : 1e4); });
        jobs.forEach(function (j) {
            change(w, j[0], j[1], j[2]);
            if (j[1] !== 'font-size') change(w, j[0], 'box-sizing', 'border-box');
        });
    }

    // The character screen's panel and the statues beside it are one picture, higher than the page. The page keeps the
    // panel at its size and draws the statues again, smaller (PAGE_CSS). Mods bring pictures of their own, in which the
    // panel is somewhere else. So it is looked for: it alone reaches down to the picture's last rows.
    var panels = new Map(), panelKey = '';
    function panelIn(url, then) {
        if (panels.has(url)) return then(panels.get(url));
        var img = new Image();
        function done(p) { panels.set(url, p); then(p); }
        img.onerror = function () { done(null); };
        img.onload = function () {
            var p = null;
            try {
                var w = img.naturalWidth, h = img.naturalHeight, c = document.createElement('canvas'), g = c.getContext('2d', { willReadFrequently: true });
                var ends = function (high, wide, x, y) { // the first and last solid pixel of a row or column
                    c.width = wide; c.height = high;
                    g.drawImage(img, x, y, wide, high, 0, 0, wide, high);
                    var d = g.getImageData(0, 0, wide, high).data, n = wide * high, a = 0, b = n;
                    while (a < n && d[4 * a + 3] < 128) ++a;
                    while (b > a && d[4 * b - 1] < 128) --b;
                    return [a, b];
                };
                var across = ends(1, w, 0, h - 4), down = ends(h, 1, w >> 1, 0);
                if (across[1] - across[0] > 0.5 * w && down[1] - down[0] > 0.6 * h && down[1] > 0.95 * h)
                    p = { url: url, img: img, w: w, h: h, left: across[0], right: across[1], top: down[0], end: down[1] };
            } catch (e) { p = null; }
            done(p);
        };
        img.src = url.replace(/^coui:\/\//i, location.origin + '/');
    }
    // What a statue holds over the panel, or above it, would stay there alone: a hat's tassel, the back of a helmet.
    function withoutStatues(p, then) {
        if (p.clean) return then(p.clean);
        try {
            var c = document.createElement('canvas'), g = c.getContext('2d', { willReadFrequently: true });
            c.width = p.w; c.height = p.h;
            g.drawImage(p.img, 0, 0);
            g.clearRect(p.left, 0, p.right - p.left, p.top);
            function light(x) {
                var d = g.getImageData(x, p.top + 4, 72, 44).data, sum = 0;
                for (var i = 0; i < d.length; i += 4) sum += d[i] + d[i + 1] + d[i + 2];
                return sum;
            }
            [[p.left + 8, p.left + 90], [p.right - 80, p.right - 162]].forEach(function (x) { // the panel beside it is put over it
                if (light(x[0]) > 1.3 * light(x[1])) g.drawImage(c, x[1], p.top, 72, 56, x[0], p.top, 72, 56);
            });
            c.toBlob(function (b) { then(p.clean = b ? URL.createObjectURL(b) : p.url); });
        } catch (e) { then(p.clean = p.url); }
    }
    function panel(r) {
        var e = document.querySelector('.character-screen .character-screen-statuetes'), wide = e && e.offsetWidth, high = e && e.offsetHeight;
        var inner = wide && e.querySelector('.character-screen-container');
        if (!inner || inner.offsetParent !== e) return;
        var key = [document.documentElement.className, e.parentNode.className, e.className, wide, high, innerWidth, innerHeight].join('|');
        if (key === panelKey) return;
        panelKey = key;
        ['background-image', 'background-size', 'background-position', 'left'].forEach(function (n) { e.style.removeProperty(n); });
        // The panel with its statues is wider than the page of a tablet. It then began at the left edge, and left the page
        // at the right.
        if (wide > innerWidth) {
            var middle = (innerWidth - wide) / 2, end = middle + inner.offsetLeft + inner.offsetWidth;
            e.style.left = middle + Math.min(0, innerWidth - 0.6 * r - end) + 'px';
        }
        var url = /^url\("([^"]+)"\)$/.exec(getComputedStyle(e).backgroundImage);
        if (!url) return;
        function off(p) { return p ? Math.abs(p.w / p.h * high / wide - 1) : 9; }
        panelIn(url[1], function (p) {
            if (off(p) < 0.02) return fit(p);
            // Pictures for a larger screen often have a smaller one beside them.
            panelIn(url[1].replace(/(\.\w+)$/, '_small$1'), function (small) { fit(off(small) < off(p) ? small : p); });
        });
        function fit(p) {
            if (!p || key !== panelKey) return;
            // Where the game's own picture has its panel, around what the screen shows in it.
            var L = inner.offsetLeft - 0.2 * r, R = inner.offsetLeft + inner.offsetWidth + 0.6 * r;
            var T = inner.offsetTop - 0.1 * r, B = inner.offsetTop + inner.offsetHeight - 0.2 * r;
            var sx = wide / p.w, sy = high / p.h, x = 0, y = 0;
            if ([p.left * sx - L, p.right * sx - R, p.top * sy - T, p.end * sy - B].some(function (d) { return Math.abs(d) > 0.4 * r; })) {
                sx = (R - L) / (p.right - p.left); sy = (B - T) / (p.end - p.top);
                x = L - p.left * sx; y = T - p.top * sy;
            }
            L = x + p.left * sx; R = x + p.right * sx;
            var tall = Math.min(innerHeight - 0.8 * r, high), k = tall / p.h, top = tall < high ? 0.4 * r : e.getBoundingClientRect().top;
            function set(name, value) { e.style.setProperty(name, value.toFixed(1) + 'px'); }
            set('--obs-panel-left', L); set('--obs-panel-right', wide - R);
            set('--obs-statue-top', top); set('--obs-statue-high', tall);
            set('--obs-statue-l', wide / 2 - L); set('--obs-statue-lw', p.left * k);
            set('--obs-statue-r', R - wide / 2); set('--obs-statue-rw', (p.w - p.right) * k);
            e.style.setProperty('background-size', p.w * sx + 'px ' + p.h * sy + 'px', 'important');
            e.style.setProperty('background-position', x + 'px ' + y + 'px', 'important');
            withoutStatues(p, function (clean) {
                if (key === panelKey && clean !== url[1]) e.style.setProperty('background-image', 'url("' + clean + '")', 'important');
            });
        }
    }

    // Changes with what the window shows. A tab that opens changes only the heights.
    function contentOf(w) {
        var all = w.getElementsByTagName('*'), heights = 0;
        for (var i = 0; i < all.length && i < 3000; ++i) heights += all[i].scrollHeight;
        return all.length + ':' + heights + ':' + w.textContent;
    }

    function pass() {
        timer = 0;
        if (!document.body) return;
        var started = performance.now(), r = rem(), again = false;
        var found = windows();
        panel(r);
        changes.forEach(function (list, w) {
            if (!w.isConnected) { undo(w); seen.delete(w); } // the page may show it again
            else if (found.indexOf(w) < 0) {
                var b = w.getBoundingClientRect(); // it has become a small box, or fills the page now
                if (b.width && b.right > 0 && b.bottom > 0 && b.left < innerWidth && b.top < innerHeight && shown(w)) { undo(w); seen.delete(w); }
            }
        });
        found.forEach(function (w) {
            var b = w.getBoundingClientRect(), at = [b.left, b.top, b.width, b.height], old = seen.get(w);
            if (!old || !old.at.every(function (v, i) { return near(v, at[i]); })) { // still moving
                seen.set(w, { at: at, size: '' });
                again = true;
                return;
            }
            if (old.size === contentOf(w)) return;
            // The page may animate every change of its windows. Then this would measure one that is on its way.
            var animated = w.style.getPropertyValue('transition'), priority = w.style.getPropertyPriority('transition');
            w.style.setProperty('transition', 'none', 'important');
            undo(w);
            if (!fillsPage(w, w.getBoundingClientRect())) place(w, r);
            lists(w);
            texts(w, r);
            b = w.getBoundingClientRect();
            old.at = [b.left, b.top, b.width, b.height];
            old.size = contentOf(w);
            w.style.removeProperty('transition');
            if (animated) w.style.setProperty('transition', animated, priority);
        });
        pause = Math.min(1000, Math.max(120, 40 * (performance.now() - started))); // the map changes something all the time
        if (again) plan(60);
    }

    function plan(ms) {
        if (!timer) timer = setTimeout(pass, ms);
    }

    new MutationObserver(function () { plan(pause); }).observe(document.documentElement,
        { childList: true, subtree: true, attributes: true, attributeFilter: ['class', 'style'] });
    // What the page does not change itself: an animation has ended, a picture has got its size.
    ['transitionend', 'animationend', 'load'].forEach(function (type) {
        document.addEventListener(type, function () { plan(pause); }, true);
    });
    function anew() { seen = new WeakMap(); panelKey = ''; plan(120); }
    addEventListener('resize', anew);
    document.fonts.addEventListener('loadingdone', anew); // a mod's font may be wider than the one before it
})();
"""

        /** Keeps scaled parts of the page scaled, and centres the texts of all buttons. Runs in the page. */
        private const val TEXT_CENTERER_JS = """
(function () {
    // The game's animations have a mode for phones that puts a `transform` of its own on what fades or moves. That
    // took away the size that a scaled part of the page has, for as long as it lasted.
    document.addEventListener('DOMContentLoaded', function () {
        var v = window.jQuery && jQuery.Velocity;
        if (v && v.defaults) v.defaults.mobileHA = false;
    });
})();
(function () {
    // Puts the text of every button into the middle of what one sees of its picture. The game placed its texts for its
    // own font, picture and page engine; mods bring other fonts and pictures. So both are measured, not known.
    var TEXTS = '.ui-control[class*="button"]>.label,[class*="progressbar-container"]>[class*="progressbar-label"],.l-stats-row .progressbar>.label';
    if (window.__obsFit === false) return;
    window.__obsTexts = TEXTS;
    var arts = new Map(), done = new WeakMap(), fonts = 0, timer = 0, pause = 150, pen = null;
    var tight = new WeakMap();

    // Which part of a picture's height is solid, 0..1. Shadows and glow around a button do not count.
    function solidPart(img) {
        var w = Math.min(64, img.width), h = img.height, c = document.createElement('canvas');
        if (!w || !h || h > 400) return null;
        c.width = w; c.height = h;
        var g = c.getContext('2d', { willReadFrequently: true });
        g.drawImage(img, 0, 0, w, h);
        var d = g.getImageData(0, 0, w, h).data, top = -1, end = -1;
        for (var y = 0; y < h; ++y) {
            var solid = 0;
            for (var x = 0; x < w; ++x) if (d[4 * (y * w + x) + 3] > 200) ++solid;
            if (solid < 0.6 * w) continue;
            if (top < 0) top = y;
            end = y + 1;
        }
        return end - top < 0.3 * h ? null : { top: top / h, end: end / h };
    }
    function artOf(url) { // undefined: still loading, null: not usable
        if (arts.has(url)) return arts.get(url);
        arts.set(url, undefined);
        var img = new Image();
        img.onload = function () {
            var part = null;
            try { part = solidPart(img); } catch (e) { part = null; }
            arts.set(url, part);
            plan(30);
        };
        img.onerror = function () { arts.set(url, null); plan(30); };
        img.src = url.replace(/^coui:\/\//i, location.origin + '/');
        return undefined;
    }

    // The middle of the capitals in this one line of text, on the page.
    function middleOf(range, s) {
        var t = range.getBoundingClientRect();
        pen = pen || document.createElement('canvas').getContext('2d');
        pen.font = s.fontStyle + ' ' + s.fontWeight + ' ' + s.fontSize + ' ' + s.fontFamily;
        var m = pen.measureText('E'), high = m.fontBoundingBoxAscent + m.fontBoundingBoxDescent;
        if (!high || !t.height) return NaN;
        return t.top + t.height * (m.fontBoundingBoxAscent - m.actualBoundingBoxAscent / 2) / high;
    }

    // How far the text has to move, in the page's own units. 0 where it is not certain.
    function shiftOf(button, label, now) {
        var range = document.createRange(), s = getComputedStyle(label), b = getComputedStyle(button);
        range.selectNodeContents(label);
        if (range.getClientRects().length !== 1 || label.childElementCount) return 0;
        var url = /^url\("([^"]+)"\)$/.exec(b.backgroundImage), box = button.getBoundingClientRect();
        if (!url || !button.offsetHeight) return 0;
        var art = artOf(url[1]);
        if (art === undefined) return undefined;
        if (!art) return 0;
        var size = b.backgroundSize.split(' '), high = parseFloat(size[1] || ''), k = box.height / button.offsetHeight;
        if (/%$/.test(size[1])) high *= button.offsetHeight / 100;
        if (!(high > 0) || !/^0(%|px)$/.test(b.backgroundPositionY || '0%')) return 0;
        var middle = middleOf(range, s), off = (box.top + (art.top + art.end) / 2 * high * k - middle) / k + now;
        // A text far from the middle was meant to be there.
        return !isFinite(off) || Math.abs(off) > 0.3 * high ? 0 : Math.abs(off) < 0.5 ? 0 : off;
    }

    // A text that is wider than its button, in a mod's font, gets smaller.
    function fitText(button, label) {
        var range = document.createRange(), url = getComputedStyle(button).backgroundImage;
        label.style.removeProperty('font-size');
        if (label.childElementCount || !/^url\(/.test(url)) return;
        range.selectNodeContents(label);
        if (range.getClientRects().length !== 1) return;
        var part = 0.92 * button.getBoundingClientRect().width / range.getBoundingClientRect().width;
        if (part < 0.99) label.style.setProperty('font-size', Math.max(0.65, part) * parseFloat(getComputedStyle(label).fontSize) + 'px', 'important');
    }
    function keyOf(button, label) {
        return [fonts, button.offsetHeight, button.offsetWidth, button.className, button.style.backgroundImage,
            label.offsetHeight, label.offsetWidth, label.className, label.textContent, starsEnd(button)].join(':');
    }
    // The talent stars lie over the start of a value's bar. Mods write longer values, and the stars covered them.
    function starsEnd(bar) {
        var row = /progressbar/.test(bar.className) && bar.closest('.l-stats-row'), stars = row && row.querySelector('img.talent');
        return stars && stars.offsetWidth && stars.getAttribute('src') ? stars.getBoundingClientRect().right : 0;
    }
    // How far the text has to move to the right.
    function besideStars(bar, label) {
        var end = starsEnd(bar), range = document.createRange(), box = bar.getBoundingClientRect();
        range.selectNodeContents(label);
        label.style.removeProperty('font-size');
        var t = range.getBoundingClientRect(), room = box.right - end - 5;
        if (!end || !t.width || t.left > end + 1 || room < 0.4 * box.width) return 0;
        if (t.width > room) {
            label.style.setProperty('font-size', Math.max(0.7, room / t.width) * parseFloat(getComputedStyle(label).fontSize) + 'px', 'important');
            t = range.getBoundingClientRect();
        }
        return Math.max(0, end + 2 + (room - t.width) / 2 - t.left) * bar.offsetWidth / box.width;
    }

    function pass() {
        timer = 0;
        var started = performance.now(), all = document.querySelectorAll(TEXTS), jobs = [];
        for (var i = 0; i < all.length; ++i) {
            var label = all[i], button = label.parentNode, high = button.offsetHeight;
            if (!high || !/\S/.test(label.textContent)) continue;
            var old = done.get(label);
            if (old && old.key === keyOf(button, label)) continue;
            if (button.matches('.is-active,:active')) { // a pressed text is lower for a moment
                // The open tab stays like that, so its text has to fit all the same.
                if (button.matches('.is-active') && !/progressbar/.test(label.className + button.className) && tight.get(label) !== keyOf(button, label)) {
                    fitText(button, label);
                    tight.set(label, keyOf(button, label));
                }
                continue;
            }
            label.style.removeProperty('translate');
            var bar = /progressbar/.test(label.className + button.className), aside = bar ? besideStars(button, label) : fitText(button, label) || 0;
            var by = shiftOf(button, label, 0);
            if (by !== undefined) jobs.push([label, keyOf(button, label), by, aside]);
            else if (old) label.style.setProperty('translate', old.move);
        }
        jobs.forEach(function (j) {
            var move = j[2] || j[3] ? j[3].toFixed(1) + 'px ' + j[2].toFixed(1) + 'px' : '';
            done.set(j[0], { key: j[1], move: move });
            j[0].style.setProperty('translate', move);
        });
        portraits();
        pause = Math.min(1000, Math.max(150, 40 * (performance.now() - started)));
    }

    // What one sees of a portrait, from its first to its last row, 0..1. undefined: still loading, null: not usable
    var bodies = new Map();
    function bodyOf(url) {
        if (bodies.has(url)) return bodies.get(url);
        if (bodies.size > 200) bodies.clear(); // a fighter has a new picture after every wound
        bodies.set(url, undefined);
        var img = new Image();
        img.onload = function () {
            var body = null;
            try {
                var w = img.width, h = img.height, c = document.createElement('canvas'), top = -1, end = 0, most = 0, rows = [];
                c.width = w; c.height = h;
                var g = c.getContext('2d', { willReadFrequently: true });
                g.drawImage(img, 0, 0);
                var d = g.getImageData(0, 0, w, h).data;
                for (var y = 0; y < h; ++y) {
                    var seen = 0;
                    for (var x = 0; x < w; ++x) if (d[4 * (y * w + x) + 3] > 128) ++seen;
                    rows.push(seen);
                    most = Math.max(most, seen);
                    if (top < 0 && seen > 2) top = y;
                }
                // The feet end where the body does: the shaft of an axe or hammer often reaches lower.
                for (end = h; end > 0 && rows[end - 1] < Math.max(3, 0.3 * most);) --end;
                if (end) body = { top: top / h, end: end / h };
            } catch (e) { body = null; }
            bodies.set(url, body);
            plan(30);
        };
        img.onerror = function () { bodies.set(url, null); plan(30); };
        img.src = url.replace(/^coui:\/\//i, location.origin + '/');
        return undefined;
    }

    // In the order of turns the game puts the middle of every portrait at one height. Creatures of mods have pictures
    // of many sizes, so they stood higher and lower, and the screen's edge cut off tall ones. Here all stand on one line.
    function portraits() {
        var line = 102, highest = -26, edge = 113; // in a place for a portrait, which is 130 high
        [].map.call(document.querySelectorAll('.turnsequencebar-module .image-layer>.entity-image'), function (img) {
            var layer = img.parentNode, high = img.offsetHeight, body = high && img.src ? bodyOf(img.src) : null;
            if (body === undefined || img.offsetParent !== layer) return null; // still loading
            if (!body) return [layer, 0];
            var by = line - (img.offsetTop + body.end * high), head = img.offsetTop + body.top * high + by;
            if (head < highest) by += Math.min(highest - head, edge - line); // else it covers the skills above the bar
            var was = parseFloat((layer.style.translate || '').split(' ')[1]) || 0;
            if (Math.abs(by) > 70) by = 0; // not a portrait as the game makes them
            return Math.abs(by - was) < 0.5 ? null : [layer, by];
        }).forEach(function (j) {
            if (!j) return;
            if (j[1]) j[0].style.setProperty('translate', '0 ' + j[1].toFixed(1) + 'px');
            else if (j[0].style.translate) j[0].style.removeProperty('translate');
        });
    }
    function plan(ms) { if (!timer) timer = setTimeout(pass, ms); }

    new MutationObserver(function () { plan(pause); }).observe(document.documentElement,
        { childList: true, subtree: true, attributes: true, attributeFilter: ['class', 'style'] });
    ['transitionend', 'load'].forEach(function (type) { // a wound gives a portrait another picture
        document.addEventListener(type, function () { plan(pause); }, true);
    });
    document.fonts.addEventListener('loadingdone', function () { ++fonts; plan(30); });
    addEventListener('resize', function () { ++fonts; plan(pause); });
})();
"""

        private const val COHERENT_AND_TOUCH_BRIDGE_JS = """
            (function() {
                if (window.__obsBridgeInstalled) return;
                window.__obsBridgeInstalled = true;
                window.__obsHoverMs = 400;
                window.RTCPeerConnection = window.webkitRTCPeerConnection = undefined; // the page's policy does not cover it
                window.__obsDp = 2; // CSS pixels of the page in one dp of the screen
                var nextCallId = 1;
                var pendingCalls = {};
                var screenSeen = false;

                // 0. Mods add their scripts to the page while it runs. The game's own browser reads them one by one, and
                // one that is added twice only once while it loads, with both copies run before anything after them.
                // Here they would run in any order, and a second copy would undo what the scripts in between have set.
                var append = Node.prototype.appendChild;
                var loading = {};
                Node.prototype.appendChild = function(node) {
                    var script = node && node.tagName === 'SCRIPT' && !node.isConnected && this.isConnected; // else it does not load yet
                    var src = script && (!node.type || /javascript/i.test(node.type)) && node.src; // jQuery runs some itself
                    if (src) {
                        node.async = false;
                        if (loading[src]) {
                            node.src = 'data:text/javascript,'; // still tells that it has loaded, in its turn
                        } else {
                            loading[src] = true;
                            var done = function() { delete loading[src]; };
                            node.addEventListener('load', done);
                            node.addEventListener('error', done);
                        }
                    }
                    return append.call(this, node);
                };

                // 1. `ui/coherent.js` assigns `window.engine`: connect it at that moment, so that the
                // calls the page makes while it loads already reach the game.
                var engine;
                Object.defineProperty(window, 'engine', {
                    configurable: true,
                    get: function() { return engine; },
                    set: function(value) {
                        engine = value;
                        if (!engine) return;
                        engine.isAttached = true;
                        engine.IsAttached = true;
                        engine.call = function(name) {
                            var args = Array.prototype.slice.call(arguments, 1);
                            var json = JSON.stringify(args); // can throw: then there is no call to wait for
                            var id = nextCallId++;
                            if (!screenSeen && args[1] === 'onModuleAnimating') {
                                screenSeen = true;
                                window.OpenBrosNative.firstScreen();
                            }
                            var promise = new Promise(function(resolve) { pendingCalls[id] = resolve; });
                            window.OpenBrosNative.call(id, String(name), json);
                            return promise;
                        };
                    }
                });
                window.__obsResolve = function(id, value) {
                    var fn = pendingCalls[id];
                    if (fn) {
                        delete pendingCalls[id];
                        fn(value);
                        if (heldScripts.length) setTimeout(releaseScripts, 0); // after what waits for the answer
                    }
                };

                // Mods add their scripts to the page while it runs. Coherent runs them one after the other, and
                // only after the calls made before them have reached the game. Chromium would run each one as
                // soon as it is there, before the scripts and the screens that it needs.
                var heldScripts = [];
                var createElement = Document.prototype.createElement, appendChild = Node.prototype.appendChild;
                function releaseScripts() {
                    while (heldScripts.length) {
                        var first = heldScripts[0];
                        if (Object.keys(pendingCalls).some(function(id) { return Number(id) < first.nextCall; })) return;
                        heldScripts.shift();
                        appendChild.call(first.parent, first.script);
                    }
                }
                Document.prototype.createElement = function() {
                    var el = createElement.apply(this, arguments);
                    if (el.tagName === 'SCRIPT') el.async = false;
                    return el;
                };
                Node.prototype.appendChild = function(node) {
                    if (!node || node.tagName !== 'SCRIPT' || !node.src || !this.isConnected) return appendChild.call(this, node);
                    heldScripts.push({ parent: this, script: node, nextCall: nextCallId });
                    releaseScripts();
                    return node;
                };
                window.__obsTrigger = function(name, args) {
                    if (!engine || !engine.trigger) return;
                    if (name === 'setUIScale') { // the page's width sets the size
                        uiScale = Number(Array.isArray(args) ? args[0] : args) || 1;
                        return;
                    }
                    if (lateOnes.length) lateOnes = lateOnes.filter(function(l) {
                        return !toPage(l[0], l[1], 0, ['x', 'y', 'scale'], function() { return uiScale; });
                    });
                    mapTooltips();
                    engine.trigger.apply(engine, Array.isArray(args) ? [name].concat(args) : [name]);
                };
                // The game sends positions in its own pixels, `gameWidth` to a screen.
                var gameWidth = 0, uiScale = 1;
                window.__obsSetWidth = function(viewport, game) {
                    gameWidth = game;
                    var meta = document.querySelector('meta[name=viewport]');
                    if (meta && meta.content !== viewport) meta.content = viewport;
                };
                // What Reforged draws on the map. Mods' scripts load after the page, so these are looked for until they are there.
                // It has divided its positions and sizes by the scale in the game's options already.
                var lateOnes = [['RF_HitchanceOverlay', 'setLabels'], ['RF_HitchanceOverlay', 'updatePositions'], ['RF_ScoutingOverlay', 'setBars']];
                function inPage(from, keys, scale) {
                    if (!from || typeof from !== 'object' || gameWidth <= 0) return from;
                    if (Array.isArray(from)) return from.map(function(one) { return inPage(one, keys, scale); });
                    var copy = Object.assign({}, from);
                    keys.forEach(function(k) {
                        if (typeof copy[k] === 'number') copy[k] *= window.innerWidth / gameWidth * (scale || 1);
                    });
                    return copy;
                }
                /** [index]: which argument has the position, or a list of them. */
                function toPage(owner, method, index, keys, scale) {
                    var proto = window[owner] && window[owner].prototype, original = proto && proto[method];
                    if (!original) return false;
                    proto[method] = function() {
                        var args = Array.prototype.slice.call(arguments);
                        args[index] = inPage(args[index], keys, scale && scale());
                        return original.apply(this, args);
                    };
                    return true;
                }
                document.addEventListener('DOMContentLoaded', function() {
                    toPage('TacticalScreenOrientationOverlayModule', 'updatePosition', 1, ['x', 'y', 'yOffset']);
                    mapTooltips();
                });
                // The page opens a tile's tooltip some time after the pointer got there, and the game does
                // not close it when a finger lifts. One that a finger was held for stays until the next touch.
                var pointerOnWorld = true, tooltips = null, tile = null, named = false;
                var tileCalls = ['mouseEnterTile', 'mouseHoverTile', 'mouseLeaveTile'], ours = [], leaveTile = null, inTileCall = false;
                // The game names a tile once and then only says that the pointer is still there. So a tile that
                // was named before a finger rested on it, or whose tooltip a touch closed, is named again.
                // Mods such as Nested Tooltips put their own functions in place of the page's: then this goes around those.
                function mapTooltips() {
                    var proto = window.TooltipModule && window.TooltipModule.prototype;
                    if (!proto || tileCalls.every(function(name, i) { return proto[name] && proto[name] === ours[i]; })) return;
                    var theirs = tileCalls.map(function(name) { return proto[name]; });
                    if (!theirs.every(Boolean)) return;
                    var enter = theirs[0], hover = theirs[1], leave = leaveTile = theirs[2];
                    ours = [function(at) {
                        tooltips = this;
                        tile = inPage(at, ['X', 'Y']);
                        named = pointerOnWorld;
                        if (named) enter.call(this, tile);
                    }, function(at) {
                        tooltips = this;
                        if (!pointerOnWorld) return;
                        if (!named && tile) {
                            named = true;
                            enter.call(this, tile);
                        }
                        hover.call(this, inPage(at, ['X', 'Y']));
                    }, function() {
                        tile = null;
                        leave.call(this);
                        if (byFinger && pointerOnWorld) closeInfo(); // the finger has moved on, whether the box has locked or not
                    }].map(function(own, i) {
                        return function() {
                            if (inTileCall) return theirs[i].apply(this, arguments); // a mod's function that calls the one before it
                            inTileCall = true;
                            try { own.apply(this, arguments); } finally { inTileCall = false; }
                        };
                    });
                    tileCalls.forEach(function(name, i) { proto[name] = ours[i]; });
                }
                window.__obsWorldPointer = function(state) {
                    var nested = !!(window.MSU && window.MSU.NestedTooltip), touched = state === 'ON' && lifted;
                    pointerOnWorld = state === 'ON';
                    lifted = state === 'LIFTED';
                    if (!tooltips || (lifted && (nested ? document.querySelector('.msu-nested-tooltip') : tooltips.mIsVisible))) return;
                    named = false;
                    if (!nested) tooltips.hideTileTooltip();
                    else {
                        leaveTile.call(tooltips);
                        if (touched) tooltips.hideTooltip(); // a locked one would keep the next from opening
                    }
                };
                var lifted = false;

                // The game clears a picture with an empty address, for which Chromium draws a frame.
                ['error', 'load'].forEach(function(type) {
                    document.addEventListener(type, function(e) {
                        if (e.target.tagName === 'IMG') e.target.classList.toggle('obs-no-picture', type === 'error');
                    }, true);
                });

                // Installed before jQuery's own handler: the page's scripts have run, `ready` has not.
                document.addEventListener('DOMContentLoaded', function() { window.OpenBrosNative.pageReady(); });

                // Our options are an entry of the game's own menu: in the main menu, on the map and in battle.
                document.addEventListener('DOMContentLoaded', function() {
                    var menu = window.MainMenuModule && window.MainMenuModule.prototype;
                    if (!menu) return;
                    ['createMainMenuButtons', 'createWorldMapMenuButtons', 'createTacticalMapMenuButtons'].forEach(function(name) {
                        var original = menu[name];
                        if (typeof original !== 'function') return;
                        menu[name] = function() {
                            var result = original.apply(this, arguments);
                            try {
                                var row = window.jQuery('<div class="row"><div class="l-center"></div></div>');
                                var before = this.mButtonContainer.find('.divider').last();
                                if (before.length) before.before(row); else this.mButtonContainer.append(row);
                                row.children().createTextButton('OpenBros Options', function() {
                                    window.OpenBrosNative.openOptions();
                                }, '', 4);
                                if (name === 'createTacticalMapMenuButtons') {
                                    var sizeRow = window.jQuery('<div class="row"><div class="l-center"></div></div>');
                                    row.after(sizeRow);
                                    sizeRow.children().createTextButton('Combat buttons', showCombatButtons, '', 4);
                                }
                                if (name !== 'createWorldMapMenuButtons' || !window.OpenBreditor) return result;
                                var second = window.jQuery('<div class="row"><div class="l-center"></div></div>');
                                row.after(second);
                                second.children().createTextButton('OpenBreditor', function() { window.OpenBreditor.open(); }, '', 4);
                            } catch (e) { console.error('No entry for the options: ' + e); }
                            return result;
                        };
                    });
                });

                function isTextField(el) {
                    return !!el && (el.tagName === 'TEXTAREA' || el.isContentEditable ||
                        (el.tagName === 'INPUT' && !/^(checkbox|radio|button|submit|range)$/i.test(el.type)));
                }
                function reportFocus(el) {
                    var text = isTextField(el), box = text ? el.getBoundingClientRect() : null;
                    window.OpenBrosNative.textFocus(text, text ? (box.top + box.bottom) / 2 / (window.innerHeight || 1) : 0);
                }
                document.addEventListener('focusin', function(e) { reportFocus(e.target); });
                document.addEventListener('focusout', function() { reportFocus(null); });

                // 2. The battle and the world map lie under see-through elements that fill the screen, so
                // only an element that shows something counts.
                function isDrawn(el) {
                    if (/^(IMG|INPUT|TEXTAREA|BUTTON|CANVAS|VIDEO)$/.test(el.tagName)) return true;
                    var style = getComputedStyle(el);
                    if (style.backgroundImage !== 'none' || style.borderImageSource !== 'none') return true;
                    if (!/^(transparent|rgba\(.*, 0\))$/.test(style.backgroundColor)) return true;
                    for (var n = el.firstChild; n; n = n.nextSibling) {
                        if (n.nodeType === 3 && n.nodeValue.trim()) return true;
                    }
                    return false;
                }
                function isFaded(el) {
                    for (; el && el !== document.body; el = el.parentElement) {
                        if (getComputedStyle(el).opacity === '0') return true;
                    }
                    return false;
                }
                window.__obsIsUi = function(x, y, except) {
                    return document.elementsFromPoint(x, y).some(function(el) {
                        return el !== document.body && el !== document.documentElement &&
                            !(except && el.closest(except)) && isDrawn(el) && !isFaded(el);
                    });
                };
                window.__obsHitTest = function(fx, fy, finger) {
                    var x = fx * window.innerWidth, y = fy * window.innerHeight;
                    var isUi = window.__obsIsUi(x, y);
                    if (!isUi && finger) isUi = !!buttonNear(x, y, 6);
                    byFinger = !!finger;
                    if (finger) guardInfo();
                    if (!isUi) { // a touch on the map closes a menu's tooltip
                        hover(null, x, y);
                        if (finger) closeInfo();
                    }
                    return isUi;
                };

                // Pages may handle clicks in an element around the button, for all that a selector finds in it.
                function clickedFromOutside(el) {
                    if (!window.jQuery) return false;
                    for (var p = el.parentNode; p; p = p.parentNode) {
                        var events = window.jQuery._data(p, 'events');
                        if (events && ['click', 'mousedown'].some(function(type) {
                            var list = events[type];
                            return !!list && list.slice(0, list.delegateCount).some(function(h) {
                                return window.jQuery(h.selector, p).is(el);
                            });
                        })) return true;
                    }
                    return false;
                }
                window.__obsClickable = function(el) {
                    if (/^(BUTTON|INPUT|TEXTAREA|SELECT)$/.test(el.tagName) || el.classList.contains('skill') || el.onclick) return true;
                    var events = window.jQuery && window.jQuery._data(el, 'events');
                    return !!events && !!(events.click && events.click.length > events.click.delegateCount ||
                        events.mousedown && events.mousedown.length > events.mousedown.delegateCount);
                };
                // The button that this element belongs to: what has a click handler, but no whole screen.
                function buttonOf(el) {
                    for (; el && el !== document.body && el !== document.documentElement; el = el.parentElement) {
                        if (!window.__obsClickable(el) && !clickedFromOutside(el)) continue;
                        var box = el.getBoundingClientRect();
                        return box.width * box.height < window.innerWidth * window.innerHeight / 8 ? el : null;
                    }
                    return null;
                }
                function distance(el, x, y) {
                    var box = el.getBoundingClientRect();
                    return Math.hypot(Math.max(box.left - x, 0, x - box.right), Math.max(box.top - y, 0, y - box.bottom));
                }
                // The game's buttons were made for a mouse and are smaller than a finger: the closest one
                // within `dp` of the touch, as the element that is there.
                function buttonNear(x, y, dp) {
                    var best = null, bestDistance = dp * window.__obsDp;
                    for (var ring = 1; ring <= 2; ring++) {
                        for (var i = 0; i < 8; i++) {
                            var r = dp * window.__obsDp * ring / 2, a = i * Math.PI / 4;
                            var el = document.elementFromPoint(x + r * Math.cos(a), y + r * Math.sin(a));
                            var found = el && buttonOf(el);
                            if (!found || isFaded(found)) continue;
                            var d = distance(found, x, y);
                            if (d < bestDistance) { best = el; bestDistance = d; }
                        }
                    }
                    return best;
                }

                // 3. Mouse events
                var hovered = null;
                var ctrl = false, shift = false, alt = false;
                window.__obsReleaseModifiers = function() { ctrl = shift = alt = false; };
                window.__obsKey = function(code, down, withCtrl, withShift, withAlt) {
                    ctrl = code === 17 ? down : withCtrl;
                    shift = code === 16 ? down : withShift;
                    alt = code === 18 ? down : withAlt;
                    var ev = new KeyboardEvent(down ? 'keydown' : 'keyup', { bubbles: true, cancelable: true, view: window,
                        keyCode: code, which: code, ctrlKey: ctrl, shiftKey: shift, altKey: alt });
                    if (ev.keyCode !== code) Object.defineProperty(ev, 'keyCode', { value: code });
                    (document.activeElement || document.body || document).dispatchEvent(ev);
                };
                function fireMouse(target, type, x, y, button, related) {
                    if (!target) return;
                    var held = type === 'mousedown' || (type === 'mousemove' && pressed);
                    target.dispatchEvent(new MouseEvent(type, {
                        bubbles: true, cancelable: true, view: window,
                        clientX: x, clientY: y, screenX: x, screenY: y,
                        button: button || 0, buttons: held ? (button === 2 ? 2 : 1) : 0,
                        ctrlKey: ctrl, shiftKey: shift, altKey: alt,
                        relatedTarget: related || null
                    }));
                }
                // jQuery derives mouseenter and mouseleave from these two events.
                function hover(el, x, y) {
                    if (el === hovered) return;
                    var old = hovered;
                    hovered = el;
                    if (old && old.isConnected) fireMouse(old, 'mouseout', x, y, 0, el);
                    if (el) fireMouse(el, 'mouseover', x, y, 0, old);
                }
                function wheel(el, x, y, notches) {
                    if (!el) return;
                    // The event name that the game's `jquery.mousewheel.js` listens for.
                    var ev = new MouseEvent('mousewheel', { bubbles: true, cancelable: true, clientX: x, clientY: y });
                    Object.defineProperty(ev, 'wheelDelta', { value: notches * 120 });
                    Object.defineProperty(ev, 'wheelDeltaY', { value: notches * 120 });
                    el.dispatchEvent(ev);
                }

                var pressed = false;
                var pressTarget = null;
                function press(el, x, y, button) {
                    pressed = true;
                    pressTarget = el;
                    fireMouse(el, 'mousedown', x, y, button);
                    if (button !== 2) {
                        // Synthetic events do not move the focus.
                        if (isTextField(el)) {
                            el.focus();
                            reportFocus(el); // it may have had the focus, with the keyboard closed
                        } else if (document.activeElement && document.activeElement !== document.body) document.activeElement.blur();
                    }
                }
                // The browser moves a slider itself only for touches that nobody else takes.
                var slider = null, sliderValue = '';
                function slide(x) {
                    var box = slider.getBoundingClientRect(), thumb = Math.min(16, box.width / 2);
                    var part = Math.min(1, Math.max(0, (x - box.left - thumb / 2) / (box.width - thumb)));
                    var low = Number(slider.min || 0), high = Number(slider.max || 100), before = slider.value;
                    slider.value = low + part * (high - low); // rounded to the slider's step
                    if (slider.value !== before) slider.dispatchEvent(new Event('input', { bubbles: true }));
                }
                function takeSlideBack() {
                    if (slider && slider.value !== sliderValue) {
                        slider.value = sliderValue;
                        slider.dispatchEvent(new Event('input', { bubbles: true }));
                    }
                    slider = null;
                }
                function endSlide() {
                    if (slider && slider.value !== sliderValue) slider.dispatchEvent(new Event('change', { bubbles: true }));
                    slider = null;
                }
                function release(el, x, y, button, click) {
                    pressed = false;
                    if (!el || !el.isConnected) el = document.elementFromPoint(x, y) || pressTarget; // the page took it away
                    fireMouse(el, 'mouseup', x, y, button);
                    if (click && pressTarget && pressTarget.isConnected) {
                        if (button === 2) fireMouse(pressTarget, 'contextmenu', x, y, 2);
                        else {
                            // click() has no way to say that Ctrl, Shift or Alt is held.
                            if (ctrl || shift || alt) fireMouse(pressTarget, 'click', x, y); else pressTarget.click();
                            // The browser opens a list only for its own events.
                            if (pressTarget.tagName === 'SELECT' && pressTarget.showPicker) {
                                try { pressTarget.showPicker(); } catch (e) { console.warn(String(e)); }
                            }
                        }
                    }
                    pressTarget = null;
                }

                // Info boxes. The page closes one when the pointer leaves what it belongs to. Nested Tooltips, a mod, then
                // only looks once whether the pointer is still at that place, which it is for a finger that lifts or begins
                // to drag, and keeps a box that has locked. So a touch closes them itself.
                var byFinger = false; // the last pointer was a finger
                function nestedTips() {
                    var tips = window.MSU && window.MSU.NestedTooltip;
                    return tips && tips.TooltipStack && tips.Events && tips.createTooltip ? tips : null;
                }
                function closeInfo() {
                    try {
                        var tips = nestedTips(), module = window.Screens && window.Screens.TooltipScreen && window.Screens.TooltipScreen.mTooltipModule;
                        if (tips) {
                            tips.Events.cancelTimer('SHOW');
                            tips.Events.cancelTimer('HIDE');
                            tips.TooltipStack.clear();
                        } else if (module && module.mContainer) module.hideTooltip();
                    } catch (e) { console.warn('Info box: ' + e); }
                }
                function infoLocked() {
                    var tips = nestedTips();
                    return !!tips && tips.TooltipStack.isLocked();
                }
                // Called for every touch, as the scripts of mods load after the page.
                var askGame = null, tipsSeen = null;
                function guardInfo() {
                    var proto = window.TooltipModule && window.TooltipModule.prototype, tips = nestedTips();
                    if (proto && proto.notifyBackendQueryTooltipData && proto.notifyBackendQueryTooltipData !== askGame) {
                        var ask = proto.notifyBackendQueryTooltipData;
                        proto.notifyBackendQueryTooltipData = askGame = function(what, answer) {
                            var onMap = !!what && /^tile/.test(what.contentType);
                            return ask.call(this, what, typeof answer !== 'function' ? answer : function() {
                                // The game's answer may arrive after the finger has gone.
                                if (!byFinger || (onMap ? pointerOnWorld : hovered)) return answer.apply(this, arguments);
                            });
                        };
                    }
                    if (!tips || tips === tipsSeen) return;
                    tipsSeen = tips;
                    // Reforged shows the item that is worn beside this one when Shift is pressed, which a finger cannot do:
                    // then it comes once the box has been held until it locks.
                    var windows = tips.Companions, locked = windows && windows.showLocked;
                    if (locked) windows.showLocked = function(box) {
                        locked.apply(this, arguments);
                        var compare = window.Reforged && window.Reforged.ItemComparison;
                        if (!byFinger || !active || !compare || !compare.getMode || !compare.requestComparison) return;
                        try {
                            if (tips.TooltipStack.getStack()[0] === box && compare.getMode() === 'On Keypress') compare.requestComparison(box);
                        } catch (e) { console.warn('Item comparison: ' + e); }
                    };
                }

                // 4. Gamepad cursor
                window.__obsPointer = function(type, fx, fy, value) {
                    byFinger = false;
                    var x = fx * window.innerWidth, y = fy * window.innerHeight;
                    var el = document.elementFromPoint(x, y);
                    if (type === 'wheel') { wheel(el, x, y, value); return; }
                    hover(el, x, y);
                    if (type === 'move') fireMouse(el, 'mousemove', x, y, 0);
                    else if (type === 'down') press(el, x, y, value);
                    else release(el, x, y, value, el === pressTarget);
                };

                // 5. Touch: tap = click, hold = tooltip, two fingers = right click, swipe on a list = scroll.
                // `preventDefault` stops the browser from sending its own second set of mouse events.
                var timer = null, held = false, moved = false, active = false, button = 0;
                var startX = 0, startY = 0, startTime = 0, scroller = null, scrollTop = 0, lit = null;
                var touchedList = null, touchedItem = null;
                var itemDrag = false; // no info box opens for what an item is dragged over
                var inInfo = false, onLink = false; // the finger is on an info box, on a link in it
                var finger = 0, lastX = 0, lastY = 0; // another finger must not take over from the first
                var DRAGGABLE = '[draggable], .ui-control.item, .paperdoll-item, .aciSb_bar_v, .aciSb_bar_h';
                // Also everything else that the page's drag code moves, such as the men in the roster.
                function draggable(el) {
                    var jq = window.jQuery, drag = jq && jq.event.special.drag, key = drag && drag.datakey;
                    for (; el && el.nodeType === 1; el = el.parentElement) {
                        if (el.matches(DRAGGABLE) || (key && jq.data(el, key))) return el;
                    }
                    return null;
                }

                function light(el) {
                    if (lit) lit.classList.remove('obs-pressed');
                    lit = el;
                    if (lit) lit.classList.add('obs-pressed');
                }
                // Like Android's own buttons: a finger may slide on a button, and a little off it.
                function stillOn(x, y) {
                    var el = pressTarget && !scroller && !draggable(pressTarget) && buttonOf(pressTarget);
                    return !!el && el.isConnected && distance(el, x, y) <= 10 * window.__obsDp;
                }

                function end(x, y, click) {
                    clearTimeout(timer);
                    if (click) pressNow(); else cancelPress();
                    light(null);
                    if (!active) return;
                    active = false;
                    var left = moved && !stillOn(x, y);
                    if (scroller) scroller = null;
                    endSlide();
                    if (pressed) release(click ? pressTarget : document.elementFromPoint(x, y), x, y, button, click);
                    hover(null, x, y);
                    // One that was held until it locked stays until the next touch, for the links in it.
                    if (!inInfo && (!held || left || !infoLocked())) closeInfo();
                    else if (nestedTips()) nestedTips().Events.cancelTimer('HIDE');
                    itemDrag = false;
                }
                // In a list the press waits a moment, as in Android's own lists: the finger may be about to scroll,
                // and the row under it must not react to that.
                var waitingPress = null, pressTimer = null;
                function pressNow() {
                    var f = waitingPress;
                    cancelPress();
                    if (f) f();
                }
                function cancelPress() {
                    clearTimeout(pressTimer);
                    waitingPress = null;
                }
                // The page's checkboxes stop `touchend` on its way up, so it is taken on the way down and
                // acted on once the page's own handlers, such as the one that drops an item, have run.
                var finish = null;
                function finishTouch() {
                    var f = finish;
                    finish = null;
                    if (f) f();
                    freeDrag();
                }
                // jQuery takes the drag code's handlers off an item that the page removes. The code then waits for the
                // end of that touch forever, and nothing else could be dragged.
                function freeDrag() {
                    var drag = window.jQuery && window.jQuery.event.special.drag;
                    if (!drag || !drag.touched || drag.touched.isConnected) return;
                    drag.touched = false;
                    window.jQuery('.is-proxy').remove();
                }
                // A list that the browser itself scrolls, around this element.
                window.__obsScroller = function(el) {
                    for (; el && el !== document.body && el !== document.documentElement; el = el.parentElement) {
                        if (el.scrollHeight > el.clientHeight + 2 && /^(auto|scroll)$/.test(getComputedStyle(el).overflowY)) return el;
                    }
                    return null;
                };
                function fingerIn(list) {
                    return [].filter.call(list, function(t) { return t.identifier === finger; })[0];
                }

                function touchEnded(e) {
                    e.preventDefault();
                    if (e.touches.length !== 0 || !e.isTrusted) return;
                    var t = fingerIn(e.changedTouches), x = t ? t.clientX : lastX, y = t ? t.clientY : lastY;
                    var click = !!t && !held && (!moved || stillOn(x, y));
                    finish = function() { end(x, y, click); };
                    setTimeout(finishTouch, 0);
                }
                document.addEventListener('touchend', touchEnded, { passive: false, capture: true });
                // All events of a touch go to the element where it began. If the page removes that one, as when it
                // draws a list anew, they do not reach the document any more.
                function fromRemoved(e) {
                    if (this.isConnected || !e.isTrusted) return;
                    ({ touchmove: touchMoved, touchend: touchEnded, touchcancel: touchCancelled })[e.type](e);
                }

                document.addEventListener('touchstart', function(e) {
                    finishTouch();
                    e.preventDefault();
                    var t = e.touches[0], x = t.clientX, y = t.clientY;
                    if (e.touches.length === 2 && active && !moved) {
                        pressNow();
                        var el = pressTarget;
                        end(x, y, false);
                        press(el, x, y, 2);
                        release(el, x, y, 2, true);
                        return;
                    }
                    if (e.touches.length !== 1) return;
                    active = true; held = false; moved = false;
                    startX = lastX = x; startY = lastY = y; startTime = Date.now();
                    finger = t.identifier;
                    ['touchmove', 'touchend', 'touchcancel'].forEach(function(type) {
                        e.target.addEventListener(type, fromRemoved, { passive: false }); // once, however often it is added
                    });
                    button = 0;
                    var target = document.elementFromPoint(x, y);
                    if (!buttonOf(target) && !(target && getComputedStyle(target).cursor === 'pointer')) target = buttonNear(x, y, 10) || target;
                    pressTarget = target;
                    byFinger = true;
                    guardInfo();
                    itemDrag = false;
                    // A press on an info box closes it, and one on a link in it would before the link's own box opens.
                    inInfo = !!target && !!target.closest('.msu-nested-tooltip');
                    onLink = inInfo && !!target.closest('.msu-nested-tooltip-source');
                    if (!inInfo) closeInfo();
                    waitingPress = function() {
                        hover(target, x, y);
                        fireMouse(target, 'mousemove', x, y, 0);
                        if (onLink) return;
                        press(target, x, y, button);
                        if (target && target.tagName === 'INPUT' && target.type === 'range' && !target.disabled) {
                            slider = target;
                            sliderValue = target.value;
                            slide(x);
                        }
                        light(buttonOf(target));
                        if (lit) window.OpenBrosNative.feedback(false);
                    };
                    // Found now, because the page may draw the list anew under the finger. It is one of the game's lists or
                    // one that the browser scrolls.
                    touchedItem = draggable(target);
                    touchedList = target && !target.closest('.aciSb_bar_v, .aciSb_bar_h') &&
                        (target.closest('.aciScrollBar') || window.__obsScroller(target));
                    if (touchedItem && touchedList && touchedItem.contains(touchedList)) touchedItem = null; // a window that can be moved
                    if (touchedList && !touchedItem) {
                        pressTimer = setTimeout(pressNow, 100);
                    } else pressNow();
                    timer = setTimeout(function() {
                        held = true;
                        if (lit) window.OpenBrosNative.feedback(true);
                        light(null); // letting go now only closes the tooltip
                    }, window.__obsHoverMs);
                }, { passive: false });

                // On the way down, before the game's own drag code: that picks an item up at the first pixel. Here it
                // only sees a finger that really moves, and none that scrolls. In a list a swipe up or down that
                // starts on an item scrolls too; the item is picked up sideways, or after holding it a moment.
                function touchMoved(e) {
                    e.preventDefault();
                    if (!active || e.touches.length !== 1 || !e.isTrusted) return;
                    var t = fingerIn(e.touches);
                    if (!t) { e.stopImmediatePropagation(); return; }
                    var x = lastX = t.clientX, y = lastY = t.clientY;
                    if (!moved && Math.hypot(x - startX, y - startY) > 8 * window.__obsDp) {
                        moved = true;
                        if (!stillOn(x, y)) {
                            clearTimeout(timer);
                            closeInfo();
                            inInfo = onLink = false;
                        }
                        var list = touchedList;
                        if (list &&
                            Math.abs(y - startY) > Math.abs(x - startX)) {
                            var content = list.classList.contains('aciScrollBar') ? list.querySelector('.aciSb_cnt') : list, item = touchedItem;
                            if (content && (!item || (Date.now() - startTime < 250 &&
                                content.scrollHeight > content.clientHeight + 2))) {
                                scroller = { list: list, content: content,
                                    scale: content.getBoundingClientRect().height / content.offsetHeight || 1 };
                                scrollTop = content.scrollTop;
                                cancelPress();
                                takeSlideBack();
                                clearTimeout(timer);
                                if (pressed) release(pressTarget, x, y, button, false);
                                hover(null, x, y);
                                light(null);
                            }
                        }
                        if (!scroller) pressNow();
                        if (!scroller && touchedItem && !touchedItem.matches('.aciSb_bar_v, .aciSb_bar_h')) {
                            itemDrag = true;
                            hover(null, x, y);
                            closeInfo();
                        }
                    }
                    if (scroller) {
                        e.stopImmediatePropagation();
                        var top = Math.max(0, scrollTop + (startY - y) / scroller.scale);
                        if (scroller.list === scroller.content) scroller.list.scrollTop = top;
                        else window.jQuery(scroller.list).trigger('scroll', { top: top });
                        return;
                    }
                    if (!moved) e.stopImmediatePropagation();
                    if (waitingPress) return;
                    if (slider) { if (moved) slide(x); return; }
                    // On a button the finger keeps it, also where it only touched the edge.
                    var on = !moved || stillOn(x, y), el = on ? pressTarget : document.elementFromPoint(x, y);
                    light(on && !held && pressTarget ? buttonOf(pressTarget) : null);
                    if (!itemDrag) hover(el, x, y);
                    if (!onLink) fireMouse(el || pressTarget, 'mousemove', x, y, button);
                }
                document.addEventListener('touchmove', touchMoved, { passive: false, capture: true });

                // Android takes a touch away for a gesture, a call or a touch elsewhere. The game's drag code
                // knows only `touchend`: without one the item stays in the air and nothing can be dragged again.
                function touchCancelled(e) {
                    if (!e.isTrusted) return;
                    takeSlideBack();
                    end(startX, startY, false);
                    var t = e.changedTouches[0], x = startX, y = startY;
                    function send(type) {
                        var at = new Touch({ identifier: t.identifier, target: t.target,
                            clientX: x, clientY: y, pageX: x, pageY: y });
                        var on = type === 'touchend' ? [] : [at];
                        t.target.dispatchEvent(new TouchEvent(type, { bubbles: true, cancelable: true,
                            touches: on, targetTouches: on, changedTouches: [at] }));
                    }
                    if (!t) return;
                    send('touchmove'); // back to where it came from
                    setTimeout(function() { send('touchend'); freeDrag(); }, 50); // the page looks for drop targets every 20 ms
                }
                document.addEventListener('touchcancel', touchCancelled);

                // The game and the port own visibility, selection, event handling and tooltips.
                // Keep the controls in their original containers and only change presentation.
                function combatButtons() {
                    var root = document.documentElement, pref = 'openbros.combat.buttons.v1', pct = 150;
                    try {
                        var saved = Number(localStorage.getItem(pref));
                        if (saved >= 100 && saved <= 200 && saved % 5 === 0) pct = saved;
                    } catch (e) {}
                    var css = document.createElement('style'), pending = false, panel = null;
                    css.id = 'ob-combat-layout';
                    document.head.appendChild(css);
                    var bar = '.tactical-screen .turnsequencebar-module ', skills = bar + '.skills-container';
                    var top = '.tactical-screen .topbar-container>', watched = null;

                    function plan() {
                        if (!pending) { pending = true; requestAnimationFrame(layout); }
                    }

                    function layout() {
                        pending = false;
                        watched = document.querySelector(skills);
                        var count = watched ? watched.querySelectorAll(':scope > .l-skill').length : 0;
                        if (pct === 100 && count <= 30) {
                            if (css.textContent) css.textContent = '';
                            return;
                        }
                        var base = getComputedStyle(root), rem = parseFloat(base.fontSize) || 10;
                        var W = innerWidth / rem, H = innerHeight / rem, D = +base.getPropertyValue('--obs-large') || 0;
                        var parentScale = 1 + .1 * D, delta = (pct - 100) / 100;
                        var skillBase = 1.15 + .25 * D, scale = skillBase * (1 + delta);
                        // Reserve the right end of the turn bar for Wait and End Turn.
                        // All distances are in rem, before the turn bar's own transform.
                        var budget = Math.max(1, (W / 2 - 1.3) / parentScale - 37.2);
                        var turns = Math.min((1 + .3 * D) * (1 + 1.2 * delta), budget / 13.65);
                        var topBase = 1 + .25 * D, upper = Math.min(topBase * (1 + .8 * delta), Math.max(topBase, (W / 2 - 20) / 35));
                        var speed = (1 + .12 * D) * (1 + .6 * delta);
                        // Limit the icon grid to the space before the turn buttons and below the speed controls.
                        var room = 45.6, maxH = Math.max(12, (H - 20 - 2.6 + 2 * D) / parentScale - 8.3);
                        // Prefer the widest row among layouts that allow the same icon size.
                        var cols = 1, best = 0, h = 4.78, w = 4.25;
                        for (var c = 1; c <= Math.max(6, Math.min(10, count)); ++c) {
                            var k = Math.min(scale, room / (w * c), maxH / (h * Math.max(1, Math.ceil(count / c))));
                            if (k >= best) { cols = c; best = k; }
                        }

                        var rule = skills + '{transform:scale(' + best + ') translateX(-10.9rem)!important;transform-origin:0 100%!important}';
                        for (var i = 0; i < cols; ++i) {
                            rule += skills + '>.l-skill:nth-child(' + cols + 'n+' + (i + 1) + '){left:' + (11 + w * i).toFixed(2) + 'rem!important;bottom:0!important}';
                        }
                        for (var j = 1; j * cols < count; ++j) {
                            rule += skills + '>.l-skill:nth-child(n+' + (j * cols + 1) + '){bottom:' + (j * h).toFixed(2) + 'rem!important}';
                        }
                        var controls = bar + '.top-container .buttons-container';
                        rule += controls + '{transform:scale(' + turns + ')!important;transform-origin:0 100%!important;width:13.65rem!important;right:auto!important;left:46.2rem!important}' +
                            controls + '>.l-button-container{margin-left:.34rem!important}' +
                            controls + ' .l-button-container.is-wait-all{left:0!important;top:auto!important;bottom:4.9rem!important}' +
                            top + '.right-module-container{transform:scale(' + upper + ')!important;transform-origin:100% 0!important}' +
                            '.tactical-speed-controls-container{transform:translateY(' + (D * .8) + 'rem) scale(' + speed + ')!important;transform-origin:50% 0!important}' +
                            skills + ' .skill:before{content:"";position:absolute;left:-.19rem;right:-.19rem;top:-.42rem;bottom:-.42rem;pointer-events:auto}';
                        if (css.textContent !== rule) css.textContent = rule;
                    }

                    function show() {
                        if (panel && panel.isConnected) return;
                        panel = document.createElement('div');
                        panel.id = 'ob-combat-size';
                        panel.setAttribute('role', 'dialog');
                        panel.setAttribute('aria-label', 'Combat button size');
                        panel.innerHTML = '<style>' +
                            '#ob-combat-size{display:flex;align-items:center;justify-content:center;position:fixed;inset:0;z-index:2147483600;background:rgba(0,0,0,.56);pointer-events:auto}' +
                            '#ob-combat-size *{box-sizing:border-box;float:none;position:static;line-height:1.2;letter-spacing:normal;text-shadow:none;font:500 3rem/1.2 sans-serif;text-transform:none;color:#f7ead1;margin:0;padding:0;user-select:none}' +
                            '#ob-combat-size section{width:82rem;max-width:94vw;padding:4rem;background:#281e17;border:.3rem solid #b48b50;box-shadow:0 1rem 5rem #000;border-radius:1.6rem}' +
                            '#ob-combat-size header,#ob-combat-size footer,#ob-combat-size article{display:flex;align-items:center;justify-content:space-between;gap:2rem}' +
                            '#ob-combat-size header,#ob-combat-size output{color:#ffdc91;font-size:3.8rem;font-weight:bold}' +
                            '#ob-combat-size article{margin:3.5rem 0 2rem}' +
                            '#ob-combat-size button{height:9rem;min-width:9rem;border:.21rem solid #96784b;background:#493624;border-radius:1rem;cursor:pointer;text-align:center;pointer-events:auto}' +
                            '#ob-combat-size article button{font-size:5rem}' +
                            '#ob-combat-size footer button{flex:1;font-weight:600}' +
                            '#ob-combat-size footer button:last-child{background:#e4b359;color:#20160c;border-color:#ffe0a5}' +
                            '#ob-combat-size input{min-width:0;width:100%;height:9rem!important;appearance:none;-webkit-appearance:none;background:transparent;cursor:pointer;pointer-events:auto}' +
                            '#ob-combat-size input::-webkit-slider-runnable-track{height:1.4rem;border-radius:1rem;background:#987744}' +
                            '#ob-combat-size input::-webkit-slider-thumb{-webkit-appearance:none;margin-top:-2.5rem;width:6.4rem;height:6.4rem;border-radius:50%;background:#ffdf96;border:.4rem solid #684a27}' +
                            '#ob-combat-size p{font-size:2.45rem;text-align:left;color:#dacbb3;margin:0 0 3.5rem}' +
                            '</style><section><header>Combat button size<output></output></header>' +
                            '<article><button aria-label="Smaller">&#8722;</button><input aria-label="Combat button size" type="range" min="100" max="200" step="5"><button aria-label="Larger">+</button></article>' +
                            '<p>Long skill lists shrink to fit. Turn controls scale separately.</p>' +
                            '<footer><button>Original</button><button>150%</button><button>Done</button></footer></section>';
                        var range = panel.querySelector('input'), out = panel.querySelector('output'), keys = panel.querySelectorAll('button');
                        function set(v) {
                            pct = Math.max(100, Math.min(200, Math.round(v / 5) * 5)); range.value = pct;
                            out.textContent = pct + '%'; plan();
                            try { localStorage.setItem(pref, String(pct)); } catch (e) {}
                        }
                        function close() {
                            if (panel) { panel.remove(); panel = null; }
                            window.removeEventListener('keydown', esc, true);
                        }
                        function esc(e) {
                            if (e.key === 'Escape' || e.keyCode === 27) { e.stopImmediatePropagation(); e.preventDefault(); close(); }
                        }
                        range.oninput = function() { set(+range.value); };
                        keys[0].onclick = function() { set(pct - 5); };
                        keys[1].onclick = function() { set(pct + 5); };
                        keys[2].onclick = function() { set(100); };
                        keys[3].onclick = function() { set(150); };
                        keys[4].onclick = close;
                        panel.onclick = function(e) { e.stopPropagation(); if (e.target === panel) close(); };
                        window.addEventListener('keydown', esc, true);
                        range.value = pct; out.textContent = pct + '%'; document.body.appendChild(panel);
                    }

                    document.addEventListener('DOMContentLoaded', function() {
                        new MutationObserver(function(batch) {
                            if (pending) return;
                            if (!watched || !watched.isConnected) {
                                if (watched || document.querySelector(skills)) plan();
                                return;
                            }
                            for (var i = 0; i < batch.length; i++)
                                if (batch[i].target === watched) { plan(); break; }
                        }).observe(document.body, { subtree: true, childList: true });
                        new MutationObserver(plan).observe(root, { attributes: true, attributeFilter: ['style'] });
                        window.addEventListener('resize', plan);
                        plan();
                    });
                    return show;
                }
                var showCombatButtons = combatButtons();
            })();
        """
    }
}
