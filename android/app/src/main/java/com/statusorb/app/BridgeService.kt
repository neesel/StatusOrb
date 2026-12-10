package com.statusorb.app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.annotation.SuppressLint
import android.bluetooth.BluetoothManager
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
import kotlinx.coroutines.CancellationException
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
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import com.google.gson.JsonParseException
import org.json.JSONObject
import java.io.IOException
import java.security.GeneralSecurityException
import java.util.TimeZone

data class PomoStatus(
    val state: String,
    val durationSec: Int,
    val remainingSec: Int,
    val receivedAt: Long,
    val phase: String? = null,
    val round: Int = 1,
    val focus: Int = 25,
    val shortBreak: Int = 5,
    val longBreak: Int = 15,
)

data class ConnectedDevice(val name: String, val self: Boolean)
data class PairedDevice(val key: String, val name: String, val connected: Boolean, val self: Boolean)

data class BridgeStatus(
    val running: Boolean = false,
    val spotify: String = "Stopped",
    val spotifyConnected: Boolean = false,
    val display: String = "Stopped",
    val displayConnected: Boolean = false,
    val border: String? = null,
    val firmware: String? = null,
    val otaSupported: Boolean = false,
    val updateBusy: Boolean = false,
    val updateVersion: String? = null,
    val updateInstallable: Boolean = false,
    val updateProgress: Int = 0,
    val updateStatus: String = "",
    val orbName: String? = null,
    val nameStatus: String = "",
    val devices: List<ConnectedDevice>? = null,
    val pairings: List<PairedDevice>? = null,
    val forgettingOthers: Boolean = false,
    val pairingStatus: String = "",
    val pulse: Boolean? = null,
    val flip: Boolean? = null,
    val pomoEnabled: Boolean? = null,
    val bookingSupported: Boolean = false,
    val facesSupported: Boolean = false,
    val face: OrbFace? = null,
    val facePending: Boolean = false,
    val faceStatus: String = "",
    val pomo: PomoStatus? = null,
    val track: String = "",
    val cover: Bitmap? = null,
)

/** Foreground service that relays Spotify's player state to the StatusOrb display and its gestures back. */
class BridgeService : LifecycleService(), BleLink.Listener, SpotifyController.Listener {

