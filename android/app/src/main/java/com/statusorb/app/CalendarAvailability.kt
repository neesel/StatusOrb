package com.statusorb.app

internal data class CalendarEvent(val start: Long, val end: Long, val busy: Boolean, val subject: String)

internal data class CalendarAvailability(
    val busy: Boolean,
    val nextChange: Long?,
    val relevant: CalendarEvent?,
    val booking: CalendarEvent?,
) {
    companion object {
        fun calculate(events: List<CalendarEvent>, now: Long): CalendarAvailability {
            fun busyAt(time: Long) = events.any { it.busy && it.start <= time && it.end > time }
            val busy = busyAt(now)
            val next = events.filter { it.busy }.flatMap { listOf(it.start, it.end) }
                .filter { it > now }.distinct().sorted().firstOrNull { busyAt(it) != busy }
            val relevant = events.filter { it.end > now }.minWithOrNull(compareBy({ it.start > now }, { it.start }))
            val booking = events.filter { it.busy && it.start <= now && it.end > now }
                .minWithOrNull(compareBy({ it.end }, { it.start }, { it.subject }))
            return CalendarAvailability(busy, next, relevant, booking)
        }
    }
}
