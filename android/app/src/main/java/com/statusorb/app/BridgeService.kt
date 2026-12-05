package com.statusorb.app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.os.Build
import android.os.SystemClock
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import androidx.lifecycle.LifecycleService
import androidx.lifecycle.lifecycleScope
import com.spotify.protocol.types.ImageUri
import com.spotify.protocol.types.PlayerState
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.IOException
import java.util.TimeZone

data class PomoStatus(
    val state: String,
    val durationSec: Int,
    val remainingSec: Int,
    val receivedAt: Long,
)

data class BridgeStatus(
    val running: Boolean = false,
    val spotify: String = "Stopped",
    val spotifyConnected: Boolean = false,
    val display: String = "Stopped",
    val displayConnected: Boolean = false,
    val border: String? = null,
    val firmware: String? = null,
    val pulse: Boolean? = null,
    val flip: Boolean? = null,
    val pomo: PomoStatus? = null,
    val track: String = "",
    val cover: Bitmap? = null,
)

/** Foreground service that relays Spotify's player state to the StatusOrb display and its gestures back. */
class BridgeService : LifecycleService(), BleLink.Listener, SpotifyController.Listener {

    private sealed interface Out {
        class Ctrl(val bytes: ByteArray) : Out
        class Image(val id: Int, val jpeg: ByteArray, val key: String) : Out
    }

    private lateinit var ble: BleLink
    private lateinit var spotify: SpotifyController
    private val outbox = Channel<Out>(Channel.UNLIMITED)

    private var lastState: PlayerState? = null
    private var lastStateAt = 0L
    private var currentTrackUri: String? = null
    private var coverKey: String? = null
    private var coverJpeg: ByteArray? = null
    private var sentCoverKey: String? = null
    private var imageSeq = 0
    @Volatile private var latestImageId = 0
    private var destroyed = false
    private var timeJob: Job? = null
    private var lastCalendarAttempt = 0L

