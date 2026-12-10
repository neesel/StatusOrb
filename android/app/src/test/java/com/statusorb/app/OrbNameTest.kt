package com.statusorb.app

import org.junit.Assert.assertFalse
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.assertNull
import org.junit.Test

class OrbNameTest {
    @Test
    fun parsesVisualizerFacesAndRejectsUnknownNames() {
        assertEquals(OrbFace.ORBIT, OrbFace.fromWireName("orbit"))
        assertNull(OrbFace.fromWireName("waves"))
        assertEquals(OrbFace.RADIAL, OrbFace.fromWireName("radial"))
        assertNull(OrbFace.fromWireName("unknown"))
    }

    @Test
    fun cyclesFacesAndSkipsDisabledPomodoro() {
        val order = listOf(OrbFace.COLOR, OrbFace.CLOCK, OrbFace.POMO, OrbFace.MUSIC, OrbFace.ORBIT, OrbFace.RADIAL)
        order.forEachIndexed { index, face ->
            assertEquals(order[(index + 1) % order.size], OrbFace.adjacent(face, 1, true))
            assertEquals(order[(index + order.size - 1) % order.size], OrbFace.adjacent(face, -1, true))
        }
        assertEquals(OrbFace.MUSIC, OrbFace.adjacent(OrbFace.CLOCK, 1, false))
        assertEquals(OrbFace.CLOCK, OrbFace.adjacent(OrbFace.MUSIC, -1, false))
        assertEquals(OrbFace.MUSIC, OrbFace.adjacent(OrbFace.POMO, 1, false))
        assertEquals(OrbFace.CLOCK, OrbFace.adjacent(OrbFace.POMO, -1, false))
    }

    @Test
    fun acceptsEmptyAndNamesWithinByteLimit() {
        assertTrue(Protocol.validName(""))
        assertTrue(Protocol.validName("12345678901234567"))
        assertTrue(Protocol.validName("éééééééé"))
    }

    @Test
    fun rejectsOversizeAndUnsupportedCharacters() {
        assertFalse(Protocol.validName("123456789012345678"))
        assertFalse(Protocol.validName("ééééééééé"))
        assertFalse(Protocol.validName("Desk\n"))
        assertFalse(Protocol.validName("🚀"))
        assertFalse(Protocol.validName("\u00ad"))
    }

    @Test
    fun clientLabelRespectsUtf8BoundariesAndFallsBack() {
        assertEquals("Android", Protocol.clientLabel("\n\t "))
        assertEquals("Desk Phone", Protocol.clientLabel(" Desk\n Phone "))
        assertEquals("😀".repeat(8), Protocol.clientLabel("😀".repeat(9)))
        assertEquals("é".repeat(16), Protocol.clientLabel("é".repeat(20)))
    }
}
