package org.openbros.android

import android.view.Surface

/**
 * Bidirectional JNI bridge to `libopenbros_jni.so` (`engine/src/platform/android_jni.cpp`).
 *
 * Gracefully reports `loaded = false` on pure JVM unit tests or environments where the native
 * ARM64 library is not loaded yet so Kotlin launcher/save/UI code remains fully testable.
 */
object OpenBrosNative {
    interface NativeCallback {
        fun onLoadUrl(url: String)
        fun onTriggerEvent(name: String, argsJson: String)
        fun onResolveCall(callId: Int, resultJson: String)
        fun onHapticPulse(durationMs: Int, amplitude: Int)
        fun onGameStopped(reason: String)

        /** Something the player should hear about, on any thread: see [NOTICE_SAVE_FAILED] and the others. */
        fun onNotice(kind: Int, detail: String)
    }

    /** As `obs::recomp::Notice`. The detail is the name of the save. */
    const val NOTICE_SAVE_FAILED = 1
    const val NOTICE_UNKNOWN_GAME = 2
    const val NOTICE_OLD_TRANSLATION = 3

    @Volatile
    var loaded: Boolean = false
        private set

    @Volatile
    var callback: NativeCallback? = null

    init {
        loaded = runCatching {
            System.loadLibrary("openbros_jni")
            true
        }.getOrDefault(false)
    }

    // --- Upcalls from C++ (`android_jni.cpp`) -> Kotlin (`RecompGameActivity`) ---

    @JvmStatic
    fun dispatchLoadUrl(url: String) {
        callback?.onLoadUrl(url)
    }

    @JvmStatic
    fun dispatchTriggerEvent(name: String, argsJson: String) {
        callback?.onTriggerEvent(name, argsJson)
    }

    @JvmStatic
    fun dispatchResolveCall(callId: Int, resultJson: String) {
        callback?.onResolveCall(callId, resultJson)
    }

    @JvmStatic
    fun dispatchHapticPulse(durationMs: Int, amplitude: Int) {
        callback?.onHapticPulse(durationMs, amplitude)
    }

    @JvmStatic
    fun dispatchGameStopped(reason: String) {
        callback?.onGameStopped(reason)
    }

    @JvmStatic
    fun dispatchNotice(kind: Int, detail: String) {
        callback?.onNotice(kind, detail)
    }

    // --- Downcalls from Kotlin -> C++ (`libopenbros_jni.so`) ---

    /** Starts a session and returns its number, or 0. */
    @JvmStatic
    external fun nativeStartSession(
        surface: Surface,
        width: Int,
        height: Int,
        fpsCap: Int,
        installDir: String,
        userDocsDir: String,
        recompCacheDir: String,
        pictureCacheDir: String,
        backupSaves: Boolean
    ): Int

    /** Ends that session and waits for it. Can take seconds: do not call on the main thread. */
    @JvmStatic
    external fun nativeStopSession(session: Int)

    @JvmStatic
    external fun nativeSurfaceChanged(surface: Surface, width: Int, height: Int)

    @JvmStatic
    external fun nativeSurfaceDestroyed(surface: Surface?)

    @JvmStatic
    external fun nativeSetViewHeight(pixels: Int)

    @JvmStatic
    external fun nativeLogicalWidth(width: Int, height: Int): Int

    @JvmStatic
    external fun nativeReadCouiAsset(virtualPath: String): ByteArray?

    @JvmStatic
    external fun nativeOnCoherentCall(callId: Int, name: String, argsJson: String)

    @JvmStatic
    external fun nativeSetAudioPaused(paused: Boolean)

    @JvmStatic
    external fun nativeUpdateRuntimeSettings(
        fpsCap: Int,
        hoverHoldMs: Int,
        masterVolume: Float,
        touchSlopPx: Int
    )

    @JvmStatic
    external fun nativeOnTouchEvent(
        action: Int,
        pointerId: Int,
        physX: Float,
        physY: Float,
        timeMs: Long
    )

    @JvmStatic
    external fun nativeOnKeyEvent(win32Vk: Int, down: Boolean)

    @JvmStatic
    external fun nativeOnCharEvent(codepoint: Int)

    @JvmStatic
    external fun nativeOnMouseMove(physX: Float, physY: Float)

    @JvmStatic
    external fun nativeOnPointerOverPage(physX: Float, physY: Float)

    @JvmStatic
    external fun nativeOnMouseButton(button: Int, down: Boolean, physX: Float, physY: Float)

    @JvmStatic
    external fun nativeOnMouseWheel(delta: Int, physX: Float, physY: Float)

    /**
     * The controller's sticks (-1 to 1, y down) for one frame of the screen, on the map. Returns where its
     * cursor is, in millionths of the picture: x in the upper half, y in the lower.
     */
    @JvmStatic
    external fun nativePadFrame(leftX: Float, leftY: Float, rightX: Float, rightY: Float, seconds: Float, battle: Boolean): Long

    @JvmStatic
    external fun nativePadStep(dx: Int, dy: Int)

    @JvmStatic
    external fun nativePadCenter()

    @JvmStatic
    external fun nativePadClick(button: Int)

    @JvmStatic
    external fun nativePadLeave()

    @JvmStatic
    external fun nativeSetHiddenMods(hiddenPaths: Array<String>)

    @JvmStatic
    external fun nativeSetThermalStatus(status: Int)

    @JvmStatic
    external fun nativeScanModControls(installDir: String): String

    @JvmStatic
    external fun nativeGetSmapsSummary(): String
}
