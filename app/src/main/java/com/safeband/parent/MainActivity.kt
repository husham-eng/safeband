package com.safeband.parent

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.ParcelUuid
import android.text.InputType
import android.view.Gravity
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.view.isVisible
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import com.google.android.material.button.MaterialButton
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.android.material.slider.Slider
import com.safeband.parent.databinding.ActivityMainBinding
import com.safeband.parent.databinding.DialogRecordBinding
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

@SuppressLint("MissingPermission")
class MainActivity : AppCompatActivity() {
    private lateinit var b: ActivityMainBinding
    private val clipButtons = mutableMapOf<Int, MaterialButton>()
    private var afterPermissions: (() -> Unit)? = null
    private var pickForClip = -1

    private val permissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { res ->
            val next = afterPermissions
            afterPermissions = null
            if (bluetoothPermissions().all { res[it] == true || granted(it) }) {
                next?.invoke()
            } else {
                toast("يحتاج التطبيق إذن البلوتوث للاتصال بالسوار")
            }
        }

    private val micLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { ok ->
            val next = afterPermissions
            afterPermissions = null
            if (ok) next?.invoke() else toast("يحتاج التسجيل إذن الميكروفون")
        }

    private val enableBtLauncher =
        registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
            val next = afterPermissions
            afterPermissions = null
            if (BandClient.adapter()?.isEnabled == true) next?.invoke()
        }

    private val pickWav = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        val id = pickForClip
        if (uri == null || id < 0) return@registerForActivityResult
        lifecycleScope.launch {
            try {
                val wav = withContext(Dispatchers.IO) {
                    val bytes = contentResolver.openInputStream(uri)?.use { it.readBytes() }
                        ?: throw BandError("تعذر قراءة الملف")
                    Wav.prepare(Wav.parse(bytes))
                }
                BandClient.upload(id, wav)
            } catch (e: Exception) {
                toast(e.message ?: "خطأ في الملف")
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        BandClient.init(this)
        Alerter.createChannels(this)
        b = ActivityMainBinding.inflate(layoutInflater)
        setContentView(b.root)

        buildClipButtons()
        b.connectButton.setOnClickListener { withBluetooth { showScanDialog() } }
        b.disconnectButton.setOnClickListener { confirmDisconnect() }
        b.stopButton.setOnClickListener { BandClient.stop() }
        b.findMeButton.setOnClickListener { BandClient.findMe() }
        b.beepButton.setOnClickListener { BandClient.testBeep() }
        b.greenButton.setOnClickListener { BandClient.setLed(1, 10) }
        b.redButton.setOnClickListener { BandClient.setLed(5, 10) }
        b.autoLedButton.setOnClickListener { BandClient.setLed(0xFF) }
        b.silenceButton.setOnClickListener { Alerter.silence(this) }
        b.volumeSlider.addOnSliderTouchListener(object : Slider.OnSliderTouchListener {
            override fun onStartTrackingTouch(slider: Slider) {}
            override fun onStopTrackingTouch(slider: Slider) {
                val v = slider.value.toInt()
                // Buzzer bands only know on (any value) and off (0).
                BandClient.setVolume(if (BandClient.state.value.buzzer && v > 0) 100 else v)
            }
        })

        b.weakSwitch.isChecked = Prefs.weakSignalAlarm(this)
        b.weakSwitch.setOnCheckedChangeListener { _, v -> Prefs.setWeakSignalAlarm(this, v) }
        b.soundSwitch.isChecked = Prefs.alarmSound(this)
        b.soundSwitch.setOnCheckedChangeListener { _, v -> Prefs.setAlarmSound(this, v) }
        b.thresholdSlider.value = Prefs.rssiThreshold(this).toFloat().coerceIn(-100f, -60f)
        showThreshold()
        b.thresholdSlider.addOnChangeListener { _, v, fromUser ->
            if (fromUser) Prefs.setRssiThreshold(this, v.toInt())
            showThreshold()
        }
        b.lostClipButton.setOnClickListener { clipMenu(Protocol.CLIP_OUT_OF_RANGE) }

        lifecycleScope.launch {
            repeatOnLifecycle(Lifecycle.State.STARTED) {
                launch { BandClient.state.collect { render(it) } }
                launch { BandClient.events.collect { toast(it) } }
                launch { Alerter.reason.collect { r -> b.alarmCard.isVisible = r != null; b.alarmText.text = r } }
            }
        }

        // Reconnect to the remembered band when the app opens.
        if (BandClient.hasSavedBand) withBluetooth { BandService.start(this) }
    }

    private fun showThreshold() {
        b.thresholdText.text = "حد الإشارة الضعيفة: ${b.thresholdSlider.value.toInt()} dBm (كلما اقترب من -60 كان التنبيه أبكر)"
    }

    // ---------------------------------------------------------------- rendering

    private fun buildClipButtons() {
        b.clipList.removeAllViews()
        clipButtons.clear()
        for (id in 0 until Prefs.BUTTON_COUNT) {
            val btn = MaterialButton(this).apply {
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
                    .apply { bottomMargin = 4 }
                gravity = Gravity.CENTER
                textSize = 17f
                minHeight = (64 * resources.displayMetrics.density).toInt()
                setOnClickListener { onClipTap(id) }
                setOnLongClickListener { clipMenu(id); true }
            }
            clipButtons[id] = btn
            b.clipList.addView(btn)
        }
        render(BandClient.state.value)
    }

    private fun render(s: BandState) {
        b.bandName.text = s.name ?: "سوار الأمان"
        val (text, color) = when (s.link) {
            Link.IDLE -> (if (s.address == null) "لم يتم ربط سوار بعد" else "غير متصل") to R.color.warn
            Link.CONNECTING -> "جارٍ الاتصال…" to R.color.warn
            Link.PAIRING -> "أدخل رقم PIN المكتوب على السوار" to R.color.warn
            Link.READY -> (if (s.weak) "متصل، لكن الإشارة ضعيفة" else "متصل ✓") to (if (s.weak) R.color.warn else R.color.green)
            Link.LOST -> "خارج النطاق! جارٍ إعادة الاتصال…" to R.color.alarm
        }
        b.linkText.text = text
        b.linkText.setTextColor(ContextCompat.getColor(this, color))
        b.batteryText.text = "البطارية: " +
            (s.battery?.let { "$it%" } ?: if (s.link == Link.READY) "غير معروفة (USB)" else "—") +
            (if (s.status?.lowBattery == true) " (منخفضة)" else "")
        b.signalText.text = "الإشارة: " + (s.rssi?.let { "$it dBm" } ?: "—")
        val pct = s.rssi?.let { ((it + 100) * 100 / 60).coerceIn(0, 100) } ?: 0
        b.signalBar.setProgressCompat(pct, true)
        val barColor = when {
            s.rssi == null -> R.color.warn
            s.rssi < Prefs.rssiThreshold(this) -> R.color.alarm
            else -> R.color.green
        }
        b.signalBar.setIndicatorColor(ContextCompat.getColor(this, barColor))
        b.disconnectButton.isEnabled = s.link != Link.IDLE || s.address != null
        b.connectButton.text = if (s.address == null) "البحث عن السوار وربطه" else "ربط سوار آخر"

        val ready = s.link == Link.READY
        val busy = s.upload != null
        for ((id, btn) in clipButtons) {
            val stored = if (s.buzzer) null else s.status?.hasClip(id)
            btn.text = Prefs.label(this, id) + when {
                s.buzzer -> "\n(وضع الصفير: نغمة رقم ${id + 1})"
                stored == false -> "\n(غير مسجّل في السوار — اضغط مطولًا للتسجيل)"
                else -> ""
            }
            btn.isEnabled = ready && !busy
            btn.alpha = if (stored == false) 0.6f else 1f
            val playing = s.status?.playing == true && s.status.playingClip == id
            btn.strokeWidth = if (playing) 6 else 0
            btn.strokeColor = ColorStateList.valueOf(ContextCompat.getColor(this, R.color.green))
        }
        val lostStored = if (s.buzzer) null else s.status?.hasClip(Protocol.CLIP_OUT_OF_RANGE)
        b.lostClipButton.text = "رسالة يشغلها السوار عند الابتعاد: " + Prefs.label(this, Protocol.CLIP_OUT_OF_RANGE) +
            (if (lostStored == false) "\n(غير مسجّلة، سيصدر السوار صفيرًا بدلًا منها)" else "")
        b.lostClipButton.isVisible = !s.buzzer
        b.lostClipButton.isEnabled = ready && !busy
        for (v in listOf(b.stopButton, b.findMeButton, b.beepButton, b.greenButton, b.redButton, b.autoLedButton, b.volumeSlider)) {
            v.isEnabled = ready && !busy
        }
        s.status?.let {
            if (!b.volumeSlider.isPressed) {
                val v = if (s.buzzer) (if (it.volume == 0) 0 else 100) else it.volume / 10 * 10
                b.volumeSlider.value = v.toFloat().coerceIn(0f, 100f)
            }
        }
        b.volumeText.text = if (s.buzzer) {
            "الصفير: " + when (s.status?.volume) { null -> "—"; 0 -> "مكتوم"; else -> "يعمل" } + " (اسحب لليسار للكتم)"
        } else {
            "مستوى الصوت: " + (s.status?.volume?.let { "$it%" } ?: "—")
        }

        b.uploadBox.isVisible = busy
        s.upload?.let { u ->
            b.uploadText.text = "جارٍ إرسال \"${Prefs.label(this, u.clipId)}\" إلى السوار… ${u.sent * 100 / u.total}%"
            b.uploadBar.setProgressCompat(u.sent * 100 / u.total, false)
        }
        b.infoText.text = listOfNotNull(
            "التطبيق ${BuildConfig.VERSION_NAME}",
            s.info?.split(';')?.firstOrNull { it.startsWith("fw=") }?.let { "برنامج السوار ${it.removePrefix("fw=")}" },
            s.address,
        ).joinToString(" • ")
    }

    // ---------------------------------------------------------------- clips

    private fun onClipTap(id: Int) {
        val s = BandClient.state.value
        if (!s.buzzer && s.status != null && !s.status.hasClip(id)) clipMenu(id) else BandClient.play(id)
    }

    private fun clipMenu(id: Int) {
        val label = Prefs.label(this, id)
        val ready = BandClient.state.value.link == Link.READY
        val buzzer = BandClient.state.value.buzzer
        // In buzzer mode only "play" and "rename" make sense (indices 0 and 4).
        val all = arrayOf(
            "تشغيل في السوار",
            "تسجيل بصوتي",
            "توليد بصوت آلي من النص",
            "اختيار ملف WAV",
            "تغيير نص الزر",
            "حذف التسجيل من السوار",
        )
        val shown = if (buzzer) listOf(0, 4) else all.indices.toList()
        MaterialAlertDialogBuilder(this)
            .setTitle(label)
            .setItems(shown.map { all[it] }.toTypedArray()) { _, pos ->
                val which = shown[pos]
                if (which != 4 && !ready) {
                    toast("اتصل بالسوار أولًا")
                    return@setItems
                }
                when (which) {
                    0 -> BandClient.play(id)
                    1 -> withMic { showRecordDialog(id) }
                    2 -> speak(id)
                    3 -> {
                        pickForClip = id
                        pickWav.launch(arrayOf("audio/wav", "audio/x-wav", "audio/*"))
                    }
                    4 -> renameClip(id)
                    5 -> BandClient.deleteClip(id)
                }
            }
            .show()
    }

    private fun renameClip(id: Int) {
        val input = EditText(this).apply {
            setText(Prefs.label(this@MainActivity, id))
            inputType = InputType.TYPE_CLASS_TEXT
        }
        val box = LinearLayout(this).apply {
            setPadding(48, 16, 48, 0)
            addView(input, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
        MaterialAlertDialogBuilder(this)
            .setTitle("نص الزر")
            .setView(box)
            .setPositiveButton("حفظ") { _, _ ->
                if (input.text.isNotBlank()) Prefs.setLabel(this, id, input.text.toString())
                render(BandClient.state.value)
            }
            .setNegativeButton("إلغاء", null)
            .show()
    }

    private fun speak(id: Int) {
        val text = Prefs.label(this, id)
        toast("جارٍ توليد الصوت…")
        lifecycleScope.launch {
            try {
                val wav = Speech.synthesize(this@MainActivity, text)
                MaterialAlertDialogBuilder(this@MainActivity)
                    .setTitle("صوت آلي: $text")
                    .setMessage("المدة %.1f ثانية. استمع إليه ثم أرسله إلى السوار.".format(Wav.seconds(wav)))
                    .setNeutralButton("استماع", null)
                    .setPositiveButton("إرسال إلى السوار") { _, _ -> BandClient.upload(id, wav) }
                    .setNegativeButton("إلغاء", null)
                    .show()
                    .also { d -> d.getButton(AlertDialog.BUTTON_NEUTRAL).setOnClickListener { Preview.play(wav) } }
            } catch (e: Exception) {
                toast(e.message ?: "تعذر توليد الصوت")
            }
        }
    }

    private fun showRecordDialog(id: Int) {
        val v = DialogRecordBinding.inflate(layoutInflater)
        val recorder = VoiceRecorder()
        var wav: ByteArray? = null
        var job: Job? = null
        v.recordHint.text = "قل: \"${Prefs.label(this, id)}\"\nتكلم بوضوح وقرّب الهاتف من فمك (حتى ${Wav.MAX_SECONDS} ثانية)."
        v.recordTime.text = "0.0 ث"

        val dialog = MaterialAlertDialogBuilder(this)
            .setTitle("تسجيل بصوتك")
            .setView(v.root)
            .setPositiveButton("إرسال إلى السوار", null)
            .setNegativeButton("إلغاء", null)
            .create()
        dialog.setOnDismissListener {
            recorder.stop()
            job?.cancel()
            Preview.stop()
        }
        dialog.setOnShowListener {
            val send = dialog.getButton(AlertDialog.BUTTON_POSITIVE)
            send.isEnabled = false
            send.setOnClickListener {
                wav?.let { BandClient.upload(id, it) }
                dialog.dismiss()
            }
            v.recordButton.setOnClickListener {
                if (job?.isActive == true) {
                    recorder.stop()
                    return@setOnClickListener
                }
                Preview.stop()
                v.recordButton.text = "إيقاف"
                v.listenButton.isEnabled = false
                send.isEnabled = false
                job = lifecycleScope.launch {
                    try {
                        val result = recorder.record { level, secs ->
                            v.levelBar.setProgressCompat((level * 100).toInt(), false)
                            v.recordTime.text = "%.1f ث".format(secs)
                        }
                        wav = result
                        v.recordTime.text = "تم: %.1f ث".format(Wav.seconds(result))
                        v.listenButton.isEnabled = true
                        send.isEnabled = BandClient.state.value.link == Link.READY
                    } catch (e: Exception) {
                        if (e !is kotlinx.coroutines.CancellationException) toast(e.message ?: "تعذر التسجيل")
                    } finally {
                        v.recordButton.text = "إعادة التسجيل"
                        v.levelBar.setProgressCompat(0, false)
                    }
                }
            }
            v.listenButton.setOnClickListener { wav?.let { Preview.play(it) } }
        }
        dialog.show()
    }

    // ---------------------------------------------------------------- scanning

    private fun showScanDialog() {
        val adapter = BandClient.adapter() ?: return
        val scanner = adapter.bluetoothLeScanner ?: return toast("شغّل البلوتوث")
        val found = linkedMapOf<String, String>()
        val listAdapter = ArrayAdapter<String>(this, android.R.layout.simple_list_item_1)
        val callback = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                val addr = result.device.address
                val name = result.scanRecord?.deviceName ?: result.device.name ?: "SafeBand"
                val isNew = addr !in found
                found[addr] = name
                if (isNew) listAdapter.add("$name  (${result.rssi} dBm)")
            }

            override fun onScanFailed(errorCode: Int) {
                toast("فشل البحث ($errorCode)")
            }
        }
        val dialog = MaterialAlertDialogBuilder(this)
            .setTitle("جارٍ البحث عن السوار…")
            .setAdapter(listAdapter) { _, which ->
                val (addr, name) = found.entries.elementAt(which).toPair()
                BandClient.connect(addr, name)
                BandService.start(this)
                toast("جارٍ الاتصال بـ $name. إذا طُلب منك رقم PIN فأدخل الرقم المكتوب على السوار.")
            }
            .setNegativeButton("إلغاء", null)
            .create()
        dialog.setOnDismissListener { runCatching { scanner.stopScan(callback) } }
        dialog.show()
        val filters = listOf(ScanFilter.Builder().setServiceUuid(ParcelUuid(Protocol.SERVICE)).build())
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        scanner.startScan(filters, settings, callback)
        b.root.postDelayed({
            runCatching { scanner.stopScan(callback) }
            if (dialog.isShowing) dialog.setTitle(if (found.isEmpty()) "لم يُعثر على سوار. تأكد أنه يعمل وقريب" else "اختر السوار")
        }, 20_000)
    }

    private fun confirmDisconnect() {
        MaterialAlertDialogBuilder(this)
            .setTitle("قطع الاتصال")
            .setMessage("لن يصلك تنبيه الابتعاد بعد قطع الاتصال.")
            .setPositiveButton("قطع الاتصال") { _, _ ->
                BandClient.disconnect()
                BandService.stop(this)
            }
            .setNeutralButton("نسيان هذا السوار") { _, _ ->
                BandClient.disconnect(forget = true)
                BandService.stop(this)
            }
            .setNegativeButton("إلغاء", null)
            .show()
    }

    // ---------------------------------------------------------------- permissions

    private fun granted(p: String) = ContextCompat.checkSelfPermission(this, p) == PackageManager.PERMISSION_GRANTED

    private fun bluetoothPermissions(): List<String> = buildList {
        if (Build.VERSION.SDK_INT >= 31) {
            add(Manifest.permission.BLUETOOTH_SCAN)
            add(Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            add(Manifest.permission.ACCESS_FINE_LOCATION)
        }
    }

    private fun withBluetooth(action: () -> Unit) {
        val wanted = bluetoothPermissions() +
            (if (Build.VERSION.SDK_INT >= 33) listOf(Manifest.permission.POST_NOTIFICATIONS) else emptyList())
        val missing = wanted.filterNot(::granted)
        val btReady = { ensureBluetoothOn(action) }
        if (missing.isEmpty()) {
            btReady()
        } else {
            afterPermissions = btReady
            permissionLauncher.launch(missing.toTypedArray())
        }
    }

    private fun ensureBluetoothOn(action: () -> Unit) {
        if (BandClient.adapter()?.isEnabled == true) {
            action()
        } else {
            afterPermissions = action
            enableBtLauncher.launch(Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE))
        }
    }

    private fun withMic(action: () -> Unit) {
        if (granted(Manifest.permission.RECORD_AUDIO)) {
            action()
        } else {
            afterPermissions = action
            micLauncher.launch(Manifest.permission.RECORD_AUDIO)
        }
    }

    private fun toast(msg: String) = Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
}
