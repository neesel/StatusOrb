package com.statusorb.app

import org.json.JSONObject
import java.util.UUID

enum class OrbFace(val wireName: String) {
    COLOR("color"), CLOCK("clock"), POMO("pomo"), MUSIC("music"),
    ORBIT("orbit"), RADIAL("radial");

    companion object {
        fun fromWireName(name: String): OrbFace? = entries.find { it.wireName == name }

        fun adjacent(current: OrbFace, direction: Int, pomoEnabled: Boolean): OrbFace {
            var index = entries.indexOf(current)
            do {
                index = Math.floorMod(index + direction, entries.size)
            } while (entries[index] == POMO && !pomoEnabled)
            return entries[index]
        }
    }
}

/** Mirror of firmware/main/protocol.h. */
object Protocol {
    val SERVICE: UUID = UUID.fromString("4f430001-8d3e-4b6e-9c51-6f6666696365")
    val CTRL: UUID = UUID.fromString("4f430002-8d3e-4b6e-9c51-6f6666696365")
    val IMAGE: UUID = UUID.fromString("4f430003-8d3e-4b6e-9c51-6f6666696365")
    val EVENT: UUID = UUID.fromString("4f430004-8d3e-4b6e-9c51-6f6666696365")
    val OTA: UUID = UUID.fromString("4f430005-8d3e-4b6e-9c51-6f6666696365")
    val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

    const val CTRL_MAX_LEN = 512
    const val IMAGE_MAX_BYTES = 256 * 1024
    const val WINDOW_BYTES = 16384
    const val SCREEN_SIZE = 466

    fun track(
        title: String,
        artist: String,
        album: String,
        durationMs: Long,
        positionMs: Long,
        playing: Boolean,
    ): ByteArray {
        val fields = mutableListOf(title, artist, album)
        while (true) {
            val json = JSONObject()
                .put("type", "track")
                .put("title", fields[0])
                .put("artist", fields[1])
                .put("album", fields[2])
                .put("duration", durationMs)
                .put("position", positionMs)
                .put("playing", playing)
                .toString()
                .toByteArray()
            if (json.size <= CTRL_MAX_LEN) return json
            // Shorten the longest field until the message fits into one CTRL write.
            val i = fields.indices.maxBy { fields[it].length }
            fields[i] = fields[i].dropLast(maxOf(1, fields[i].length / 8)).trimEnd() + "…"
        }
    }

    fun state(positionMs: Long, playing: Boolean): ByteArray =
        JSONObject().put("type", "state").put("position", positionMs).put("playing", playing)
            .toString().toByteArray()

    fun image(id: Int, size: Int): ByteArray =
        JSONObject().put("type", "image").put("id", id).put("size", size).toString().toByteArray()

    fun clear(): ByteArray = JSONObject().put("type", "clear").toString().toByteArray()
    fun sync(): ByteArray = JSONObject().put("type", "sync").toString().toByteArray()
    fun screen(face: OrbFace): ByteArray =
        JSONObject().put("type", "screen").put("screen", face.wireName).toString().toByteArray()
    fun client(name: String): ByteArray =
        JSONObject().put("type", "client").put("name", clientLabel(name)).toString().toByteArray(Charsets.UTF_8)

    fun clientLabel(name: String): String {
        val clean = name.trim().filterNot { it.isISOControl() }
        val result = StringBuilder()
        var bytes = 0
        var i = 0
        while (i < clean.length) {
            val cp = clean.codePointAt(i)
            val part = String(Character.toChars(cp))
            val size = part.toByteArray(Charsets.UTF_8).size
            if (bytes + size > 32) break
            result.append(part)
            bytes += size
            i += Character.charCount(cp)
        }
        return result.toString().ifBlank { "Android" }
    }

    fun forgetOthers(id: Long): ByteArray =
        JSONObject().put("type", "forget_others").put("id", id).toString().toByteArray()
    fun forgetDevice(id: Long, key: String): ByteArray =
        JSONObject().put("type", "forget_device").put("id", id).put("key", key).toString().toByteArray()
    fun pomoConfigure(focus: Int, shortBreak: Int, longBreak: Int): ByteArray =
        JSONObject().put("type", "pomo").put("cmd", "configure").put("focus", focus)
            .put("short_break", shortBreak).put("long_break", longBreak).toString().toByteArray()

    fun booking(title: String?, remaining: Int): ByteArray {
        var text = title.orEmpty().replace(Regex("[\\r\\n\\t]+"), " ").trim()
        if (title != null && text.isBlank()) text = "Calendar event"
        val seconds = if (title == null) 0 else remaining.coerceAtLeast(0)
        while (true) {
            val message = JSONObject().put("type", "booking")
                .put("title", text).put("remaining", seconds).toString().toByteArray(Charsets.UTF_8)
            if (message.size <= CTRL_MAX_LEN) return message
            text = text.substring(0, text.offsetByCodePoints(text.length, -1))
        }
    }

    fun name(name: String): ByteArray =
        JSONObject().put("type", "name").put("name", name).toString().toByteArray()

    fun validName(name: String): Boolean =
        name.toByteArray(Charsets.UTF_8).size <= 17 && name.all {
            it in '\u0020'..'\u007e' || it in '\u00a0'..'\u00ac' || it in '\u00ae'..'\u017f'
        }

    /** [color] is "red" or "green". */
    fun border(color: String): ByteArray =
        JSONObject().put("type", "border").put("color", color).toString().toByteArray()

    fun settings(pulse: Boolean? = null, flip: Boolean? = null, pomoEnabled: Boolean? = null): ByteArray =
        JSONObject().put("type", "settings").apply {
            if (pulse != null) put("pulse", pulse)
            if (flip != null) put("flip", flip)
            if (pomoEnabled != null) put("pomo_enabled", pomoEnabled)
        }.toString().toByteArray()

    fun time(epoch: Long, offset: Int): ByteArray =
        JSONObject().put("type", "time").put("epoch", epoch).put("offset", offset).toString().toByteArray()

    fun pomo(cmd: String, minutes: Int? = null): ByteArray =
        JSONObject().put("type", "pomo").put("cmd", cmd).apply {
            if (minutes != null) put("minutes", minutes)
        }.toString().toByteArray()

}
