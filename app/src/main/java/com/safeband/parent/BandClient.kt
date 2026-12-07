package com.safeband.parent

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Build
import android.os.SystemClock
import android.util.Log
import androidx.core.content.ContextCompat
import androidx.core.content.IntentCompat
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.TimeoutCancellationException
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.withTimeoutOrNull
import java.util.UUID
import java.util.zip.CRC32

enum class Link { IDLE, CONNECTING, PAIRING, READY, LOST }

data class UploadProgress(val clipId: Int, val sent: Int, val total: Int)

data class BandState(
    val link: Link = Link.IDLE,
    val address: String? = null,
    val name: String? = null,
    val rssi: Int? = null,
    /** RSSI has stayed under the threshold for a few seconds: the child is moving away. */
    val weak: Boolean = false,
    val battery: Int? = null,
    val status: BandStatus? = null,
    val info: String? = null,
    val upload: UploadProgress? = null,
) {
    /** Firmware 0.2.0+ reports "audio=buzzer" in Info: no voice, only beep patterns. */
    val buzzer: Boolean
        get() = info?.split(';')?.any { it.trim() == "audio=buzzer" } == true
}

class BandError(message: String) : Exception(message)
private class PairingError(message: String) : Exception(message)

/**
 * The one Bluetooth LE link to the wristband (docs/BLE_PROTOCOL.md).
 * GATT operations are serialised through [op]; results come back as [state] and [events].
 */
@SuppressLint("MissingPermission")
object BandClient {
    private const val TAG = "SafeBand"
    private const val WEAK_HOLD_MS = 6000L

