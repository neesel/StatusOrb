package com.statusorb.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class CalendarAvailabilityTest {
    @Test
    fun overlappingAndAdjacentBusyEventsHaveOneContinuousPeriod() {
        val events = listOf(
            CalendarEvent(100, 200, true, "A"),
            CalendarEvent(150, 250, true, "B"),
            CalendarEvent(250, 300, true, "C"),
        )
        val current = CalendarAvailability.calculate(events, 175)
        assertTrue(current.busy)
        assertEquals(300L, current.nextChange)
        val atEnd = CalendarAvailability.calculate(events, 300)
        assertFalse(atEnd.busy)
        assertNull(atEnd.nextChange)
    }

    @Test
    fun freeEventsDoNotChangeColourButCanBeShown() {
        val free = CalendarEvent(100, 200, false, "Free")
        val busy = CalendarEvent(150, 250, true, "Busy")
        val before = CalendarAvailability.calculate(listOf(free, busy), 120)
        assertFalse(before.busy)
        assertEquals(150L, before.nextChange)
        assertEquals(free, before.relevant)
        assertTrue(CalendarAvailability.calculate(listOf(free, busy), 150).busy)
    }
}
