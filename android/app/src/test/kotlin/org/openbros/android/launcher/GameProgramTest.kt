package org.openbros.android.launcher

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

class GameProgramTest {
    private fun program(vararg sections: String, size: Int = 8192): ByteArray {
        val b = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN)
        b.putInt(0x3C, 0x100).putInt(0x100, 0x4550)
        b.putShort(0x106, sections.size.toShort()).putShort(0x114, 0xE0.toShort())
        sections.forEachIndexed { i, name -> name.toByteArray().forEachIndexed { k, c -> b.put(0x1F8 + 40 * i + k, c) } }
        return b.array()
    }

    private fun locked(bytes: ByteArray) = GameProgram.isSteamLocked(bytes.inputStream())

    @Test
    fun `the Steam copy is told from the GOG copy`() {
        assertTrue(locked(program(".text", ".rdata", ".data", ".rsrc", ".reloc", ".bind")))
        assertFalse(locked(program(".text", ".rdata", ".data", ".rsrc", ".reloc")))
        assertFalse(locked(program(".text", ".bindata")))
    }

    @Test
    fun `a damaged or foreign file is left to the later checks`() {
        assertFalse(locked(ByteArray(0)))
        assertFalse(locked(ByteArray(5000)))
        assertFalse(locked(program(".text", ".bind").copyOf(0x1F8)))
        assertFalse(locked(program(".bind").also { ByteBuffer.wrap(it).order(ByteOrder.LITTLE_ENDIAN).putInt(0x3C, -5) }))
    }
}