    private lateinit var app: Context
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main)

    private val _state = MutableStateFlow(BandState())
    val state: StateFlow<BandState> = _state.asStateFlow()

    private val _events = MutableSharedFlow<String>(extraBufferCapacity = 16)
    /** Short messages for the user (toasts). */
    val events: SharedFlow<String> = _events.asSharedFlow()

    private var gatt: BluetoothGatt? = null
    private var wantConnected = false
    private var mtu = 23
    private var setupJob: Job? = null
    private var rssiJob: Job? = null
    private var reconnectJob: Job? = null
    private var weakSince = 0L

    private val opMutex = Mutex()
    @Volatile private var pendingOp: CompletableDeferred<ByteArray?>? = null

    private class StatusWaiter(val opcode: Int, val deferred: CompletableDeferred<BandStatus>)
    @Volatile private var statusWaiter: StatusWaiter? = null
    @Volatile private var uploadError: BandStatus? = null
    @Volatile private var bondWaiter: CompletableDeferred<Int>? = null

    fun init(context: Context) {
        if (::app.isInitialized) return
        app = context.applicationContext
        ContextCompat.registerReceiver(
            app, bondReceiver, IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED),
            ContextCompat.RECEIVER_EXPORTED,
        )
        Prefs.bandAddress(app)?.let { a -> _state.update { it.copy(address = a, name = Prefs.bandName(app)) } }
    }

    fun adapter(): BluetoothAdapter? = app.getSystemService(BluetoothManager::class.java)?.adapter

    val hasSavedBand get() = Prefs.bandAddress(app) != null

    // ---------------------------------------------------------------- connection

    fun connect(address: String, name: String?) {
        Prefs.saveBand(app, address, name)
        wantConnected = true
        reconnectJob?.cancel()
        _state.update { it.copy(address = address, name = name ?: it.name, link = Link.CONNECTING) }
        open(autoConnect = false)
    }

    /** Connects to the remembered band, if any. Safe to call repeatedly. */
    fun connectSaved() {
        val address = Prefs.bandAddress(app) ?: return
        if (wantConnected && (gatt != null || reconnectJob?.isActive == true)) return
        wantConnected = true
        _state.update { it.copy(address = address, link = Link.CONNECTING) }
        open(autoConnect = false)
    }

    fun disconnect(forget: Boolean = false) {
        wantConnected = false
        reconnectJob?.cancel()
        closeGatt()
        _state.update { it.copy(link = Link.IDLE, rssi = null, weak = false, upload = null) }
        if (forget) {
            Prefs.clearBand(app)
            _state.value = BandState()
        }
    }

    private fun open(autoConnect: Boolean) {
        val address = _state.value.address ?: return
        val adapter = adapter()
        if (adapter == null || !adapter.isEnabled) {
            emit("شغّل البلوتوث في الهاتف")
            scheduleReconnect()
            return
        }
        closeGatt()
        weakSince = 0L
        val device = adapter.getRemoteDevice(address)
        Log.i(TAG, "connecting to $address (auto=$autoConnect)")
        gatt = device.connectGatt(app, autoConnect, callback, BluetoothDevice.TRANSPORT_LE)
    }

    private fun closeGatt() {
        setupJob?.cancel()
        rssiJob?.cancel()
        failPending("انقطع الاتصال بالسوار")
        gatt?.let {
            runCatching { it.disconnect() }
            runCatching { it.close() }
        }
        gatt = null
    }

    private fun scheduleReconnect() {
        reconnectJob?.cancel()
        reconnectJob = scope.launch {
            delay(1500)
            while (wantConnected && gatt == null) {
                if (adapter()?.isEnabled == true) {
                    // autoConnect = true: Android waits for the band to come back in range.
                    open(autoConnect = true)
                    break
                }
                delay(5000)
            }
        }
    }

    private fun onLinkChange(g: BluetoothGatt, status: Int, newState: Int) {
        if (g !== gatt) {
            runCatching { g.close() }
            return
        }
        Log.i(TAG, "link state=$newState status=$status")
        when (newState) {
            BluetoothProfile.STATE_CONNECTED -> {
                reconnectJob?.cancel()
                setupJob?.cancel()
                setupJob = scope.launch { setup(g) }
            }
            BluetoothProfile.STATE_DISCONNECTED -> {
                val wasUp = _state.value.link == Link.READY || _state.value.link == Link.LOST
                closeGatt()
                if (!wantConnected) {
                    _state.update { it.copy(link = Link.IDLE, rssi = null, weak = false, upload = null) }
                    return
                }
                _state.update {
                    it.copy(link = if (wasUp) Link.LOST else Link.CONNECTING, rssi = null, weak = false, upload = null)
                }
                scheduleReconnect()
            }
        }
    }

    private suspend fun setup(g: BluetoothGatt) {
        try {
            delay(600)
            mtu = 23
            runCatching { op { it.requestMtu(Protocol.MTU) } }
            op(15_000) { it.discoverServices() }
            val svc = g.getService(Protocol.SERVICE) ?: throw PairingError("هذا الجهاز ليس سوار SafeBand")
            if (g.device.bondState != BluetoothDevice.BOND_BONDED) {
                _state.update { it.copy(link = Link.PAIRING) }
                pair(g.device)
            }
            enableNotify(svc.getCharacteristic(Protocol.STATUS))
            g.getService(Protocol.BATTERY_SERVICE)?.getCharacteristic(Protocol.BATTERY_LEVEL)?.let { ch ->
                runCatching { enableNotify(ch) }
                runCatching { read(ch) }.getOrNull()?.firstOrNull()?.let { setBattery(it.toInt() and 0xFF) }
            }
            val info = runCatching { read(svc.getCharacteristic(Protocol.INFO))?.toString(Charsets.UTF_8) }.getOrNull()
            val name = runCatching { g.device.name }.getOrNull()
            if (name != null) Prefs.saveBand(app, g.device.address, name)
            weakSince = 0L
            _state.update { it.copy(link = Link.READY, info = info, name = name ?: it.name, weak = false) }
            runCatching { command(Protocol.CMD_GET_STATUS) }
            startRssi()
        } catch (e: CancellationException) {
            throw e
        } catch (e: PairingError) {
            emit(e.message ?: "فشل الاقتران")
            disconnect()
        } catch (e: Exception) {
            Log.w(TAG, "setup failed", e)
            emit("تعذر إعداد الاتصال: ${e.message}. إذا أعدت ضبط السوار فاحذف اقترانه من إعدادات البلوتوث ثم اربطه من جديد.")
            runCatching { g.disconnect() }
        }
    }

    private suspend fun pair(device: BluetoothDevice) {
        val w = CompletableDeferred<Int>()
        bondWaiter = w
        try {
            if (device.bondState == BluetoothDevice.BOND_NONE && !device.createBond()) {
                throw PairingError("تعذر بدء الاقتران")
            }
            val result = withTimeoutOrNull(90_000) { w.await() } ?: throw PairingError("انتهت مهلة الاقتران")
            if (result != BluetoothDevice.BOND_BONDED) {
                throw PairingError("فشل الاقتران. تأكد من إدخال رقم PIN الخاص بالسوار")
            }
        } finally {
            bondWaiter = null
        }
        delay(800)
    }

    private val bondReceiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            val dev = IntentCompat.getParcelableExtra(i, BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
            if (dev == null || dev.address != _state.value.address) return
            val st = i.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.ERROR)
            val prev = i.getIntExtra(BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, BluetoothDevice.ERROR)
            Log.i(TAG, "bond $prev -> $st")
            if (st == BluetoothDevice.BOND_BONDED) bondWaiter?.complete(st)
            if (st == BluetoothDevice.BOND_NONE && prev == BluetoothDevice.BOND_BONDING) bondWaiter?.complete(st)
        }
    }

    // ---------------------------------------------------------------- GATT plumbing

    private val callback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            scope.launch { onLinkChange(g, status, newState) }
        }

        override fun onMtuChanged(g: BluetoothGatt, newMtu: Int, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) mtu = newMtu
            complete(status, null)
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) = complete(status, null)

        override fun onCharacteristicWrite(g: BluetoothGatt, ch: BluetoothGattCharacteristic, status: Int) =
            complete(status, null)

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) =
            complete(status, null)

        @Deprecated("Deprecated in Java")
        override fun onCharacteristicRead(g: BluetoothGatt, ch: BluetoothGattCharacteristic, status: Int) {
            if (Build.VERSION.SDK_INT < 33) {
                @Suppress("DEPRECATION")
                complete(status, ch.value ?: ByteArray(0))
            }
        }

        override fun onCharacteristicRead(
            g: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray, status: Int,
        ) = complete(status, value)

        @Deprecated("Deprecated in Java")
        override fun onCharacteristicChanged(g: BluetoothGatt, ch: BluetoothGattCharacteristic) {
            if (Build.VERSION.SDK_INT < 33) {
                @Suppress("DEPRECATION")
                onNotify(ch.uuid, ch.value ?: ByteArray(0))
            }
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, ch: BluetoothGattCharacteristic, value: ByteArray) =
            onNotify(ch.uuid, value)

        override fun onReadRemoteRssi(g: BluetoothGatt, rssi: Int, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) onRssi(rssi)
            complete(status, null)
        }
    }

    private fun complete(status: Int, value: ByteArray?) {
        val p = pendingOp ?: return
        if (status == BluetoothGatt.GATT_SUCCESS) p.complete(value)
        else p.completeExceptionally(BandError("خطأ بلوتوث ($status)"))
    }

    private fun failPending(msg: String) {
        pendingOp?.completeExceptionally(BandError(msg))
        statusWaiter?.deferred?.completeExceptionally(BandError(msg))
        bondWaiter?.complete(BluetoothDevice.BOND_NONE)
    }

    /** Runs one GATT operation and waits for its callback. */
    private suspend fun op(timeoutMs: Long = 6000, start: (BluetoothGatt) -> Boolean): ByteArray? =
        opMutex.withLock {
            val g = gatt ?: throw BandError("السوار غير متصل")
            val d = CompletableDeferred<ByteArray?>()
            pendingOp = d
            try {
                if (!start(g)) throw BandError("تعذر إرسال الطلب إلى السوار")
                withTimeout(timeoutMs) { d.await() }
            } catch (e: TimeoutCancellationException) {
                throw BandError("السوار لم يرد")
            } finally {
                pendingOp = null
            }
        }

    private suspend fun enableNotify(ch: BluetoothGattCharacteristic?) {
        ch ?: throw BandError("خاصية بلوتوث مفقودة")
        val g = gatt ?: throw BandError("السوار غير متصل")
        g.setCharacteristicNotification(ch, true)
        val d = ch.getDescriptor(Protocol.CCCD) ?: return
        val v = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
        op { gg ->
            if (Build.VERSION.SDK_INT >= 33) {
                gg.writeDescriptor(d, v) == BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                d.value = v
                @Suppress("DEPRECATION")
                gg.writeDescriptor(d)
            }
        }
    }

    private suspend fun read(ch: BluetoothGattCharacteristic?): ByteArray? {
        ch ?: return null
        return op { it.readCharacteristic(ch) }
    }

    private suspend fun write(uuid: UUID, data: ByteArray) {
        val ch = gatt?.getService(Protocol.SERVICE)?.getCharacteristic(uuid)
            ?: throw BandError("السوار غير متصل")
        val type = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        op { g ->
            if (Build.VERSION.SDK_INT >= 33) {
                g.writeCharacteristic(ch, data, type) == BluetoothStatusCodes.SUCCESS
            } else {
                ch.writeType = type
                @Suppress("DEPRECATION")
                ch.value = data
                @Suppress("DEPRECATION")
                g.writeCharacteristic(ch)
            }
        }
    }

    /** Writes [data] and waits for the Status notification answering [opcode]. */
    private suspend fun writeAndAwaitStatus(uuid: UUID, opcode: Int, data: ByteArray, timeoutMs: Long = 5000): BandStatus {
        val w = StatusWaiter(opcode, CompletableDeferred())
        statusWaiter = w
        try {
            write(uuid, data)
            return withTimeoutOrNull(timeoutMs) { w.deferred.await() } ?: throw BandError("السوار لم يرد")
        } finally {
            if (statusWaiter === w) statusWaiter = null
        }
    }

    private suspend fun command(vararg bytes: Int): BandStatus =
        writeAndAwaitStatus(Protocol.COMMAND, bytes[0], ByteArray(bytes.size) { bytes[it].toByte() })

    private fun onNotify(uuid: UUID, value: ByteArray) {
        when (uuid) {
            Protocol.STATUS -> {
                val st = BandStatus.parse(value) ?: return
                _state.update { it.copy(status = st, battery = st.battery ?: it.battery) }
                if (st.lastOpcode == (Protocol.UPLOAD_FLAG or Protocol.UP_DATA) && st.lastResult != Protocol.RESULT_OK) {
                    uploadError = st
                }
                statusWaiter?.let { w -> if (w.opcode == st.lastOpcode) w.deferred.complete(st) }
            }
            Protocol.BATTERY_LEVEL -> value.firstOrNull()?.let { setBattery(it.toInt() and 0xFF) }
        }
    }

    private fun setBattery(pct: Int) {
        if (pct in 0..100) _state.update { it.copy(battery = pct) }
    }

    private fun startRssi() {
        rssiJob?.cancel()
        rssiJob = scope.launch {
            while (isActive) {
                delay(2000)
                if (_state.value.upload == null) {
                    try {
                        op { it.readRemoteRssi() }
                    } catch (e: CancellationException) {
                        throw e
                    } catch (_: Exception) {
                    }
                }
            }
        }
    }

    private fun onRssi(rssi: Int) {
        val now = SystemClock.elapsedRealtime()
        if (rssi < Prefs.rssiThreshold(app)) {
            if (weakSince == 0L) weakSince = now
        } else {
            weakSince = 0L
        }
        val weak = weakSince != 0L && now - weakSince >= WEAK_HOLD_MS
        _state.update { it.copy(rssi = rssi, weak = weak) }
    }

    private fun emit(msg: String) {
        _events.tryEmit(msg)
    }

    // ---------------------------------------------------------------- actions

    private fun act(block: suspend () -> Unit) = scope.launch {
        try {
            if (_state.value.link != Link.READY) throw BandError("السوار غير متصل")
            block()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            emit(e.message ?: "حدث خطأ")
        }
    }

    private fun report(s: BandStatus, okMessage: String? = null) {
        if (s.lastResult != Protocol.RESULT_OK) emit(Protocol.resultText(s.lastResult))
        else if (okMessage != null) emit(okMessage)
    }

    fun play(id: Int) = act { report(command(Protocol.CMD_PLAY, id)) }
    fun stop() = act { report(command(Protocol.CMD_STOP)) }
    fun setVolume(percent: Int) = act { report(command(Protocol.CMD_SET_VOLUME, percent.coerceIn(0, 100))) }
    fun findMe() = act { report(command(Protocol.CMD_FIND_ME), "السوار يصدر صوتًا ويومض الآن") }
    fun testBeep() = act { report(command(Protocol.CMD_TEST_BEEP)) }
    fun deleteClip(id: Int) = act { report(command(Protocol.CMD_DELETE_CLIP, id), "تم حذف التسجيل من السوار") }
    fun refreshStatus() = act { command(Protocol.CMD_GET_STATUS) }

    /** pattern 0..7, or 0xFF for automatic. seconds 0 = until changed. */
    fun setLed(pattern: Int, seconds: Int = 0) = act { report(command(Protocol.CMD_SET_LED, pattern, seconds)) }

    /** Sends a WAV file to the band as clip [id] (Upload characteristic). */
    fun upload(id: Int, wav: ByteArray) = act {
        if (wav.size > Protocol.MAX_CLIP_BYTES) throw BandError(Protocol.resultText(2))
        if (_state.value.upload != null) throw BandError("يوجد إرسال آخر جارٍ")
        val g = gatt
        _state.update { it.copy(upload = UploadProgress(id, 0, wav.size)) }
        try {
            g?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
            uploadError = null
            val begin = writeAndAwaitStatus(
                Protocol.UPLOAD, Protocol.UPLOAD_FLAG or Protocol.UP_BEGIN,
                byteArrayOf(Protocol.UP_BEGIN.toByte(), id.toByte()) + Protocol.le32(wav.size),
            )
            if (begin.lastResult != Protocol.RESULT_OK) throw BandError(Protocol.resultText(begin.lastResult))

            val chunk = (mtu - 3 - 5).coerceIn(20, 239)
            var off = 0
            while (off < wav.size) {
                uploadError?.let { throw BandError(Protocol.resultText(it.lastResult)) }
                val n = minOf(chunk, wav.size - off)
                write(
                    Protocol.UPLOAD,
                    byteArrayOf(Protocol.UP_DATA.toByte()) + Protocol.le32(off) + wav.copyOfRange(off, off + n),
                )
                off += n
                _state.update { it.copy(upload = UploadProgress(id, off, wav.size)) }
            }
            uploadError?.let { throw BandError(Protocol.resultText(it.lastResult)) }

            val crc = CRC32().apply { update(wav) }.value.toInt()
            val end = writeAndAwaitStatus(
                Protocol.UPLOAD, Protocol.UPLOAD_FLAG or Protocol.UP_END,
                byteArrayOf(Protocol.UP_END.toByte()) + Protocol.le32(crc), timeoutMs = 15_000,
            )
            if (end.lastResult != Protocol.RESULT_OK) throw BandError(Protocol.resultText(end.lastResult))
            emit("تم حفظ التسجيل في السوار ✓")
        } catch (e: Exception) {
            if (e !is CancellationException && gatt != null) {
                runCatching { write(Protocol.UPLOAD, byteArrayOf(Protocol.UP_ABORT.toByte())) }
            }
            throw e
        } finally {
            _state.update { it.copy(upload = null) }
            runCatching { gatt?.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_BALANCED) }
        }
    }
}
