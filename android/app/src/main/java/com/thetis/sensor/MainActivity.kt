package com.thetis.sensor

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.widget.Button
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat

/**
 * Thetis sensor node demo.
 *
 * Supports camera and audio sensor modes. Captures real data via Camera2
 * or AudioRecord, chunks it, and multicasts over UDP with AEAD encryption.
 */
class MainActivity : AppCompatActivity() {

    companion object {
        private const val REQ_CAMERA = 1001
        private const val REQ_AUDIO = 1002
    }

    private val sensor = SensorBridge()
    private var cameraSource: CameraSource? = null
    private var audioSource: AudioSource? = null
    private var multicastLock: WifiManager.MulticastLock? = null
    private var currentMode = SensorBridge.TYPE_CAMERA

    private lateinit var statusText: TextView
    private lateinit var toggleButton: Button
    private lateinit var modeButton: Button

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        statusText = findViewById(R.id.status_text)
        toggleButton = findViewById(R.id.toggle_button)
        modeButton = findViewById(R.id.mode_button)

        toggleButton.setOnClickListener { toggleSensor() }
        modeButton.setOnClickListener { cycleMode() }
        updateUI()
    }

    override fun onDestroy() {
        super.onDestroy()
        stopAll()
    }

    private fun cycleMode() {
        if (sensor.isRunning) return // can't change mode while running
        currentMode = when (currentMode) {
            SensorBridge.TYPE_CAMERA -> SensorBridge.TYPE_AUDIO
            SensorBridge.TYPE_AUDIO -> SensorBridge.TYPE_CAMERA
            else -> SensorBridge.TYPE_CAMERA
        }
        updateUI()
    }

    private fun toggleSensor() {
        if (sensor.isRunning) {
            stopAll()
        } else {
            startSensor()
        }
        toggleButton.postDelayed({ updateUI() }, 200)
    }

    private fun startSensor() {
        acquireMulticastLock()
        startForegroundService()

        sensor.start(
            nodeId = 0,
            sensorType = currentMode,
            initialRate = 100.0,
            assetManager = assets
        )

        when (currentMode) {
            SensorBridge.TYPE_CAMERA -> requestPermissionThen(
                Manifest.permission.CAMERA, REQ_CAMERA, ::startCamera
            )
            SensorBridge.TYPE_AUDIO -> requestPermissionThen(
                Manifest.permission.RECORD_AUDIO, REQ_AUDIO, ::startAudio
            )
        }
    }

    private fun startCamera() {
        cameraSource = CameraSource(this) { jpegBytes ->
            sensor.pushFrame(jpegBytes)
        }
        cameraSource?.start()
    }

    private fun startAudio() {
        audioSource = AudioSource(this) { pcmBytes ->
            sensor.pushAudio(pcmBytes)
        }
        audioSource?.start()
    }

    private fun stopAll() {
        cameraSource?.stop()
        cameraSource = null
        audioSource?.stop()
        audioSource = null
        if (sensor.isRunning) sensor.stop()
        releaseMulticastLock()
        stopForegroundService()
    }

    private fun requestPermissionThen(
        permission: String, requestCode: Int, onGranted: () -> Unit
    ) {
        if (ContextCompat.checkSelfPermission(this, permission)
            == PackageManager.PERMISSION_GRANTED) {
            onGranted()
        } else {
            ActivityCompat.requestPermissions(this, arrayOf(permission), requestCode)
        }
    }

    override fun onRequestPermissionsResult(
        requestCode: Int, permissions: Array<String>, grantResults: IntArray
    ) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (grantResults.isNotEmpty() && grantResults[0] == PackageManager.PERMISSION_GRANTED) {
            when (requestCode) {
                REQ_CAMERA -> startCamera()
                REQ_AUDIO -> startAudio()
            }
        }
    }

    private fun updateUI() {
        val modeName = when (currentMode) {
            SensorBridge.TYPE_CAMERA -> "camera"
            SensorBridge.TYPE_AUDIO -> "audio"
            else -> "unknown"
        }
        if (sensor.isRunning) {
            statusText.text = "Sensor: RUNNING ($modeName)"
            toggleButton.text = "Stop Sensor"
            modeButton.isEnabled = false
        } else {
            statusText.text = "Sensor: STOPPED"
            toggleButton.text = "Start Sensor ($modeName)"
            modeButton.isEnabled = true
        }
        modeButton.text = "Mode: $modeName"
    }

    private fun acquireMulticastLock() {
        if (multicastLock != null) return
        val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        multicastLock = wifi.createMulticastLock("thetis_sensor").apply {
            setReferenceCounted(false)
            acquire()
        }
    }

    private fun releaseMulticastLock() {
        multicastLock?.release()
        multicastLock = null
    }

    private fun startForegroundService() {
        val intent = Intent(this, SensorForegroundService::class.java)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(intent)
        } else {
            startService(intent)
        }
    }

    private fun stopForegroundService() {
        stopService(Intent(this, SensorForegroundService::class.java))
    }
}
