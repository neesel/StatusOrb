package com.statusorb.app

import android.Manifest
import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.provider.Settings
import android.view.animation.AccelerateDecelerateInterpolator
import android.view.View
import android.widget.ImageView
import android.widget.EditText
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.OnBackPressedCallback
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.content.edit
import androidx.core.graphics.ColorUtils
import androidx.core.widget.TextViewCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import com.google.android.material.button.MaterialButton
import com.google.android.material.dialog.MaterialAlertDialogBuilder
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
    private lateinit var orbName: EditText
    private var selectingOrb = false
    private var page = "main"
    private var setupStep = 0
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
            AuthorizationResponse.Type.TOKEN -> {
                BridgeService.setSpotifyEnabled(this, true)
                if (!BridgeService.status.value.running) requestPermissionsAndStart()
                render(BridgeService.status.value)
                "Spotify authorized"
            }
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
            if (getSystemService(BluetoothManager::class.java)?.adapter?.isEnabled == true) startBridge()
            else Toast.makeText(this, R.string.bluetooth_unavailable, Toast.LENGTH_LONG).show()
        }

    private val bluetoothSettingsLauncher =
        registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
            selectPairedOrb()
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
        orbName = findViewById(R.id.orb_name)
        minutes = getPreferences(MODE_PRIVATE).getInt("pomo_minutes", 25).coerceIn(1, 180)
        val orbPrefs = getSharedPreferences("orb", MODE_PRIVATE)
        if (!orbPrefs.contains("spotify_enabled")) {
            orbPrefs.edit { putBoolean("spotify_enabled", orbPrefs.contains("address")) }
        }
        CalendarController.initialize(this)

        page = savedInstanceState?.getString("page")
            ?: if (orbPrefs.getBoolean("setup_done", false)) "main" else "setup"
        setupStep = savedInstanceState?.getInt("setup_step") ?: 0
        findViewById<View>(R.id.open_settings).setOnClickListener {
            showPage(if (page == "settings") "main" else "settings")
        }
        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (page == "setup" && setupStep > 0) {
                    setupStep--
                    renderSetup()
                } else if (page != "main") showPage("main")
                else {
                    isEnabled = false
                    onBackPressedDispatcher.onBackPressed()
                }
            }
        })
        findViewById<MaterialButton>(R.id.run_setup).setOnClickListener {
            setupStep = 0
            showPage("setup")
        }
        findViewById<MaterialButton>(R.id.setup_back).setOnClickListener {
            if (setupStep > 0) { setupStep--; renderSetup() }
        }
        findViewById<MaterialButton>(R.id.setup_next).setOnClickListener {
            if (setupStep < 3) {
                setupStep++
                renderSetup()
            } else {
                orbPrefs.edit { putBoolean("setup_done", true) }
                showPage("main")
            }
        }
        findViewById<MaterialButton>(R.id.setup_later).setOnClickListener { showPage("main") }
        findViewById<MaterialButton>(R.id.setup_action).setOnClickListener {
            when (setupStep) {
                0 -> { selectingOrb = true; requestPermissionsAndStart() }
                1 -> if (!CalendarController.status.value.signedIn) CalendarController.signIn(this)
                2 -> if (!BridgeService.status.value.spotifyConnected) authorize()
            }
        }
        val changePomo = { view: View ->
            val requested = (view as MaterialSwitch).isChecked
            view.isChecked = BridgeService.status.value.pomoEnabled == true
            BridgeService.setPomoEnabled(this, requested)
        }
        findViewById<MaterialSwitch>(R.id.pomo_enabled).setOnClickListener(changePomo)
        findViewById<MaterialSwitch>(R.id.setup_pomo).setOnClickListener(changePomo)
        findViewById<MaterialButton>(R.id.authorize).setOnClickListener {
            if (BridgeService.spotifyEnabled(this)) {
                BridgeService.setSpotifyEnabled(this, false)
                render(BridgeService.status.value)
            } else authorize()
        }
        findViewById<MaterialButton>(R.id.choose_orb).setOnClickListener {
            selectingOrb = true
            requestPermissionsAndStart()
        }
        findViewById<MaterialButton>(R.id.save_orb_name).setOnClickListener {
            val name = orbName.text.toString().trim()
            if (!Protocol.validName(name)) {
                orbName.error = getString(R.string.orb_name_invalid)
            } else {
                orbName.clearFocus()
                BridgeService.setName(this, name)
            }
            findViewById<MaterialButton>(R.id.forget_other_pairings).setOnClickListener {
                MaterialAlertDialogBuilder(this)
                    .setTitle(R.string.forget_other_pairings)
                    .setMessage(R.string.forget_other_pairings_confirm)
                    .setNegativeButton(android.R.string.cancel, null)
                    .setPositiveButton(R.string.forget) { _, _ -> BridgeService.forgetOthers(this) }
                    .show()
            }
        }
        findViewById<MaterialButton>(R.id.calendar_auth).setOnClickListener {
            if (CalendarController.status.value.signedIn) CalendarController.signOut()
            else CalendarController.signIn(this)
        }
        findViewById<MaterialSwitch>(R.id.calendar_auto).setOnClickListener {
            CalendarController.setAuto((it as MaterialSwitch).isChecked)
        }
        findViewById<MaterialSwitch>(R.id.calendar_booking).setOnClickListener {
            CalendarController.setShowBooking((it as MaterialSwitch).isChecked)
        }
        findViewById<MaterialButton>(R.id.calendar_resume).setOnClickListener { CalendarController.resume() }
        toggle.setOnClickListener {
            if (BridgeService.status.value.running) BridgeService.stop(this) else {
                selectingOrb = false
                requestPermissionsAndStart()
            }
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
        showPage(page)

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
        findViewById<MaterialSwitch>(R.id.calendar_booking).apply {
            isEnabled = s.initialized
            isChecked = s.showBooking
        }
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
        renderSetup()
    }

    private fun render(s: BridgeStatus) {
        val heading = findViewById<TextView>(R.id.orb_heading)
        TextViewCompat.setCompoundDrawableTintList(
            heading, ContextCompat.getColorStateList(this, if (s.displayConnected) R.color.light_on else R.color.border_red),
        )
        heading.contentDescription = getString(if (s.displayConnected) R.string.orb_connected else R.string.orb_disconnected)
        findViewById<MaterialButton>(R.id.authorize).setText(
            if (BridgeService.spotifyEnabled(this)) R.string.disconnect_spotify else R.string.connect_spotify,
        )
        findViewById<TextView>(R.id.settings_versions).text =
            getString(R.string.versions, BuildConfig.VERSION_NAME, s.firmware ?: getString(R.string.version_unknown))
        findViewById<View>(R.id.pomo_controls).visibility = if (s.pomoEnabled == false) View.GONE else View.VISIBLE
        listOf(R.id.pomo_enabled, R.id.setup_pomo).forEach { id ->
            findViewById<MaterialSwitch>(id).apply {
                isEnabled = s.displayConnected && s.pomoEnabled != null
                isChecked = s.pomoEnabled == true
            }
        }
        orbName.isEnabled = s.displayConnected && s.nameStatus != "Saving…"
        findViewById<MaterialButton>(R.id.save_orb_name).isEnabled = orbName.isEnabled
        findViewById<TextView>(R.id.orb_name_status).text = s.nameStatus
        findViewById<TextView>(R.id.connected_devices).text = s.devices?.joinToString("\n") {
            if (it.self) getString(R.string.connected_device_self, it.name) else it.name
        } ?: getString(R.string.connected_devices_unavailable)
        findViewById<MaterialButton>(R.id.forget_other_pairings).isEnabled =
            s.displayConnected && s.devices != null && !s.forgettingOthers
        findViewById<TextView>(R.id.pairing_status).text = s.pairingStatus
        if (!orbName.hasFocus() && s.orbName != null && orbName.text.toString() != s.orbName) {
            orbName.setText(s.orbName)
        }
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
        renderSetup()
    }

    private fun showPage(value: String) {
        page = value
        findViewById<View>(R.id.main_page).visibility = if (page == "main") View.VISIBLE else View.GONE
        findViewById<View>(R.id.settings_page).visibility = if (page == "settings") View.VISIBLE else View.GONE
        findViewById<View>(R.id.setup_page).visibility = if (page == "setup") View.VISIBLE else View.GONE
        renderSetup()
    }

    private fun renderSetup() {
        if (page != "setup") return
        val bridge = BridgeService.status.value
        val calendar = CalendarController.status.value
        val titles = listOf(R.string.setup_step_1, R.string.setup_step_2, R.string.setup_step_3, R.string.setup_step_4)
        val descriptions = listOf(R.string.setup_step_1_detail, R.string.setup_step_2_detail,
            R.string.setup_step_3_detail, R.string.setup_step_4_detail)
        findViewById<TextView>(R.id.setup_title).setText(titles[setupStep])
        findViewById<TextView>(R.id.setup_description).setText(descriptions[setupStep])
        val action = findViewById<MaterialButton>(R.id.setup_action)
        action.visibility = if (setupStep == 3) View.GONE else View.VISIBLE
        when (setupStep) {
            0 -> action.setText(R.string.open_bluetooth_settings)
            1 -> action.setText(if (calendar.signedIn) R.string.calendar_signed_in_action else R.string.calendar_sign_in)
            2 -> action.setText(if (bridge.spotifyConnected) R.string.spotify_enabled else R.string.connect_spotify)
        }
        action.isEnabled = when (setupStep) {
            1 -> calendar.initialized && !calendar.signingIn && !calendar.signedIn
            2 -> !bridge.spotifyConnected
            else -> true
        }
        findViewById<MaterialSwitch>(R.id.setup_pomo).visibility = if (setupStep == 3) View.VISIBLE else View.GONE
        findViewById<TextView>(R.id.setup_status).text = when (setupStep) {
            0 -> if (bridge.displayConnected) bridge.display else getString(R.string.setup_wait_orb)
            1 -> calendar.info
            2 -> bridge.spotify
            else -> if (bridge.pomoEnabled == null) getString(R.string.setup_pomo_unavailable) else ""
        }
        findViewById<MaterialButton>(R.id.setup_back).isEnabled = setupStep > 0
        findViewById<MaterialButton>(R.id.setup_next).apply {
            setText(if (setupStep == 3) R.string.finish else R.string.next)
            isEnabled = when (setupStep) {
                0 -> bridge.displayConnected
                1 -> calendar.signedIn
                3 -> bridge.pomoEnabled != null
                else -> true
            }
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putString("page", page)
        outState.putInt("setup_step", setupStep)
        super.onSaveInstanceState(outState)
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
        if (adapter == null) {
            Toast.makeText(this, R.string.bluetooth_unavailable, Toast.LENGTH_LONG).show()
            return
        }
        if (!adapter.isEnabled) {
            enableBluetoothLauncher.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE))
            return
        }
        val saved = getSharedPreferences("orb", MODE_PRIVATE).getString("address", null)
        if (selectingOrb || saved == null || !isBonded(adapter, saved)) {
            selectingOrb = false
            bluetoothSettingsLauncher.launch(Intent(Settings.ACTION_BLUETOOTH_SETTINGS))
            return
        }
        BridgeService.start(this)
    }

    @SuppressLint("MissingPermission")
    private fun isBonded(adapter: BluetoothAdapter, address: String): Boolean =
        adapter.bondedDevices.any { it.address == address }

    @SuppressLint("MissingPermission")
    private fun selectPairedOrb() {
        if (!requiredPermissions().all(::isGranted)) return
        val adapter = getSystemService(BluetoothManager::class.java)?.adapter ?: return
        val devices = adapter.bondedDevices
            .filter { it.name?.startsWith("StatusOrb", ignoreCase = true) == true }
            .sortedBy { it.name }
        if (devices.isEmpty()) {
            Toast.makeText(this, R.string.no_paired_orb, Toast.LENGTH_LONG).show()
            return
        }
        fun select(device: BluetoothDevice) {
            getSharedPreferences("orb", MODE_PRIVATE).edit { putString("address", device.address) }
            BridgeService.switchOrb(this)
        }
        if (devices.size == 1) select(devices.single())
        else MaterialAlertDialogBuilder(this)
            .setTitle(R.string.paired_orbs)
            .setItems(devices.map { "${it.name} (${it.address})" }.toTypedArray()) { _, which -> select(devices[which]) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }
}
