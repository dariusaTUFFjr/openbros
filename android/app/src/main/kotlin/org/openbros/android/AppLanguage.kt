package org.openbros.android

import android.content.Context
import android.content.res.Configuration
import android.os.LocaleList
import java.io.File
import java.util.Locale

/**
 * Per-app language selection without AppCompat (ported from OpenWSE2 `AppLanguage.kt`).
 *
 * Mirrors the selected BCP-47 tag to `filesDir/app_language.txt` so the `:recomp` process
 * (`RecompGameActivity`, `GameKeepAliveService`) observes changes immediately.
 */
object AppLanguage {
    private const val PREFS_NAME = "openbros_app_language"
    private const val KEY_TAG = "language_tag"
    private const val MIRROR_FILE = "app_language.txt"

    data class Option(
        val tag: String,
        val nativeLabel: String?
    )

    val OPTIONS: List<Option> = listOf(
        Option("", null),
        Option("en", "English"),
        Option("ru", "Русский"),
        Option("zh-CN", "简体中文"),
        Option("es", "Español"),
        Option("pt-BR", "Português (Brasil)"),
        Option("pt", "Português"),
        Option("de", "Deutsch"),
        Option("ja", "日本語"),
        Option("ar", "العربية")
    )

    private val SUPPORTED_TAGS: Set<String> = OPTIONS.map { it.tag }.toSet()

    private class Cached(val tag: String, val context: Context)
    @Volatile private var cached: Cached? = null

    private fun remember(context: Context, tag: String): Cached {
        val app = context.applicationContext ?: context
        val c = Cached(tag, localized(app, tag))
        cached = c
        return c
    }

    private fun localized(context: Context, tag: String): Context {
        if (tag.isEmpty()) return context
        val config = Configuration(context.resources.configuration)
        config.setLocales(LocaleList(Locale.forLanguageTag(tag)))
        return context.createConfigurationContext(config)
    }

    fun getTag(context: Context): String {
        val fromFile = runCatching {
            val file = File(context.filesDir, MIRROR_FILE)
            if (file.isFile) file.readText(Charsets.UTF_8).trim() else null
        }.getOrNull()
        val raw = fromFile ?: runCatching {
            context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .getString(KEY_TAG, "")
                .orEmpty()
                .trim()
        }.getOrDefault("")
        return if (raw in SUPPORTED_TAGS) raw else ""
    }

    fun setTag(context: Context, tag: String) {
        val normalized = if (tag in SUPPORTED_TAGS) tag else ""
        runCatching {
            context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .edit()
                .putString(KEY_TAG, normalized)
                .commit()
        }
        runCatching {
            val file = File(context.filesDir, MIRROR_FILE)
            file.parentFile?.mkdirs()
            file.writeText(normalized, Charsets.UTF_8)
        }
        remember(context, normalized)
    }

    fun wrap(context: Context): Context {
        val tag = getTag(context)
        if (cached?.tag != tag) remember(context, tag)
        return localized(context, tag)
    }

    fun currentLocale(context: Context): Locale {
        val tag = (cached ?: remember(context, getTag(context))).tag
        if (tag.isNotEmpty()) return Locale.forLanguageTag(tag)
        val locales = context.resources.configuration.locales
        return if (!locales.isEmpty) locales[0] else Locale.getDefault()
    }

    fun optionLabel(option: Option): String = option.nativeLabel ?: "System default"
}