    override fun onCreate() {
        super.onCreate()
        if (!goForeground()) {
            stopSelf()
            return
        }
        ble = BleLink(this, lifecycleScope, this)
        spotify = SpotifyController(this, this)
        CalendarController.initialize(this)
        _status.value = BridgeStatus(running = true)
        lifecycleScope.launch { senderLoop() }
        lifecycleScope.launch {
            CalendarController.status.map { it.signedIn && !it.signingIn }.distinctUntilChanged().collectLatest { active ->
                if (active) {
                    while (isActive) {
                        CalendarController.refresh()
                        delay(60_000)
                    }
                }
            }
        }
        lifecycleScope.launch {
            while (isActive) {
                CalendarController.evaluate()
                applyCalendar()
                delay(1_000)
            }
        }
        ble.start()
        spotify.start()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        if (::ble.isInitialized && ble.isReady && intent != null) {
            when (intent.action) {
                ACTION_SET_BORDER -> intent.getStringExtra(EXTRA_COLOR)?.let {
                    CalendarController.manualOverride(it)
                    enqueue(Protocol.border(it))
                }
                ACTION_SET_SETTINGS -> enqueue(Protocol.settings(
                    pulse = if (intent.hasExtra(EXTRA_PULSE)) intent.getBooleanExtra(EXTRA_PULSE, false) else null,
                    flip = if (intent.hasExtra(EXTRA_FLIP)) intent.getBooleanExtra(EXTRA_FLIP, false) else null,
                ))
                ACTION_POMO -> intent.getStringExtra(EXTRA_CMD)?.let { cmd ->
                    val minutes = if (intent.hasExtra(EXTRA_MINUTES)) intent.getIntExtra(EXTRA_MINUTES, 25) else null
                    enqueue(Protocol.pomo(cmd, minutes))
                }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        destroyed = true
        timeJob?.cancel()
        if (::ble.isInitialized) {
            spotify.stop()
            ble.stop()
        }
        outbox.close()
        CalendarController.bridgeStopped()
        _status.value = BridgeStatus()
        super.onDestroy()
    }

    // ---------------------------------------------------------------- Spotify -> display

    override fun onSpotifyStatus(status: String, connected: Boolean) {
        _status.update { it.copy(spotify = status, spotifyConnected = connected) }
    }

    override fun onPlayerState(state: PlayerState) {
        lastState = state
        lastStateAt = SystemClock.elapsedRealtime()
        val track = state.track
        if (track == null || track.uri.isNullOrEmpty()) {
            if (currentTrackUri != null) {
                currentTrackUri = null
                enqueue(Protocol.clear())
            }
            _status.update { it.copy(track = "", cover = null) }
            return
        }
        if (track.uri != currentTrackUri) {
            currentTrackUri = track.uri
            enqueue(trackMessage(state))
            _status.update { it.copy(track = "${track.name} — ${track.artist?.name.orEmpty()}") }
            requestCover(track.imageUri)
        } else {
            enqueue(Protocol.state(state.playbackPosition, !state.isPaused))
        }
    }

    private fun trackMessage(state: PlayerState): ByteArray {
        val track = state.track
        var position = state.playbackPosition
        if (!state.isPaused) position += SystemClock.elapsedRealtime() - lastStateAt
        return Protocol.track(
            title = track.name.orEmpty(),
            artist = track.artist?.name.orEmpty(),
            album = track.album?.name.orEmpty(),
            durationMs = track.duration,
            positionMs = position.coerceAtMost(track.duration.coerceAtLeast(0)),
            playing = !state.isPaused,
        )
    }

    private fun requestCover(uri: ImageUri?) {
        val key = uri?.raw ?: return
        if (key == coverKey) {
            coverJpeg?.let { sendCover(key, it) }
            return
        }
        coverKey = key
        coverJpeg = null
        spotify.loadCover(uri) { bitmap ->
            if (bitmap == null || coverKey != key) return@loadCover
            lifecycleScope.launch {
                val jpeg = withContext(Dispatchers.Default) { CoverEncoder.encode(bitmap) }
                if (coverKey != key) return@launch
                coverJpeg = jpeg
                _status.update { it.copy(cover = bitmap) }
                Log.i(TAG, "cover ${jpeg.size} bytes")
                sendCover(key, jpeg)
            }
        }
    }

    private fun sendCover(key: String, jpeg: ByteArray) {
        if (!ble.isReady || key == sentCoverKey) return
        val id = ++imageSeq
        latestImageId = id
        outbox.trySend(Out.Image(id, jpeg, key))
    }

    private fun enqueue(bytes: ByteArray) {
        if (ble.isReady) outbox.trySend(Out.Ctrl(bytes))
    }

    private suspend fun senderLoop() {
        for (m in outbox) {
            if (!ble.isReady) continue
            try {
                when (m) {
                    is Out.Ctrl -> ble.sendCtrl(m.bytes)
                    is Out.Image -> if (m.id == latestImageId) {
                        val t0 = SystemClock.elapsedRealtime()
                        if (ble.sendImage(m.id, m.jpeg) { m.id != latestImageId }) {
                            sentCoverKey = m.key
                            Log.i(TAG, "image ${m.id} sent in ${SystemClock.elapsedRealtime() - t0} ms")
                        }
                    }
                }
            } catch (e: IOException) {
                Log.w(TAG, "send failed: ${e.message}")
            }
        }
    }

    // ---------------------------------------------------------------- display -> phone

    override fun onLinkState(state: BleLink.State) {
        val text = when (state) {
            BleLink.State.IDLE -> "Stopped"
            BleLink.State.SCANNING -> "Searching for StatusOrb…"
            BleLink.State.CONNECTING -> "Connecting to StatusOrb…"
            BleLink.State.READY -> "Display connected"
        }
        _status.update {
            if (state == BleLink.State.READY) it.copy(display = text, displayConnected = true)
            else it.copy(
                display = text, displayConnected = false, border = null, firmware = null,
                pulse = null, flip = null, pomo = null,
            )
        }
        if (state != BleLink.State.READY) {
            timeJob?.cancel()
            timeJob = null
        }
        updateNotification(text)
    }

    override fun onReady() {
        sentCoverKey = null
        timeJob?.cancel()
        sendTime()
        timeJob = lifecycleScope.launch {
            while (isActive) {
                delay(30 * 60 * 1000L)
                sendTime()
            }
        }
        val state = lastState
        if (state?.track == null || currentTrackUri == null) {
            enqueue(Protocol.clear())
            return
        }
        enqueue(trackMessage(state))
        val key = coverKey
        val jpeg = coverJpeg
        if (key != null && jpeg != null) sendCover(key, jpeg)
    }

    private fun sendTime() {
        val now = System.currentTimeMillis()
        enqueue(Protocol.time(now / 1000, TimeZone.getDefault().getOffset(now) / 60_000))
    }

    override fun onDeviceEvent(event: JSONObject) {
        when (event.optString("type")) {
            "cmd" -> when (event.optString("cmd")) {
                "next" -> spotify.next()
                "prev" -> spotify.previous()
                "toggle" -> spotify.togglePlayPause()
            }
            "border" -> {
                val color = event.optString("color")
                if (event.optString("source") == "device") CalendarController.manualOverride(color)
                _status.update { it.copy(border = color) }
            }
            "hello" -> _status.update {
                it.copy(
                    border = event.optString("border"), firmware = event.optString("fw"),
                    pulse = event.booleanOrNull("pulse"), flip = event.booleanOrNull("flip"),
                )
            }
            "settings" -> _status.update {
                it.copy(pulse = event.booleanOrNull("pulse"), flip = event.booleanOrNull("flip"))
            }
            "pomo" -> _status.update {
                it.copy(pomo = PomoStatus(
                    event.optString("state"), event.optInt("duration"), event.optInt("remaining"),
                    SystemClock.elapsedRealtime(),
                ))
            }
            "image" -> if (!event.optBoolean("ok")) Log.w(TAG, "display rejected image ${event.optInt("id")}")
        }
    }

    private fun JSONObject.booleanOrNull(key: String): Boolean? = opt(key) as? Boolean

    private fun applyCalendar() {
        val calendar = CalendarController.status.value
        val busy = calendar.busy ?: return
        val color = if (busy) "red" else "green"
        val current = _status.value.border ?: return
        if (!calendar.signedIn || calendar.signingIn || !calendar.auto || calendar.override ||
            !ble.isReady || current == color || SystemClock.elapsedRealtime() - lastCalendarAttempt < 10_000
        ) return
        lastCalendarAttempt = SystemClock.elapsedRealtime()
        enqueue(Protocol.border(color))
    }

    // ---------------------------------------------------------------- notification

    private fun goForeground(): Boolean {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL_ID, getString(R.string.notif_channel), NotificationManager.IMPORTANCE_LOW),
        )
        return try {
            val type = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE
            } else {
                0
            }
            ServiceCompat.startForeground(this, NOTIFICATION_ID, buildNotification("Starting…"), type)
            true
        } catch (e: Exception) {
            Log.e(TAG, "cannot start foreground service", e)
            false
        }
    }

    private fun buildNotification(text: String): Notification {
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE,
        )
        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_coin)
            .setContentTitle(getString(R.string.notif_title))
            .setContentText(text)
            .setContentIntent(open)
            .setOngoing(true)
            .setSilent(true)
            .build()
    }

    private fun updateNotification(text: String) {
        if (destroyed) return
        getSystemService(NotificationManager::class.java).notify(NOTIFICATION_ID, buildNotification(text))
    }

    companion object {
        private const val TAG = "BridgeService"
        private const val CHANNEL_ID = "bridge"
        private const val NOTIFICATION_ID = 1
        private const val ACTION_SET_BORDER = "com.statusorb.app.SET_BORDER"
        private const val EXTRA_COLOR = "color"
        private const val ACTION_SET_SETTINGS = "com.statusorb.app.SET_SETTINGS"
        private const val ACTION_POMO = "com.statusorb.app.POMO"
        private const val EXTRA_PULSE = "pulse"
        private const val EXTRA_FLIP = "flip"
        private const val EXTRA_CMD = "cmd"
        private const val EXTRA_MINUTES = "minutes"

        private val _status = MutableStateFlow(BridgeStatus())
        val status: StateFlow<BridgeStatus> = _status

        fun start(context: Context) {
            ContextCompat.startForegroundService(context, Intent(context, BridgeService::class.java))
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, BridgeService::class.java))
        }

        /** Asks the display to switch its border; [status] updates once the display confirms. */
        fun setBorder(context: Context, color: String) {
            if (!_status.value.displayConnected) return
            context.startService(
                Intent(context, BridgeService::class.java).setAction(ACTION_SET_BORDER).putExtra(EXTRA_COLOR, color),
            )
        }

        fun setPulse(context: Context, enabled: Boolean) = setSetting(context, EXTRA_PULSE, enabled)

        fun setFlip(context: Context, enabled: Boolean) = setSetting(context, EXTRA_FLIP, enabled)

        private fun setSetting(context: Context, key: String, enabled: Boolean) {
            if (!_status.value.displayConnected) return
            context.startService(
                Intent(context, BridgeService::class.java).setAction(ACTION_SET_SETTINGS).putExtra(key, enabled),
            )
        }

        fun pomo(context: Context, cmd: String, minutes: Int? = null) {
            if (!_status.value.displayConnected) return
            val intent = Intent(context, BridgeService::class.java).setAction(ACTION_POMO).putExtra(EXTRA_CMD, cmd)
            if (minutes != null) intent.putExtra(EXTRA_MINUTES, minutes)
            context.startService(intent)
        }

    }
}
