package com.statusorb.app

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.ParcelUuid
import android.util.Log
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.coroutines.withContext
import kotlinx.coroutines.NonCancellable
import org.json.JSONObject
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.SecureRandom
import kotlin.coroutines.coroutineContext
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

/**
 * GATT client for the StatusOrb display. Scans for the StatusOrb service, connects, and reconnects
 * forever until [stop]. All GATT operations are serialised through [op] as Android requires.
 */
@SuppressLint("MissingPermission") // callers check BLUETOOTH_SCAN / BLUETOOTH_CONNECT before start()
class BleLink(
    private val context: Context,
    private val scope: CoroutineScope,
    private val listener: Listener,
) {
    interface Listener {
        fun onLinkState(state: State)
        fun onReady()
        fun onDeviceEvent(event: JSONObject)
    }

    enum class State { IDLE, SCANNING, CONNECTING, READY }

    var state = State.IDLE
        private set

    private val adapter = context.getSystemService(BluetoothManager::class.java)?.adapter
    private var job: Job? = null
    private var gatt: BluetoothGatt? = null
    private var ctrlChar: BluetoothGattCharacteristic? = null
    private var imageChar: BluetoothGattCharacteristic? = null
    private var otaChar: BluetoothGattCharacteristic? = null
    @Volatile private var mtu = 23

    private val opMutex = Mutex()
    @Volatile private var pendingOp: CompletableDeferred<Int>? = null
    @Volatile private var connectedSignal: CompletableDeferred<Unit>? = null
    @Volatile private var disconnectedSignal: CompletableDeferred<Unit>? = null

    /** Latest image ack from the device: (image id, bytes received). */
    private val imageAck = MutableStateFlow(-1 to 0)
    private data class OtaReply(val id: Int, val state: String, val received: Int, val error: String)
    private val otaReply = MutableStateFlow<OtaReply?>(null)

    suspend fun sendFirmware(image: ByteArray, progress: (Int) -> Unit) {
        val g = gatt ?: throw IOException("Orb disconnected")
        val ch = otaChar ?: throw IOException("Orb needs a USB firmware update before OTA is available")
        if (mtu < 128) throw IOException("Bluetooth MTU is too small; reconnect the orb")
        val id = SecureRandom().nextInt(Int.MAX_VALUE - 1) + 1
        otaReply.value = null
        suspend fun frame(opcode: Int, value: Int, data: ByteArray = byteArrayOf()): OtaReply {
            if (gatt !== g || !isReady) throw IOException("Orb disconnected during update")
            val bytes = ByteBuffer.allocate(9 + data.size).order(ByteOrder.LITTLE_ENDIAN)
                .put(opcode.toByte()).putInt(id).putInt(value).put(data).array()
            val status = op { write(g, ch, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) }
            if (status != BluetoothGatt.GATT_SUCCESS) throw IOException("Firmware write rejected: $status")
            val expected = when (opcode) { 1 -> "ready"; 2 -> "data"; else -> "verified" }
            val received = if (opcode == 2) value + data.size else if (opcode == 1) 0 else image.size
            val result = withTimeoutOrNull(30_000) {
                otaReply.first { it?.id == id && (it.state == "error" ||
                    (it.state == expected && it.received == received)) }
            } ?: throw IOException("No firmware acknowledgement; reconnect and check the orb version before retrying")
            if (result.state == "error") throw IOException("Orb rejected firmware: ${result.error}")
            return result
        }
        var verified = false
        try {
            frame(1, image.size)
            var offset = 0
            while (offset < image.size) {
                val count = minOf((mtu - 3).coerceAtMost(512) - 9, image.size - offset)
                frame(2, offset, image.copyOfRange(offset, offset + count))
                offset += count
                progress(offset * 100 / image.size)
            }
            frame(3, image.size)
            verified = true
        } finally {
            if (!verified && gatt === g && isReady) {
                withContext(NonCancellable) {
                    try {
                        withTimeoutOrNull(2000) {
                            val abort = ByteBuffer.allocate(9).order(ByteOrder.LITTLE_ENDIAN)
                                .put(4.toByte()).putInt(id).putInt(0).array()
                            val status = op { write(g, ch, abort, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) }
                            if (status != BluetoothGatt.GATT_SUCCESS) Log.w(TAG, "OTA abort rejected: $status")
                        } ?: Log.w(TAG, "OTA abort timed out; orb will discard the transfer")
                    } catch (e: IOException) {
                        Log.w(TAG, "OTA abort failed; orb will discard the transfer", e)
                    }
                }
            }
        }
    }

    fun start() {
        if (job?.isActive == true) return
        job = scope.launch { runLoop() }
    }

    fun stop() {
        job?.cancel()
        job = null
        closeGatt()
        setState(State.IDLE)
    }

    suspend fun restart() {
        job?.cancelAndJoin()
        job = null
        closeGatt()
        setState(State.IDLE)
        start()
    }

    val isReady get() = state == State.READY
    val connectedAddress: String? get() = gatt?.device?.address

    suspend fun sendCtrl(bytes: ByteArray) {
        val g = gatt ?: throw IOException("not connected")
        val ch = ctrlChar ?: throw IOException("not connected")
        val status = op { write(g, ch, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) }
        if (status != BluetoothGatt.GATT_SUCCESS) throw IOException("CTRL write failed: $status")
    }

    /**
     * Announces and streams a cover. Returns false if aborted because [isStale] turned true or the
     * device stopped acknowledging.
     */
    suspend fun sendImage(id: Int, jpeg: ByteArray, isStale: () -> Boolean): Boolean {
        sendCtrl(Protocol.image(id, jpeg.size))
        val g = gatt ?: throw IOException("not connected")
        val ch = imageChar ?: throw IOException("not connected")
        val chunk = (mtu - 3).coerceIn(20, 512)
        var offset = 0
        while (offset < jpeg.size) {
            if (isStale()) return false
            val n = minOf(chunk, jpeg.size - offset)
            val inWindow = withTimeoutOrNull(ACK_TIMEOUT_MS) {
                imageAck.first { (ackId, received) ->
                    val acked = if (ackId == id) received else 0
                    offset + n - acked <= Protocol.WINDOW_BYTES
                }
            }
            if (inWindow == null) {
                Log.w(TAG, "image $id: no ack from device, aborting at $offset/${jpeg.size}")
                return false
            }
            val part = jpeg.copyOfRange(offset, offset + n)
            op { write(g, ch, part, BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE) }
            offset += n
        }
        return true
    }

    // ---------------------------------------------------------------- connection loop

    private suspend fun runLoop() {
        while (coroutineContext.isActive) {
            try {
                val device = withTimeoutOrNull(SCAN_TIMEOUT_MS) { scan() }
                if (device != null) session(device)
            } catch (e: IOException) {
                Log.w(TAG, "link: ${e.message}")
            } catch (e: SecurityException) {
                Log.w(TAG, "missing Bluetooth permission", e)
            } finally {
                closeGatt()
            }
            if (coroutineContext.isActive) {
                setState(State.SCANNING)
                delay(RETRY_DELAY_MS)
            }
        }
    }

    private suspend fun scan(): BluetoothDevice {
        setState(State.SCANNING)
        val address = context.getSharedPreferences("orb", Context.MODE_PRIVATE).getString("address", null)
            ?: throw IOException("Choose a StatusOrb in the app first")
        val bluetooth = adapter?.takeIf { it.isEnabled } ?: throw IOException("Bluetooth is off")
        if (bluetooth.bondedDevices.none { it.address == address }) {
            throw IOException("Choose a paired StatusOrb in the app first")
        }
        val scanner = bluetooth.bluetoothLeScanner ?: throw IOException("Bluetooth scanner is unavailable")
        return suspendCancellableCoroutine { cont ->
            val callback = object : ScanCallback() {
                override fun onScanResult(callbackType: Int, result: ScanResult) {
                    runCatching { scanner.stopScan(this) }
                    if (cont.isActive) cont.resume(result.device)
                }

                override fun onScanFailed(errorCode: Int) {
                    if (cont.isActive) cont.resumeWithException(IOException("scan failed: $errorCode"))
                }
            }
            val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(Protocol.SERVICE)).setDeviceAddress(address).build()
            val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
            scanner.startScan(listOf(filter), settings, callback)
            cont.invokeOnCancellation { runCatching { scanner.stopScan(callback) } }
        }
    }

    private suspend fun session(device: BluetoothDevice) {
        setState(State.CONNECTING)
        val connected = CompletableDeferred<Unit>()
        val disconnected = CompletableDeferred<Unit>()
        connectedSignal = connected
        disconnectedSignal = disconnected
        mtu = 23
        val g = device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
            ?: throw IOException("connectGatt failed")
        gatt = g
        withTimeoutOrNull(CONNECT_TIMEOUT_MS) { connected.await() } ?: throw IOException("connect timeout")

        g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
        // Some stacks negotiate the MTU themselves and never call back; that is fine.
        runCatching { op { g.requestMtu(517) } }
        if (op { g.discoverServices() } != BluetoothGatt.GATT_SUCCESS) throw IOException("discovery failed")

        val service = g.getService(Protocol.SERVICE) ?: throw IOException("StatusOrb service missing")
        val ctrl = service.getCharacteristic(Protocol.CTRL)
        val image = service.getCharacteristic(Protocol.IMAGE)
        val event = service.getCharacteristic(Protocol.EVENT)
        if (ctrl == null || image == null || event == null) throw IOException("characteristics missing")
        ctrlChar = ctrl
        imageChar = image
        otaChar = service.getCharacteristic(Protocol.OTA)

        if (op(PAIRING_TIMEOUT_MS) { g.readCharacteristic(event) } != BluetoothGatt.GATT_SUCCESS)
            throw IOException("Bluetooth pairing failed")
        g.setCharacteristicNotification(event, true)
        val cccd = event.getDescriptor(Protocol.CCCD) ?: throw IOException("CCCD missing")
        val status = op { writeDescriptor(g, cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) }
        if (status != BluetoothGatt.GATT_SUCCESS) throw IOException("subscribe failed: $status")

        Log.i(TAG, "connected to ${device.address}, MTU $mtu")
        setState(State.READY)
        listener.onReady()
        disconnected.await()
        Log.i(TAG, "disconnected")
    }

    private fun closeGatt() {
        val g = gatt ?: return
        gatt = null
        ctrlChar = null
        imageChar = null
        otaChar = null
        runCatching {
            g.disconnect()
            g.close()
        }
        pendingOp?.completeExceptionally(IOException("closed"))
    }

    private fun setState(s: State) {
        if (state == s) return
        state = s
        listener.onLinkState(s)
    }

    // ---------------------------------------------------------------- GATT plumbing

    private suspend fun op(timeout: Long = OP_TIMEOUT_MS, start: suspend () -> Boolean): Int = opMutex.withLock {
        val d = CompletableDeferred<Int>()
        pendingOp = d
        try {
            if (!start()) throw IOException("GATT operation rejected")
            withTimeoutOrNull(timeout) { d.await() } ?: throw IOException("GATT operation timed out")
        } finally {
            pendingOp = null
        }
    }

    private suspend fun write(g: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray, type: Int): Boolean {
        repeat(BUSY_RETRIES) {
            val ok = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                when (g.writeCharacteristic(ch, value, type)) {
                    BluetoothStatusCodes.SUCCESS -> true
                    BluetoothStatusCodes.ERROR_GATT_WRITE_REQUEST_BUSY -> null
                    else -> false
                }
            } else {
                @Suppress("DEPRECATION")
                ch.writeType = type
                @Suppress("DEPRECATION")
                ch.value = value
                @Suppress("DEPRECATION")
                if (g.writeCharacteristic(ch)) true else null
            }
            if (ok != null) return ok
            delay(5)
        }
        return false
    }

    private fun writeDescriptor(g: BluetoothGatt, d: BluetoothGattDescriptor, value: ByteArray): Boolean =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            g.writeDescriptor(d, value) == BluetoothStatusCodes.SUCCESS
        } else {
            @Suppress("DEPRECATION")
            d.value = value
            @Suppress("DEPRECATION")
            g.writeDescriptor(d)
        }

    private fun onNotification(value: ByteArray) {
        val event = runCatching { JSONObject(String(value)) }.getOrNull() ?: return
        if (event.optString("type") == "ack") {
            imageAck.value = event.optInt("id") to event.optInt("received")
            return
        }
        if (event.optString("type") == "ota") {
            otaReply.value = OtaReply(event.optInt("id"), event.optString("state"),
                event.optInt("received"), event.optString("error"))
            return
        }
        scope.launch { listener.onDeviceEvent(event) }
    }

    private val gattCallback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(gatt: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                connectedSignal?.complete(Unit)
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                val e = IOException("disconnected (status $status)")
                connectedSignal?.completeExceptionally(e)
                pendingOp?.completeExceptionally(e)
                disconnectedSignal?.complete(Unit)
            }
        }

        override fun onMtuChanged(gatt: BluetoothGatt, mtu: Int, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) this@BleLink.mtu = mtu
            pendingOp?.complete(status)
        }

        override fun onServicesDiscovered(gatt: BluetoothGatt, status: Int) {
            pendingOp?.complete(status)
        }

        override fun onDescriptorWrite(gatt: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
            pendingOp?.complete(status)
        }

        override fun onCharacteristicWrite(gatt: BluetoothGatt, ch: BluetoothGattCharacteristic, status: Int) {
            pendingOp?.complete(status)
        }

        override fun onCharacteristicRead(gatt: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray, status: Int) {
            pendingOp?.complete(status)
        }

        @Deprecated("Used below Android 13")
        override fun onCharacteristicRead(gatt: BluetoothGatt, ch: BluetoothGattCharacteristic, status: Int) {
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) pendingOp?.complete(status)
        }

        override fun onCharacteristicChanged(gatt: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray) {
            onNotification(value)
        }

        @Deprecated("Used below Android 13")
        override fun onCharacteristicChanged(gatt: BluetoothGatt, ch: BluetoothGattCharacteristic) {
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) {
                @Suppress("DEPRECATION")
                onNotification(ch.value ?: return)
            }
        }
    }

    companion object {
        private const val TAG = "BleLink"
        private const val SCAN_TIMEOUT_MS = 30_000L
        private const val CONNECT_TIMEOUT_MS = 15_000L
        private const val OP_TIMEOUT_MS = 5_000L
        private const val PAIRING_TIMEOUT_MS = 90_000L
        private const val ACK_TIMEOUT_MS = 5_000L
        private const val RETRY_DELAY_MS = 3_000L
        private const val BUSY_RETRIES = 50
    }
}
