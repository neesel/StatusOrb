package com.statusorb.app

import org.junit.Assert.assertFalse
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class OrbNameTest {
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
