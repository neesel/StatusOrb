package com.officecoin.app

import org.json.JSONObject
import java.util.UUID

/** Mirror of firmware/main/protocol.h. */
object Protocol {
    val SERVICE: UUID = UUID.fromString("4f430001-8d3e-4b6e-9c51-6f6666696365")
    val CTRL: UUID = UUID.fromString("4f430002-8d3e-4b6e-9c51-6f6666696365")
    val IMAGE: UUID = UUID.fromString("4f430003-8d3e-4b6e-9c51-6f6666696365")
    val EVENT: UUID = UUID.fromString("4f430004-8d3e-4b6e-9c51-6f6666696365")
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

    /** [color] is "red" or "green". */
    fun border(color: String): ByteArray =
        JSONObject().put("type", "border").put("color", color).toString().toByteArray()

    fun settings(pulse: Boolean? = null, flip: Boolean? = null): ByteArray =
        JSONObject().put("type", "settings").apply {
            if (pulse != null) put("pulse", pulse)
            if (flip != null) put("flip", flip)
        }.toString().toByteArray()

    fun time(epoch: Long, offset: Int): ByteArray =
        JSONObject().put("type", "time").put("epoch", epoch).put("offset", offset).toString().toByteArray()

    fun pomo(cmd: String, minutes: Int? = null): ByteArray =
        JSONObject().put("type", "pomo").put("cmd", cmd).apply {
            if (minutes != null) put("minutes", minutes)
        }.toString().toByteArray()

}
