package com.statusorb.app

import android.Manifest
import android.animation.ValueAnimator
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothManager
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.view.animation.AccelerateDecelerateInterpolator
import android.view.View
import android.widget.ImageView
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.content.edit
import androidx.core.graphics.ColorUtils
import androidx.core.widget.TextViewCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import com.google.android.material.button.MaterialButton
import com.google.android.material.materialswitch.MaterialSwitch
import com.spotify.android.appremote.api.SpotifyAppRemote
import com.spotify.sdk.android.auth.AuthorizationClient
import com.spotify.sdk.android.auth.AuthorizationRequest
import com.spotify.sdk.android.auth.AuthorizationResponse
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch

class MainActivity : AppCompatActivity() {

    private lateinit var cover: ImageView
    private lateinit var track: TextView
    private lateinit var spotifyLight: TextView
    private lateinit var spotifyDetail: TextView
    private lateinit var displayLight: TextView
    private lateinit var displayDetail: TextView
    private lateinit var border: MaterialButton
    private lateinit var toggle: MaterialButton
    private lateinit var pulseSwitch: MaterialSwitch
    private lateinit var flipSwitch: MaterialSwitch
    private lateinit var minus: MaterialButton
    private lateinit var plus: MaterialButton
    private lateinit var minutesValue: TextView
    private lateinit var countdown: TextView
    private lateinit var countdownColor: ColorStateList
    private lateinit var pomoStart: MaterialButton
    private lateinit var pomoReset: MaterialButton
    private var minutes = 25
    private var ringColor = R.color.border_unknown

    /** Mirrors the display ring pulse (900 ms each way, down to ~20% opacity). */
    private val pulse = ValueAnimator.ofInt(255, 51).apply {
        duration = 900
        repeatMode = ValueAnimator.REVERSE
        repeatCount = ValueAnimator.INFINITE
        interpolator = AccelerateDecelerateInterpolator()
        addUpdateListener {
            val color = ContextCompat.getColor(this@MainActivity, ringColor)
            border.strokeColor = ColorStateList.valueOf(ColorUtils.setAlphaComponent(color, it.animatedValue as Int))
        }
    }

