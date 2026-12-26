package org.openbros.android.launcher

import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** A first look at BattleBrothers.exe, before gigabytes are copied. The translator checks the program thoroughly. */
object GameProgram {
    const val STEAM_COPY = "This is the Steam copy of the game. Steam locks its program file with copy protection, and " +
        "OpenBros has to read that file to make the Android version. OpenBros does not remove copy protection, so it " +
        "needs the GOG version, which has none. Nothing was copied."

    /** Enough for the list of sections of any normal program. */
    private const val HEADER_BYTES = 4096

    /** True if Steam's copy protection wraps the program: it adds a section named ".bind". */
    fun isSteamLocked(program: InputStream): Boolean {
        val bytes = ByteArray(HEADER_BYTES)
        var size = 0
        while (size < bytes.size) {
            val n = program.read(bytes, size, bytes.size - size)
            if (n < 0) break
            size += n
        }
        val header = ByteBuffer.wrap(bytes, 0, size).order(ByteOrder.LITTLE_ENDIAN)
        if (size < 0x40) return false
        val pe = header.getInt(0x3C)
        if (pe < 0 || pe > size - 24 || header.getInt(pe) != 0x4550) return false
        val sections = header.getShort(pe + 6).toInt() and 0xFFFF
        val first = pe + 24 + (header.getShort(pe + 20).toInt() and 0xFFFF)
        return (0 until sections).map { first + 40 * it }.takeWhile { it + 8 <= size }
            .any { String(bytes, it, 8, Charsets.US_ASCII).trimEnd('\u0000') == ".bind" }
    }
}
