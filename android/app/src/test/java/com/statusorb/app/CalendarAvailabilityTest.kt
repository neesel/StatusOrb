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

    @Test
    fun bookingUsesOnlyActiveBusyEventsAndChoosesEarliestEnd() {
        val soonest = CalendarEvent(150, 200, true, "Short booking")
        val events = listOf(
            CalendarEvent(100, 300, true, "Long booking"),
            CalendarEvent(100, 180, false, "Free event"),
            CalendarEvent(190, 195, true, "Future booking"),
            soonest,
        )
        assertEquals(soonest, CalendarAvailability.calculate(events, 175).booking)
        assertEquals("Long booking", CalendarAvailability.calculate(events, 200).booking?.subject)
        assertNull(CalendarAvailability.calculate(events, 300).booking)
    }

    @Test
    fun adjacentBookingsSwitchAtExactEndAndIgnoreFreeEvents() {
        val first = CalendarEvent(100, 200, true, "First")
        val second = CalendarEvent(200, 300, true, "Second")
        val events = listOf(first, second)
        assertEquals(first, CalendarAvailability.calculate(events, 199).booking)
        assertEquals(second, CalendarAvailability.calculate(events, 200).booking)
        assertNull(CalendarAvailability.calculate(listOf(first.copy(busy = false)), 150).booking)
    }
}