    /** Spotify-installed authorization flow: the Spotify app shows the consent screen (no browser). */
    private val authLauncher = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val response = AuthorizationClient.getResponse(result.resultCode, result.data)
        val message = when (response.type) {
            AuthorizationResponse.Type.TOKEN -> "Spotify authorized"
            AuthorizationResponse.Type.ERROR -> "Authorization failed: ${response.error}"
            else -> "Authorization cancelled"
        }
        Toast.makeText(this, message, Toast.LENGTH_LONG).show()
    }

    private val permissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { grants ->
            if (requiredPermissions().all { grants[it] == true || isGranted(it) }) {
                startBridge()
            } else {
                Toast.makeText(this, R.string.permissions_denied, Toast.LENGTH_LONG).show()
            }
        }

    private val enableBluetoothLauncher =
        registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
            // Start either way; the BLE link keeps retrying until Bluetooth is switched on.
            BridgeService.start(this)
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        cover = findViewById(R.id.cover)
        track = findViewById(R.id.track)
        spotifyLight = findViewById(R.id.spotify_light)
        spotifyDetail = findViewById(R.id.spotify_detail)
        displayLight = findViewById(R.id.display_light)
        displayDetail = findViewById(R.id.display_detail)
        border = findViewById(R.id.border)
        toggle = findViewById(R.id.toggle)
        pulseSwitch = findViewById(R.id.pulse_switch)
        flipSwitch = findViewById(R.id.flip_switch)
        minus = findViewById(R.id.minus)
        plus = findViewById(R.id.plus)
        minutesValue = findViewById(R.id.minutes_value)
        countdown = findViewById(R.id.countdown)
        countdownColor = countdown.textColors
        pomoStart = findViewById(R.id.pomo_start)
        pomoReset = findViewById(R.id.pomo_reset)
        minutes = getPreferences(MODE_PRIVATE).getInt("pomo_minutes", 25).coerceIn(1, 180)
        CalendarController.initialize(this)

        findViewById<MaterialButton>(R.id.authorize).setOnClickListener { authorize() }
        findViewById<MaterialButton>(R.id.calendar_auth).setOnClickListener {
            if (CalendarController.status.value.signedIn) CalendarController.signOut()
            else CalendarController.signIn(this)
        }
        findViewById<MaterialSwitch>(R.id.calendar_auto).setOnClickListener {
            CalendarController.setAuto((it as MaterialSwitch).isChecked)
        }
        findViewById<MaterialButton>(R.id.calendar_resume).setOnClickListener { CalendarController.resume() }
        toggle.setOnClickListener {
            if (BridgeService.status.value.running) BridgeService.stop(this) else requestPermissionsAndStart()
        }
        border.setOnClickListener {
            val next = if (BridgeService.status.value.border == "green") "red" else "green"
            BridgeService.setBorder(this, next)
        }

        pulseSwitch.setOnClickListener {
            val requested = pulseSwitch.isChecked
            pulseSwitch.isChecked = BridgeService.status.value.pulse == true
            BridgeService.setPulse(this, requested)
        }
        flipSwitch.setOnClickListener {
            val requested = flipSwitch.isChecked
            flipSwitch.isChecked = BridgeService.status.value.flip == true
            BridgeService.setFlip(this, requested)
        }
        minus.setOnClickListener { changeMinutes(-1) }
        plus.setOnClickListener { changeMinutes(1) }
        pomoStart.setOnClickListener {
            when (BridgeService.status.value.pomo?.state) {
                "running" -> BridgeService.pomo(this, "pause")
                "paused" -> BridgeService.pomo(this, "start")
                "idle", "done" -> BridgeService.pomo(this, "start", minutes)
            }
        }
        pomoReset.setOnClickListener { BridgeService.pomo(this, "reset") }

        lifecycleScope.launch {
            repeatOnLifecycle(Lifecycle.State.STARTED) {
                launch { BridgeService.status.collect { render(it) } }
                launch { CalendarController.status.collect { renderCalendar(it) } }
                launch {
                    while (isActive) {
                        renderCountdown(BridgeService.status.value.pomo)
                        delay(1_000)
                    }
                }
            }
        }
    }

    private fun renderCalendar(s: CalendarStatus) {
        val auth = findViewById<MaterialButton>(R.id.calendar_auth)
        auth.isEnabled = s.initialized && !s.signingIn
        auth.setText(if (s.signedIn) R.string.calendar_sign_out else R.string.calendar_sign_in)
        findViewById<TextView>(R.id.calendar_status).text = when (s.busy) {
            true -> getString(R.string.calendar_busy)
            false -> getString(R.string.calendar_available)
            null -> if (s.signedIn) getString(R.string.calendar_signed_in, s.account) else getString(R.string.calendar_not_signed_in)
        }
        findViewById<TextView>(R.id.calendar_info).text = s.info
        findViewById<MaterialSwitch>(R.id.calendar_auto).apply {
            isEnabled = s.signedIn && !s.signingIn
            isChecked = s.auto
        }
        findViewById<MaterialButton>(R.id.calendar_resume).visibility =
            if (s.override && s.auto && s.signedIn) View.VISIBLE else View.GONE
    }

    private fun render(s: BridgeStatus) {
        toggle.setText(if (s.running) R.string.stop_bridge else R.string.start_bridge)
        track.text = s.track.ifEmpty { "—" }
        if (s.cover != null) cover.setImageBitmap(s.cover) else cover.setImageDrawable(null)

        setLight(spotifyLight, s.running, s.spotifyConnected)
        spotifyDetail.text = s.spotify
        setLight(displayLight, s.running, s.displayConnected)
        displayDetail.text = buildString {
            append(s.display)
            s.firmware?.takeIf { it.isNotEmpty() }?.let { append(" · fw ").append(it) }
        }
        renderBorder(s.border?.takeIf { s.displayConnected }, s.pulse == true)
        pulseSwitch.isEnabled = s.displayConnected && s.pulse != null
        pulseSwitch.isChecked = s.pulse == true
        flipSwitch.isEnabled = s.displayConnected && s.flip != null
        flipSwitch.isChecked = s.flip == true
        val pomo = s.pomo?.takeIf { s.displayConnected }
        minus.isEnabled = pomo != null && minutes > 1
        plus.isEnabled = pomo != null && minutes < 180
        minutesValue.text = getString(R.string.minutes_value, minutes)
        pomoStart.isEnabled = pomo?.state in listOf("idle", "running", "paused", "done")
        pomoReset.isEnabled = pomo != null
        pomoStart.setText(when (pomo?.state) {
            "running" -> R.string.pomo_pause
            "paused" -> R.string.pomo_resume
            else -> R.string.pomo_start
        })
        renderCountdown(pomo)
    }

    /** Green when connected, amber while the bridge is still trying, grey when stopped. */
    private fun setLight(view: TextView, running: Boolean, connected: Boolean) {
        val color = when {
            connected -> R.color.light_on
            running -> R.color.light_busy
            else -> R.color.light_off
        }
        TextViewCompat.setCompoundDrawableTintList(view, ContextCompat.getColorStateList(this, color))
    }

    private fun renderBorder(color: String?, pulsing: Boolean) {
        val (ring, label) = when (color) {
            "red" -> R.color.border_red to R.string.border_red
            "green" -> R.color.border_green to R.string.border_green
            else -> R.color.border_unknown to R.string.border_unknown
        }
        border.isEnabled = color != null
        border.text = getString(label)
        border.setTextColor(ContextCompat.getColor(this, ring))
        border.contentDescription = getString(R.string.border_toggle_description, getString(label))
        ringColor = ring
        if (color != null && pulsing) {
            if (!pulse.isStarted) pulse.start()
        } else {
            pulse.cancel()
            border.strokeColor = ContextCompat.getColorStateList(this, ring)
        }
    }

    private fun changeMinutes(delta: Int) {
        minutes = (minutes + delta).coerceIn(1, 180)
        getPreferences(MODE_PRIVATE).edit { putInt("pomo_minutes", minutes) }
        render(BridgeService.status.value)
    }

    private fun renderCountdown(pomo: PomoStatus?) {
        if (pomo == null) {
            countdown.setText(R.string.border_unknown)
            countdown.setTextColor(countdownColor)
            return
        }
        val elapsed = if (pomo.state == "running") (SystemClock.elapsedRealtime() - pomo.receivedAt) / 1000 else 0
        val seconds = (if (pomo.state == "idle") pomo.durationSec.toLong() else pomo.remainingSec - elapsed)
            .coerceAtLeast(0)
        val time = getString(R.string.countdown, seconds / 60, seconds % 60)
        countdown.text = if (pomo.state == "done") getString(R.string.pomo_done, time) else time
        if (pomo.state == "done") countdown.setTextColor(ContextCompat.getColor(this, R.color.light_on))
        else countdown.setTextColor(countdownColor)
    }

    override fun onStop() {
        pulse.cancel()
        super.onStop()
    }

    private fun authorize() {
        if (BuildConfig.SPOTIFY_CLIENT_ID.isEmpty()) {
            Toast.makeText(this, R.string.missing_client_id, Toast.LENGTH_LONG).show()
            return
        }
        if (!SpotifyAppRemote.isSpotifyInstalled(this)) {
            Toast.makeText(this, R.string.spotify_missing, Toast.LENGTH_LONG).show()
            return
        }
        val request = AuthorizationRequest.Builder(
            BuildConfig.SPOTIFY_CLIENT_ID,
            AuthorizationResponse.Type.TOKEN,
            BuildConfig.SPOTIFY_REDIRECT_URI,
        )
            .setScopes(arrayOf("app-remote-control"))
            .build()
        authLauncher.launch(AuthorizationClient.createLoginActivityIntent(this, request))
    }

    private fun requiredPermissions(): List<String> =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            listOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            listOf(Manifest.permission.ACCESS_FINE_LOCATION)
        }

    private fun isGranted(permission: String) =
        ContextCompat.checkSelfPermission(this, permission) == PackageManager.PERMISSION_GRANTED

    private fun requestPermissionsAndStart() {
        val wanted = requiredPermissions().toMutableList()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) wanted += Manifest.permission.POST_NOTIFICATIONS
        val missing = wanted.filterNot(::isGranted)
        if (missing.isEmpty()) startBridge() else permissionLauncher.launch(missing.toTypedArray())
    }

    private fun startBridge() {
        if (!requiredPermissions().all(::isGranted)) return
        val adapter = getSystemService(BluetoothManager::class.java)?.adapter
        if (adapter != null && !adapter.isEnabled) {
            enableBluetoothLauncher.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE))
            return
        }
        BridgeService.start(this)
    }
}