    private sealed interface Out {
        class Ctrl(val bytes: ByteArray) : Out
        class Image(val id: Int, val jpeg: ByteArray, val key: String) : Out
        class ForgetOthers(val request: Long, val key: String?) : Out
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
    private var bookingSent = false
    private var lastBookingTitle: String? = null
    private var lastBookingEnd: Long? = null
    private var lastBookingAttempt = 0L
    private var pendingName: String? = null
    private var nameJob: Job? = null
    private var faceJob: Job? = null
    private var forgetJob: Job? = null
    private var forgetRequest = 0L
    private val pendingPairings = mutableListOf<PairedDevice>()
    private var pairingTotal = 0
    private val transportMutex = Mutex()
    private var firmwareJob: Job? = null
    private var firmwareRelease: FirmwareRepository.Download? = null
    private var otaTransferActive = false
    private var checkedFirmware = false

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
                applyBooking()
                delay(1_000)
            }
        }
        ble.start()
        if (spotifyEnabled(this)) spotify.start()
        else _status.update { it.copy(spotify = "Spotify disconnected") }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        if (::ble.isInitialized && intent?.action in listOf(ACTION_CHECK_FIRMWARE, ACTION_INSTALL_FIRMWARE)) {
            firmwareTask(intent?.action == ACTION_INSTALL_FIRMWARE)
            return START_STICKY
        }
        if (otaTransferActive) return START_STICKY
        if (::ble.isInitialized && intent?.action == ACTION_SWITCH_ORB) {
            lifecycleScope.launch { ble.restart() }
            return START_STICKY
        }
        if (::spotify.isInitialized && intent?.action == ACTION_SPOTIFY) {
            if (spotifyEnabled(this)) spotify.start() else {
                spotify.stop()
                lastState = null
                currentTrackUri = null
                coverKey = null
                coverJpeg = null
                latestImageId++
                enqueue(Protocol.clear())
                _status.update { it.copy(spotify = "Spotify disconnected", spotifyConnected = false, track = "", cover = null) }
            }
            return START_STICKY
        }
        if (::ble.isInitialized && ble.isReady && intent != null) {
            when (intent.action) {
                ACTION_SET_BORDER -> intent.getStringExtra(EXTRA_COLOR)?.let {
                    CalendarController.manualOverride(it)
                    enqueue(Protocol.border(it))
                }
                ACTION_SET_SETTINGS -> enqueue(Protocol.settings(
                    pulse = if (intent.hasExtra(EXTRA_PULSE)) intent.getBooleanExtra(EXTRA_PULSE, false) else null,
                    flip = if (intent.hasExtra(EXTRA_FLIP)) intent.getBooleanExtra(EXTRA_FLIP, false) else null,
                    pomoEnabled = if (intent.hasExtra(EXTRA_POMO_ENABLED)) intent.getBooleanExtra(EXTRA_POMO_ENABLED, false) else null,
                ))
                ACTION_SET_FACE -> {
                    val face = OrbFace.fromWireName(intent.getStringExtra("screen").orEmpty())
                    val state = _status.value
                    if (face == null || !state.facesSupported || (face == OrbFace.POMO && state.pomoEnabled == false)) {
                        Log.w(TAG, "face selection unavailable")
                        _status.update { it.copy(faceStatus = getString(R.string.face_unavailable)) }
                    } else {
                        _status.update { it.copy(facePending = true, faceStatus = getString(R.string.face_changing)) }
                        enqueue(Protocol.screen(face))
                        faceJob?.cancel()
                        faceJob = lifecycleScope.launch {
                            delay(10_000)
                            _status.update { it.copy(facePending = false, faceStatus = getString(R.string.face_timeout)) }
                        }
                    }
                }
                ACTION_POMO -> intent.getStringExtra(EXTRA_CMD)?.let { cmd ->
                    val minutes = if (intent.hasExtra(EXTRA_MINUTES)) intent.getIntExtra(EXTRA_MINUTES, 25) else null
                    enqueue(Protocol.pomo(cmd, minutes))
                }
                ACTION_POMO_CONFIG -> enqueue(Protocol.pomoConfigure(
                    intent.getIntExtra("focus", 25), intent.getIntExtra("short_break", 5),
                    intent.getIntExtra("long_break", 15),
                ))
                ACTION_SET_NAME -> intent.getStringExtra(EXTRA_NAME)?.let { name ->
                    pendingName = name
                    _status.update { it.copy(nameStatus = "Saving…") }
                    enqueue(Protocol.name(name))
                    nameJob?.cancel()
                    nameJob = lifecycleScope.launch {
                        delay(10_000)
                        pendingName = null
                        _status.update { it.copy(nameStatus = "No confirmation from the orb. Try again.") }
                    }
                }
                ACTION_FORGET_OTHERS -> if (!_status.value.forgettingOthers && _status.value.devices != null) {
                    val key = intent.getStringExtra("key")
                    if (key != null && _status.value.pairings?.any { it.key == key && !it.self } != true) {
                        Log.w(TAG, "pairing is no longer available for removal")
                        _status.update { it.copy(pairingStatus = "That pairing is no longer available.") }
                        return START_STICKY
                    }
                    forgetRequest = (forgetRequest + 1) % 0x100000000L
                    val request = forgetRequest
                    _status.update { it.copy(forgettingOthers = true, pairingStatus = "Removing pairings…") }
                    outbox.trySend(Out.ForgetOthers(request, key))
                    forgetJob?.cancel()
                    firmwareJob?.cancel()
                    forgetJob = lifecycleScope.launch {
                        delay(10_000)
                        if (request == forgetRequest) {
                            forgetRequest++
                            _status.update { it.copy(forgettingOthers = false,
                                pairingStatus = "No confirmation from the orb. The action may have completed.") }
                        }
                    }
                }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        destroyed = true
        timeJob?.cancel()
        nameJob?.cancel()
        faceJob?.cancel()
        forgetJob?.cancel()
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
        if (!ble.isReady || otaTransferActive || key == sentCoverKey) return
        val id = ++imageSeq
        latestImageId = id
        outbox.trySend(Out.Image(id, jpeg, key))
    }

    private fun enqueue(bytes: ByteArray) {
        if (ble.isReady && !otaTransferActive) outbox.trySend(Out.Ctrl(bytes))
    }

    private suspend fun senderLoop() {
        for (m in outbox) {
            if (!ble.isReady || otaTransferActive) continue
            try {
                transportMutex.withLock {
                    if (!ble.isReady || otaTransferActive) return@withLock
                    when (m) {
                        is Out.Ctrl -> ble.sendCtrl(m.bytes)
                        is Out.ForgetOthers -> if (m.request == forgetRequest) {
                            ble.sendCtrl(if (m.key == null) Protocol.forgetOthers(m.request)
                                else Protocol.forgetDevice(m.request, m.key))
                        }
                        is Out.Image -> if (m.id == latestImageId) {
                            val t0 = SystemClock.elapsedRealtime()
                            if (ble.sendImage(m.id, m.jpeg) { m.id != latestImageId || otaTransferActive }) {
                                sentCoverKey = m.key
                                Log.i(TAG, "image ${m.id} sent in ${SystemClock.elapsedRealtime() - t0} ms")
                            }
                        }
                    }
                }
            } catch (e: IOException) {
                Log.w(TAG, "send failed: ${e.message}")
                bookingSent = false
                if (m is Out.ForgetOthers && m.request == forgetRequest) {
                    forgetRequest++
                    forgetJob?.cancel()
                    _status.update { it.copy(forgettingOthers = false, pairingStatus = "Could not send request to the orb.") }
                }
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
                display = text, displayConnected = false, border = null, firmware = null, otaSupported = false,
                pulse = null, flip = null, pomoEnabled = null, bookingSupported = false,
                facesSupported = false, face = null, facePending = false, faceStatus = "",
                pomo = null, orbName = null, nameStatus = "",
                devices = null, pairings = null, forgettingOthers = false,
                pairingStatus = if (it.forgettingOthers) "Disconnected; the action may have completed." else "",
            )
        }
        if (state != BleLink.State.READY) {
            pendingPairings.clear()
            pairingTotal = 0
            bookingSent = false
            pendingName = null
            nameJob?.cancel()
            faceJob?.cancel()
            forgetRequest++
            forgetJob?.cancel()
            timeJob?.cancel()
            timeJob = null
        }
        updateNotification(text)
    }

    override fun onReady() {
        sentCoverKey = null
        timeJob?.cancel()
        enqueue(Protocol.sync())
        enqueue(Protocol.client(localBluetoothName()))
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

    @SuppressLint("MissingPermission")
    private fun localBluetoothName(): String {
        return try {
            getSystemService(BluetoothManager::class.java)?.adapter?.name?.takeIf { it.isNotBlank() } ?: Build.MODEL
        } catch (e: SecurityException) {
            Log.w(TAG, "could not read local Bluetooth name", e)
            Build.MODEL
        }
    }

    override fun onDeviceEvent(event: JSONObject) {
        when (event.optString("type")) {
            "ota_info" -> {
                _status.update { it.copy(otaSupported = event.optInt("protocol") == 1 &&
                    event.optString("hardware") == FirmwareRelease.HARDWARE) }
                if (!checkedFirmware && !otaTransferActive && firmwareJob?.isActive != true) {
                    checkedFirmware = true
                    firmwareTask(false)
                }
            }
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
                    orbName = if (event.has("name")) event.optString("name") else null,
                    pulse = event.booleanOrNull("pulse"), flip = event.booleanOrNull("flip"),
                    pomoEnabled = event.booleanOrNull("pomo_enabled"),
                    bookingSupported = event.optBoolean("booking_supported"),
                    facesSupported = false,
                    face = OrbFace.fromWireName(event.optString("screen")),
                )
            }
            "faces" -> _status.update {
                it.copy(
                    facesSupported = event.optBoolean("supported"),
                    face = OrbFace.fromWireName(event.optString("screen")) ?: it.face,
                )
            }
            "screen" -> {
                faceJob?.cancel()
                val face = OrbFace.fromWireName(event.optString("screen"))
                if (!event.optBoolean("ok", true) || face == null) {
                    Log.w(TAG, "orb rejected face selection or sent an invalid face")
                    _status.update { it.copy(facePending = false, faceStatus = getString(R.string.face_rejected)) }
                } else {
                    _status.update { it.copy(face = face, facePending = false, faceStatus = "") }
                }
            }
            "settings" -> _status.update {
                it.copy(pulse = event.booleanOrNull("pulse"), flip = event.booleanOrNull("flip"),
                    pomoEnabled = event.booleanOrNull("pomo_enabled"))
            }
            "name" -> {
                val name = pendingName
                if (name != null) {
                    nameJob?.cancel()
                    pendingName = null
                    val ok = event.optBoolean("ok")
                    _status.update { it.copy(
                        orbName = if (ok) name else it.orbName,
                        nameStatus = if (ok) "Name saved. It will appear on startup." else "The orb rejected the name.",
                    ) }
                }
            }
            "clients" -> {
                val devices = event.optJSONArray("devices")
                if (devices != null) {
                    val parsed = (0 until devices.length()).mapNotNull { i ->
                        devices.optJSONObject(i)?.let { device ->
                            val name = device.optString("name")
                            if (name.isBlank() || !device.has("self")) null
                            else ConnectedDevice(name, device.optBoolean("self"))
                        }
                    }
                    if (parsed.size == devices.length()) _status.update { it.copy(devices = parsed) }
                    else {
                        Log.w(TAG, "invalid connected-device list")
                        _status.update { it.copy(devices = null) }
                    }
                } else {
                    Log.w(TAG, "connected-device list unavailable")
                    _status.update { it.copy(devices = null) }
                }
            }
            "pairing" -> {
                val index = event.optInt("index", -1)
                val total = event.optInt("total", -1)
                if (index == 0) {
                    pendingPairings.clear()
                    pairingTotal = total
                    _status.update { it.copy(pairings = null) }
                }
                val key = event.optString("key")
                val name = event.optString("name")
                if (total in 1..8 && total == pairingTotal && index == pendingPairings.size &&
                    key.matches(Regex("[0-9a-f]{14}")) && name.isNotBlank() &&
                    event.opt("self") is Boolean && event.opt("connected") is Boolean) {
                    pendingPairings.add(PairedDevice(key, name, event.optBoolean("connected"), event.optBoolean("self")))
                    if (pendingPairings.size == total) _status.update { it.copy(pairings = pendingPairings.toList()) }
                } else {
                    pendingPairings.clear()
                    pairingTotal = 0
                    Log.w(TAG, "incomplete paired-device list")
                    _status.update { it.copy(pairings = null) }
                }
            }
            "forget_others", "forget_device" -> if (_status.value.forgettingOthers && event.optLong("id", -1) == forgetRequest) {
                forgetJob?.cancel()
                forgetRequest++
                _status.update { it.copy(forgettingOthers = false, pairingStatus =
                    if (event.optBoolean("ok")) "Pairing(s) removed. Forget the orb in the removed devices’ Bluetooth settings."
                    else "Could not remove all pairings. If another device is pairing, wait and try again.") }
            }
            "pomo" -> _status.update {
                it.copy(pomo = PomoStatus(
                    event.optString("state"), event.optInt("duration"), event.optInt("remaining"),
                    SystemClock.elapsedRealtime(),
                    phase = event.optString("phase").takeIf { phase -> phase in listOf("focus", "short_break", "long_break") },
                    round = event.optInt("round", 1), focus = event.optInt("focus", 25),
                    shortBreak = event.optInt("short_break", 5), longBreak = event.optInt("long_break", 15),
                ))
            }
            "booking" -> if (!event.optBoolean("ok")) {
                bookingSent = false
                Log.w(TAG, "display rejected booking details")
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

    private fun applyBooking() {
        val bridge = _status.value
        if (!ble.isReady || !bridge.bookingSupported) return
        val calendar = CalendarController.status.value
        val enabled = calendar.showBooking && calendar.signedIn && !calendar.signingIn &&
            calendar.busy == true && bridge.border == "red"
        val title = calendar.bookingTitle.takeIf { enabled }
        val end = calendar.bookingEnd.takeIf { title != null }
        val now = SystemClock.elapsedRealtime()
        if (bookingSent && title == lastBookingTitle && end == lastBookingEnd &&
            (title == null || now - lastBookingAttempt < 30_000)) return
        val remaining = end?.let { ((it - System.currentTimeMillis() + 999) / 1000).coerceAtLeast(0).toInt() } ?: 0
        enqueue(Protocol.booking(title, remaining))
        bookingSent = true
        lastBookingTitle = title
        lastBookingEnd = end
        lastBookingAttempt = now
    }

    // ---------------------------------------------------------------- notification

    private fun firmwareTask(install: Boolean) {
        if (firmwareJob?.isActive == true) return
        firmwareJob = lifecycleScope.launch {
            _status.update { it.copy(updateBusy = true, updateProgress = 0,
                updateStatus = getString(if (install) R.string.firmware_downloading else R.string.firmware_checking)) }
            try {
                val repository = FirmwareRepository(resources.openRawResource(R.raw.firmware_release_public).use { it.readBytes() })
                if (!install) {
                    val latest = withContext(Dispatchers.IO) { repository.latest() }
                    val prefs = getSharedPreferences("firmware", MODE_PRIVATE)
                    val highest = prefs.getString("highest_release", null)
                    require(highest == null || FirmwareVersion.parse(latest.release.version) >= FirmwareVersion.parse(highest)) {
                        "GitHub returned an older release than previously verified"
                    }
                    prefs.edit().putString("highest_release", latest.release.version).apply()
                    firmwareRelease = latest
                    val release = latest.release
                    val state = _status.value
                    val sameApp = release.appVersion == BuildConfig.VERSION_NAME
                    val installable = state.firmware?.let { release.canInstall(BuildConfig.VERSION_NAME, it) } ?: false
                    _status.update { it.copy(updateVersion = release.version,
                        updateInstallable = installable,
                        updateStatus = when {
                            !sameApp -> getString(R.string.firmware_app_required, release.appVersion)
                            !state.otaSupported -> getString(R.string.firmware_usb_required)
                            !installable -> getString(R.string.firmware_current)
                            else -> getString(R.string.firmware_available, release.version)
                        }) }
                } else {
                    val download = firmwareRelease ?: throw IOException("Check for firmware updates first")
                    val state = _status.value
                    val running = state.firmware ?: throw IOException("Connect an orb first")
                    require(state.otaSupported && state.displayConnected) { getString(R.string.firmware_usb_required) }
                    require(download.release.canInstall(BuildConfig.VERSION_NAME, running)) {
                        "Firmware is incompatible or not newer than the orb"
                    }
                    val address = ble.connectedAddress ?: throw IOException("Orb disconnected")
                    otaTransferActive = true
                    latestImageId++
                    val image = withContext(Dispatchers.IO) { repository.download(download) }
                    require(getSharedPreferences("orb", MODE_PRIVATE).getString("address", null) == address &&
                        ble.connectedAddress == address && _status.value.firmware == running && ble.isReady) {
                        "Connected orb changed; check again"
                    }
                    transportMutex.withLock {
                        ble.sendFirmware(image) { percent ->
                            _status.update { it.copy(updateProgress = percent,
                                updateStatus = getString(R.string.firmware_sending, percent)) }
                        }
                    }
                    otaTransferActive = false
                    _status.update { it.copy(updateStatus = getString(R.string.firmware_restarting)) }
                    withTimeout(120_000) {
                        status.first { !it.displayConnected }
                        val connected = status.first { it.displayConnected && it.firmware != null }
                        require(ble.connectedAddress == address && connected.firmware == download.release.version) {
                            "Orb booted ${connected.firmware}; expected ${download.release.version}. Update may have rolled back."
                        }
                    }
                    _status.update { it.copy(updateInstallable = false,
                        updateStatus = getString(R.string.firmware_installed, download.release.version)) }
                }
            } catch (e: CancellationException) {
                if (isActive) firmwareFailure(IOException("Orb did not reconnect in time; verify its firmware before retrying", e))
                else throw e
            } catch (e: IOException) {
                firmwareFailure(e)
            } catch (e: GeneralSecurityException) {
                firmwareFailure(e)
            } catch (e: IllegalArgumentException) {
                firmwareFailure(e)
            } catch (e: IllegalStateException) {
                firmwareFailure(e)
            } catch (e: JsonParseException) {
                firmwareFailure(e)
            } finally {
                otaTransferActive = false
                _status.update { it.copy(updateBusy = false) }
                if (ble.isReady) {
                    bookingSent = false
                    sentCoverKey = null
                    enqueue(Protocol.sync())
                    lastState?.takeIf { it.track != null }?.let { enqueue(trackMessage(it)) }
                    val key = coverKey
                    val jpeg = coverJpeg
                    if (key != null && jpeg != null) sendCover(key, jpeg)
                }
            }
        }
    }

    private fun firmwareFailure(error: Exception) {
        Log.e(TAG, "Firmware update failed", error)
        _status.update { it.copy(updateStatus = getString(R.string.firmware_failed, error.message ?: error.javaClass.simpleName)) }
    }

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
        private const val ACTION_POMO_CONFIG = "com.statusorb.app.POMO_CONFIG"
        private const val ACTION_SET_NAME = "com.statusorb.app.SET_NAME"
        private const val ACTION_SET_FACE = "com.statusorb.app.SET_FACE"
        private const val ACTION_FORGET_OTHERS = "com.statusorb.app.FORGET_OTHERS"
        private const val ACTION_SWITCH_ORB = "com.statusorb.app.SWITCH_ORB"
        private const val ACTION_SPOTIFY = "com.statusorb.app.SPOTIFY"
        private const val ACTION_CHECK_FIRMWARE = "com.statusorb.app.CHECK_FIRMWARE"
        private const val ACTION_INSTALL_FIRMWARE = "com.statusorb.app.INSTALL_FIRMWARE"
        private const val EXTRA_PULSE = "pulse"
        private const val EXTRA_FLIP = "flip"
        private const val EXTRA_POMO_ENABLED = "pomo_enabled"
        private const val EXTRA_CMD = "cmd"
        private const val EXTRA_MINUTES = "minutes"
        private const val EXTRA_NAME = "name"

        private val _status = MutableStateFlow(BridgeStatus())
        val status: StateFlow<BridgeStatus> = _status

        fun start(context: Context) {
            ContextCompat.startForegroundService(context, Intent(context, BridgeService::class.java))
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, BridgeService::class.java))
        }

        fun checkFirmware(context: Context) {
            context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_CHECK_FIRMWARE))
        }

        fun installFirmware(context: Context) {
            context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_INSTALL_FIRMWARE))
        }

        fun switchOrb(context: Context) {
            if (_status.value.running) {
                context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_SWITCH_ORB))
            } else {
                start(context)
            }
        }

        fun setName(context: Context, name: String) {
            if (!_status.value.displayConnected) return
            context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_SET_NAME).putExtra(EXTRA_NAME, name))
        }

        fun setFace(context: Context, face: OrbFace) {
            val state = _status.value
            if (!state.displayConnected || !state.facesSupported || state.facePending ||
                (face == OrbFace.POMO && state.pomoEnabled == false)) {
                Log.w(TAG, "cannot select face without an available display face")
                _status.update { it.copy(faceStatus = context.getString(R.string.face_unavailable)) }
                return
            }
            context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_SET_FACE)
                .putExtra("screen", face.wireName))
        }

        fun forgetOthers(context: Context) {
            if (!_status.value.displayConnected || _status.value.devices == null || _status.value.forgettingOthers) return
            context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_FORGET_OTHERS))
        }

        fun forgetDevice(context: Context, key: String) {
            if (!_status.value.displayConnected || _status.value.forgettingOthers) return
            context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_FORGET_OTHERS).putExtra("key", key))
        }

        fun configurePomo(context: Context, focus: Int, shortBreak: Int, longBreak: Int) {
            if (!_status.value.displayConnected || listOf(focus, shortBreak, longBreak).any { it !in 1..180 }) return
            context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_POMO_CONFIG)
                .putExtra("focus", focus).putExtra("short_break", shortBreak).putExtra("long_break", longBreak))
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

        fun setPomoEnabled(context: Context, enabled: Boolean) = setSetting(context, EXTRA_POMO_ENABLED, enabled)

        fun spotifyEnabled(context: Context): Boolean =
            context.getSharedPreferences("orb", Context.MODE_PRIVATE).getBoolean(
                "spotify_enabled",
                context.getSharedPreferences("orb", Context.MODE_PRIVATE).contains("address"),
            )

        fun setSpotifyEnabled(context: Context, enabled: Boolean) {
            context.getSharedPreferences("orb", Context.MODE_PRIVATE).edit().putBoolean("spotify_enabled", enabled).apply()
            if (_status.value.running) {
                context.startService(Intent(context, BridgeService::class.java).setAction(ACTION_SPOTIFY))
            }
        }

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
