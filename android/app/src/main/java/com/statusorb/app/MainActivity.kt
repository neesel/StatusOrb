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
import android.widget.LinearLayout
import android.widget.NumberPicker
import android.widget.ProgressBar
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
    private var renderedPairings: List<PairedDevice>? = null
    private var renderedPairingsBusy = false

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
        findViewById<MaterialButton>(R.id.check_firmware).setOnClickListener {
            BridgeService.checkFirmware(this)
        }
        findViewById<MaterialButton>(R.id.install_firmware).setOnClickListener {
            val version = BridgeService.status.value.updateVersion ?: return@setOnClickListener
            MaterialAlertDialogBuilder(this)
                .setTitle(R.string.firmware_install)
                .setMessage(getString(R.string.firmware_confirm, version))
                .setNegativeButton(android.R.string.cancel, null)
                .setPositiveButton(R.string.firmware_install) { _, _ -> BridgeService.installFirmware(this) }
                .show()
        }
        listOf(R.id.face_previous to -1, R.id.face_next to 1).forEach { (id, direction) ->
            findViewById<MaterialButton>(id).setOnClickListener {
                val state = BridgeService.status.value
                state.face?.let { face ->
                    BridgeService.setFace(this, OrbFace.adjacent(face, direction, state.pomoEnabled != false))
                }
            }
        }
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
        listOf(R.id.focus_duration, R.id.short_duration, R.id.long_duration).forEachIndexed { index, id ->
            findViewById<MaterialButton>(id).setOnClickListener { editDuration(index) }
        }
        pomoStart.setOnClickListener {
            when (BridgeService.status.value.pomo?.state) {
                "running" -> BridgeService.pomo(this, "pause")
                "paused" -> BridgeService.pomo(this, "start")
                "idle", "done" -> BridgeService.pomo(this, "start",
                    if (BridgeService.status.value.pomo?.phase == null) minutes else null)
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

    private fun faceLabel(face: OrbFace): String = getString(when (face) {
        OrbFace.COLOR -> R.string.face_color
        OrbFace.MUSIC -> R.string.face_music
        OrbFace.POMO -> R.string.pomodoro
        OrbFace.CLOCK -> R.string.face_clock
        OrbFace.ORBIT -> R.string.face_orbit
        OrbFace.RADIAL -> R.string.face_radial
    })

    private fun render(s: BridgeStatus) {
        val face = s.face?.takeIf { s.displayConnected }
        listOf(R.id.face_previous, R.id.face_next).forEach { id ->
            findViewById<MaterialButton>(id).isEnabled =
                s.displayConnected && s.facesSupported && !s.facePending && face != null
        }
        val label = face?.let(::faceLabel) ?: getString(
            if (s.displayConnected) R.string.face_unknown else R.string.border_unknown,
        )
        findViewById<TextView>(R.id.face_label).text = label
        findViewById<ImageView>(R.id.face_preview).apply {
            val background = if (face == OrbFace.COLOR) when (s.border) {
                "red" -> R.color.border_red
                "green" -> R.color.border_green
                else -> R.color.coin_face
            } else R.color.coin_face
            backgroundTintList = ContextCompat.getColorStateList(this@MainActivity, background)
            when (face) {
                OrbFace.MUSIC -> setImageBitmap(s.cover)
                OrbFace.POMO -> setImageResource(R.drawable.face_preview_pomo)
                OrbFace.CLOCK -> setImageResource(R.drawable.face_preview_clock)
                OrbFace.ORBIT -> setImageResource(R.drawable.face_preview_bars)
                OrbFace.RADIAL -> setImageResource(R.drawable.face_preview_radial)
                else -> setImageDrawable(null)
            }
        }
        findViewById<TextView>(R.id.face_status).text = when {
            !s.displayConnected || !s.facesSupported -> getString(R.string.face_unavailable)
            face == null -> getString(R.string.face_unknown)
            else -> s.faceStatus
        }
        val heading = findViewById<TextView>(R.id.orb_heading)
        TextViewCompat.setCompoundDrawableTintList(
            heading, ContextCompat.getColorStateList(this, if (s.displayConnected) R.color.light_on else R.color.border_red),
        )
        heading.contentDescription = getString(if (s.displayConnected) R.string.orb_connected else R.string.orb_disconnected)
        findViewById<MaterialButton>(R.id.authorize).setText(
            if (BridgeService.spotifyEnabled(this)) R.string.disconnect_spotify else R.string.connect_spotify,
        )
        findViewById<TextView>(R.id.settings_versions).text =
            if (s.firmware != null && s.firmware != BuildConfig.VERSION_NAME)
                getString(R.string.firmware_mismatch, BuildConfig.VERSION_NAME, s.firmware)
            else getString(R.string.versions, BuildConfig.VERSION_NAME, s.firmware ?: getString(R.string.version_unknown))
        findViewById<TextView>(R.id.firmware_status).text = s.updateStatus.ifEmpty { getString(R.string.firmware_hint) }
        findViewById<MaterialButton>(R.id.check_firmware).isEnabled = s.running && !s.updateBusy
        findViewById<MaterialButton>(R.id.install_firmware).isEnabled =
            s.displayConnected && s.otaSupported && s.updateInstallable && !s.updateBusy
        findViewById<ProgressBar>(R.id.firmware_progress).apply {
            visibility = if (s.updateBusy) View.VISIBLE else View.GONE
            isIndeterminate = s.updateProgress == 0
            progress = s.updateProgress
        }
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
        findViewById<TextView>(R.id.connected_devices).text = if (s.pairings != null) "" else s.devices?.joinToString("\n") {
            if (it.self) getString(R.string.connected_device_self, it.name) else it.name
        } ?: getString(R.string.connected_devices_unavailable)
        findViewById<MaterialButton>(R.id.forget_other_pairings).isEnabled =
            s.displayConnected && s.devices != null && !s.forgettingOthers
        findViewById<TextView>(R.id.pairing_status).text = s.pairingStatus
        renderPairings(s)
        if (!orbName.hasFocus() && s.orbName != null && orbName.text.toString() != s.orbName) {
            orbName.setText(s.orbName)
        }
        toggle.setText(if (s.running) R.string.stop_bridge else R.string.start_bridge)
        toggle.isEnabled = !s.updateBusy
        findViewById<MaterialButton>(R.id.choose_orb).isEnabled = !s.updateBusy
        track.text = s.track.ifEmpty { "—" }
        if (s.cover != null) cover.setImageBitmap(s.cover) else cover.setImageDrawable(null)

        renderBorder(s.border?.takeIf { s.displayConnected }, s.pulse == true)
        border.contentDescription = getString(R.string.face_border_description, label, border.contentDescription)
        pulseSwitch.isEnabled = s.displayConnected && s.pulse != null
        pulseSwitch.isChecked = s.pulse == true
        flipSwitch.isEnabled = s.displayConnected && s.flip != null
        flipSwitch.isChecked = s.flip == true
        val pomo = s.pomo?.takeIf { s.displayConnected }
        findViewById<View>(R.id.legacy_minutes).visibility = if (pomo?.phase == null) View.VISIBLE else View.GONE
        findViewById<View>(R.id.pomo_durations).visibility = if (pomo?.phase != null) View.VISIBLE else View.GONE
        if (pomo?.phase != null) {
            val label = getString(when (pomo.phase) {
                "short_break" -> R.string.short_break
                "long_break" -> R.string.long_break
                else -> R.string.focus_block
            })
            findViewById<TextView>(R.id.pomo_phase).text = getString(
                if (pomo.state == "done") R.string.pomo_next_phase else R.string.pomo_current_phase, label, pomo.round)
            listOf(R.id.focus_duration, R.id.short_duration, R.id.long_duration).forEachIndexed { index, id ->
                findViewById<MaterialButton>(id).text = getString(
                    listOf(R.string.focus_minutes, R.string.short_minutes, R.string.long_minutes)[index],
                    listOf(pomo.focus, pomo.shortBreak, pomo.longBreak)[index])
            }
        }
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

    private fun renderBorder(color: String?, pulsing: Boolean) {
        val (ring, label) = when (color) {
            "red" -> R.color.border_red to R.string.border_red
            "green" -> R.color.border_green to R.string.border_green
            else -> R.color.border_unknown to R.string.border_unknown
        }
        border.isEnabled = color != null
        border.text = ""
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

    private fun editDuration(index: Int) {
        val pomo = BridgeService.status.value.pomo ?: return
        val values = listOf(pomo.focus, pomo.shortBreak, pomo.longBreak)
        val picker = NumberPicker(this).apply {
            minValue = 1
            maxValue = 180
            value = values[index].coerceIn(1, 180)
            wrapSelectorWheel = false
        }
        MaterialAlertDialogBuilder(this)
            .setTitle(listOf(R.string.focus_block, R.string.short_break, R.string.long_break)[index])
            .setView(picker)
            .setNegativeButton(android.R.string.cancel, null)
            .setPositiveButton(android.R.string.ok) { _, _ ->
                picker.clearFocus()
                val latest = BridgeService.status.value.pomo ?: return@setPositiveButton
                val updated = mutableListOf(latest.focus, latest.shortBreak, latest.longBreak)
                updated[index] = picker.value
                BridgeService.configurePomo(this, updated[0], updated[1], updated[2])
            }.show()
    }

    private fun renderPairings(status: BridgeStatus) {
        if (renderedPairings == status.pairings && renderedPairingsBusy == status.forgettingOthers) return
        renderedPairings = status.pairings
        renderedPairingsBusy = status.forgettingOthers
        val container = findViewById<LinearLayout>(R.id.paired_devices)
        container.removeAllViews()
        status.pairings?.forEach { device ->
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = android.view.Gravity.CENTER_VERTICAL
            }
            row.addView(TextView(this).apply {
                text = getString(if (device.connected) R.string.paired_device_connected else R.string.paired_device_saved,
                    if (device.self) getString(R.string.connected_device_self, device.name) else device.name)
                textSize = 16f
            }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            if (!device.self) row.addView(MaterialButton(this).apply {
                setText(R.string.forget_icon)
                contentDescription = getString(R.string.forget_device, device.name)
                textSize = 22f
                minWidth = 0
                minHeight = (48 * resources.displayMetrics.density).toInt()
                insetTop = 0
                insetBottom = 0
                setPadding(0, 0, 0, 0)
                isEnabled = !status.forgettingOthers
                setOnClickListener {
                    MaterialAlertDialogBuilder(this@MainActivity)
                        .setTitle(getString(R.string.forget_device, device.name))
                        .setMessage(R.string.forget_device_confirm)
                        .setNegativeButton(android.R.string.cancel, null)
                        .setPositiveButton(R.string.forget) { _, _ -> BridgeService.forgetDevice(this@MainActivity, device.key) }
                        .show()
                }
            }, LinearLayout.LayoutParams(
                (48 * resources.displayMetrics.density).toInt(),
                (48 * resources.displayMetrics.density).toInt(),
            ).apply { marginStart = (8 * resources.displayMetrics.density).toInt() })
            container.addView(row)
        }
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
        countdown.text = if (pomo.state == "done" && pomo.phase == null) getString(R.string.pomo_done, time) else time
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
        if (BridgeService.status.value.updateBusy) {
            Toast.makeText(this, R.string.firmware_wait, Toast.LENGTH_LONG).show()
            return
        }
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
