package org.openbros.recomp

import android.annotation.SuppressLint
import android.graphics.Color
import android.net.Uri
import android.webkit.JavascriptInterface
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import java.io.ByteArrayInputStream
import java.util.Locale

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
) {
    @Volatile
    var rightClickToggleActive: Boolean = false

    @SuppressLint("SetJavaScriptEnabled")
    fun attach() {
        webView.setBackgroundColor(Color.TRANSPARENT)
        webView.setLayerType(WebView.LAYER_TYPE_HARDWARE, null)

        val settings = webView.settings
        settings.javaScriptEnabled = true
        settings.domStorageEnabled = true
        settings.allowFileAccess = false
        settings.allowContentAccess = false
        settings.mediaPlaybackRequiresUserGesture = false
        settings.cacheMode = WebSettings.LOAD_NO_CACHE
        settings.useWideViewPort = true
        settings.loadWithOverviewMode = true
        settings.setSupportZoom(false)
        settings.builtInZoomControls = false
        settings.displayZoomControls = false

        webView.addJavascriptInterface(JsBridge(), "OpenBrosNative")
        webView.webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(
                view: WebView,
                request: WebResourceRequest,
            ): WebResourceResponse? {
                val uri = request.url ?: return null
                val virtualPath = extractCouiVirtualPath(uri) ?: return null
                val bytes = assetLoader(virtualPath) ?: return WebResourceResponse(
                    "text/plain",
                    "UTF-8",
                    404,
                    "Not Found",
                    mapOf("Access-Control-Allow-Origin" to "*"),
                    ByteArrayInputStream(ByteArray(0)),
                )
                return WebResourceResponse(
                    guessMimeType(virtualPath),
                    if (isTextMime(virtualPath)) "UTF-8" else null,
                    200,
                    "OK",
                    mapOf(
                        "Access-Control-Allow-Origin" to "*",
                        "Cache-Control" to "no-store",
                    ),
                    ByteArrayInputStream(bytes),
                )
            }

            override fun onPageFinished(view: WebView, url: String) {
                super.onPageFinished(view, url)
                view.evaluateJavascript(COHERENT_AND_TOUCH_BRIDGE_JS, null)
            }
        }
    }

    /** Loads a `coui://...` URL via our secure local virtual origin so Chromium CORS & WebFonts work cleanly. */
    fun loadCouiUrl(couiUrl: String) {
        val cleaned = couiUrl.removePrefix("coui://").trimStart('/')
        webView.post {
            webView.loadUrl("https://$VIRTUAL_HOST/$cleaned")
        }
    }

    /** Dispatches a C++ -> JS Coherent GT event (`callFromSQ`, `callFromSQNoArgs`, `preloadImage`, `setUIScale`). */
    fun triggerEvent(eventName: String, argsJsonArray: String) {
        val safeName = escapeJsString(eventName)
        val js = "window.__obsTrigger && window.__obsTrigger($safeName, $argsJsonArray);"
        webView.post {
            webView.evaluateJavascript(js, null)
        }
    }

    /** Resolves a pending `engine.call("callSQ", ...)` Promise back inside `ui/screens.js`. */
    fun resolveEngineCall(callId: Int, resultJson: String) {
        val js = "window.__obsResolve && window.__obsResolve($callId, $resultJson);"
        webView.post {
            webView.evaluateJavascript(js, null)
        }
    }

    /** Applies Battle Brothers' built-in CSS zoom UI scaling (`ui/screens.js: setUIScale`). */
    fun setUiScale(scale: Float) {
        val clamped = scale.coerceIn(0.75f, 2.0f)
        triggerEvent("setUIScale", "[${String.format(Locale.US, "%.3f", clamped)}]")
    }

    /** Updates whether single-tap synthesizes right-click (for fast equip / loot / move). */
    fun setRightClickMode(enabled: Boolean) {
        rightClickToggleActive = enabled
        webView.post {
            webView.evaluateJavascript("window.__obsRightClickMode = ${if (enabled) "true" else "false"};", null)
        }
    }

    /** Synchronously queries whether a screen coordinate hits an interactive UI element vs empty canvas. */
    fun hitTestUi(xPx: Float, yPx: Float, onResult: (hitsUi: Boolean) -> Unit) {
        val js = "window.__obsHitTest ? window.__obsHitTest(${xPx}, ${yPx}) : false;"
        webView.post {
            webView.evaluateJavascript(js) { raw ->
                onResult(raw == "true")
            }
        }
    }

    private inner class JsBridge {
        @JavascriptInterface
        fun call(callId: Int, name: String, argsJson: String) {
            onEngineCall(callId, name, argsJson)
        }
    }

    companion object {
        const val VIRTUAL_HOST = "coui.openbros.local"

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
                    '\r' -> sb.append("\\r")
                    else -> sb.append(ch)
                }
            }
            sb.append('"')
            return sb.toString()
        }

        // Injected into `ui/main.html` to attach `window.engine` to `OpenBrosNative` and bridge
        // mobile touch gestures to Battle Brothers' jQuery 2.1.4 + jquery.event.drag + aciScrollBar.
        private const val COHERENT_AND_TOUCH_BRIDGE_JS = """
            (function() {
                if (window.__obsBridgeInstalled) return;
                window.__obsBridgeInstalled = true;
                window.__obsRightClickMode = false;
                var nextCallId = 1;
                var pendingCalls = {};

                // 1. Attach Coherent GT `window.engine` calls directly to Android JNI.
                if (window.engine) {
                    window.engine.isAttached = true;
                    window.engine.IsAttached = true;
                    window.engine.call = function(name) {
                        var args = Array.prototype.slice.call(arguments, 1);
                        var id = nextCallId++;
                        var promise = new Promise(function(resolve) {
                            pendingCalls[id] = resolve;
                        });
                        if (window.OpenBrosNative) {
                            window.OpenBrosNative.call(id, String(name), JSON.stringify(args));
                        }
                        return promise;
                    };
                }
                window.__obsResolve = function(id, value) {
                    var fn = pendingCalls[id];
                    if (fn) {
                        delete pendingCalls[id];
                        fn(value);
                    }
                };
                window.__obsTrigger = function(name, args) {
                    if (!window.engine || !window.engine.trigger) return;
                    var list = Array.isArray(args) ? [name].concat(args) : [name];
                    window.engine.trigger.apply(window.engine, list);
                };

                // 2. DOM hit-test: returns true when (x, y) lies on a visible, non-root UI element.
                window.__obsHitTest = function(x, y) {
                    var el = document.elementFromPoint(x, y);
                    if (!el || el === document.body || el === document.documentElement) return false;
                    var style = window.getComputedStyle(el);
                    if (style.pointerEvents === 'none' || style.visibility === 'hidden' || style.opacity === '0') {
                        return false;
                    }
                    return !el.classList.contains('root-screen');
                };

                // 3. Touch -> Mouse / Drag / Long-Press Tooltip / 2-Finger Right-Click / aciScrollBar Wheel
                function fireMouse(target, type, x, y, button) {
                    if (!target) return;
                    var ev = new MouseEvent(type, {
                        bubbles: true, cancelable: true, view: window,
                        clientX: x, clientY: y, screenX: x, screenY: y,
                        button: button || 0, buttons: type === 'mouseup' ? 0 : (button === 2 ? 2 : 1)
                    });
                    target.dispatchEvent(ev);
                }

                var longPressTimer = null;
                var longPressFired = false;
                var startX = 0, startY = 0, lastY = 0;
                var activeTarget = null;
                var isDragging = false;

                document.addEventListener('touchstart', function(e) {
                    if (e.touches.length === 2) {
                        // 2-finger tap = instant right-click (equip/loot/sell/move).
                        clearTimeout(longPressTimer);
                        var t = e.touches[0];
                        var el = document.elementFromPoint(t.clientX, t.clientY);
                        fireMouse(el, 'mousedown', t.clientX, t.clientY, 2);
                        fireMouse(el, 'mouseup', t.clientX, t.clientY, 2);
                        fireMouse(el, 'contextmenu', t.clientX, t.clientY, 2);
                        return;
                    }
                    if (e.touches.length !== 1) return;
                    var t = e.touches[0];
                    startX = t.clientX; startY = t.clientY; lastY = t.clientY;
                    longPressFired = false;
                    isDragging = false;
                    activeTarget = document.elementFromPoint(t.clientX, t.clientY);
                    var btn = window.__obsRightClickMode ? 2 : 0;
                    fireMouse(activeTarget, 'mouseover', t.clientX, t.clientY, 0);
                    fireMouse(activeTarget, 'mousemove', t.clientX, t.clientY, 0);

                    // 250ms long-press triggers hover tooltip without clicking.
                    clearTimeout(longPressTimer);
                    longPressTimer = setTimeout(function() {
                        if (!isDragging && activeTarget) {
                            longPressFired = true;
                            fireMouse(activeTarget, 'mouseenter', startX, startY, 0);
                            fireMouse(activeTarget, 'mousemove', startX, startY, 0);
                        }
                    }, 250);

                    fireMouse(activeTarget, 'mousedown', t.clientX, t.clientY, btn);
                }, { passive: true });

                document.addEventListener('touchmove', function(e) {
                    if (e.touches.length !== 1 || !activeTarget) return;
                    var t = e.touches[0];
                    var dx = t.clientX - startX;
                    var dy = t.clientY - startY;
                    if (Math.hypot(dx, dy) > 8) {
                        clearTimeout(longPressTimer);
                        isDragging = true;
                    }
                    var stepY = lastY - t.clientY;
                    lastY = t.clientY;
                    // Feed aciScrollBar containers with synthetic wheel events on vertical swipe.
                    if (isDragging && Math.abs(stepY) > 1 && activeTarget.closest('.aciScrollBar, .scroll-container, .list-container')) {
                        activeTarget.dispatchEvent(new WheelEvent('wheel', {
                            bubbles: true, cancelable: true, deltaY: stepY * 2.5,
                            clientX: t.clientX, clientY: t.clientY
                        }));
                    }
                    fireMouse(activeTarget, 'mousemove', t.clientX, t.clientY, window.__obsRightClickMode ? 2 : 0);
                }, { passive: true });

                document.addEventListener('touchend', function(e) {
                    clearTimeout(longPressTimer);
                    if (!activeTarget) return;
                    var t = e.changedTouches[0];
                    var btn = window.__obsRightClickMode ? 2 : 0;
                    fireMouse(activeTarget, 'mouseup', t.clientX, t.clientY, btn);
                    if (!longPressFired && !isDragging) {
                        if (btn === 2) {
                            fireMouse(activeTarget, 'contextmenu', t.clientX, t.clientY, 2);
                        } else {
                            fireMouse(activeTarget, 'click', t.clientX, t.clientY, 0);
                        }
                    }
                    activeTarget = null;
                }, { passive: true });
            })();
        """
    }
}
