package com.thetis.sensor

import android.content.res.AssetManager

/**
 * JNI bridge to the native Thetis sensor_node.
 *
 * The native code runs a sensor node on its own thread, sending multicast
 * UDP data and receiving NACKs/ACKs from the decision node.
 */
class SensorBridge {

    companion object {
        init {
            System.loadLibrary("thetis_sensor_jni")
        }

        // Sensor types matching demo::sensor_type
        const val TYPE_TEMPERATURE = 0
        const val TYPE_HUMIDITY = 1
        const val TYPE_CAMERA = 2
        const val TYPE_AUDIO = 3
    }

    /**
     * Start the sensor node on a background thread.
     *
     * @param nodeId       Sensor node ID (0-7)
     * @param sensorType   TYPE_TEMPERATURE, TYPE_HUMIDITY, or TYPE_CAMERA
     * @param mcastGroup   Multicast group address (default "224.1.1.1")
     * @param mcastPort    Multicast port (default 6000)
     * @param feedbackPort Unicast port for NACKs/ACKs (default 6001 + nodeId)
     * @param initialRate  Initial send rate in packets/sec (default 50.0)
     * @param assetManager AssetManager for loading ML model files
     * @return true if started successfully
     */
    fun start(
        nodeId: Int = 0,
        sensorType: Int = TYPE_TEMPERATURE,
        mcastGroup: String = "224.1.1.1",
        mcastPort: Int = 6000,
        feedbackPort: Int = 6001 + nodeId,
        initialRate: Double = 50.0,
        assetManager: AssetManager? = null
    ): Boolean {
        return nativeStart(nodeId, sensorType, mcastGroup, mcastPort,
                           feedbackPort, initialRate, assetManager)
    }

    /** Stop the sensor node and wait for the thread to join. */
    fun stop() = nativeStop()

    /** Check if the sensor node is currently running. */
    val isRunning: Boolean get() = nativeIsRunning()

    /**
     * Push a JPEG camera frame to the native sensor node.
     * The frame will be chunked and multicast at the congestion-controlled rate.
     * Only works when sensor type is TYPE_CAMERA.
     */
    fun pushFrame(jpegData: ByteArray): Boolean {
        if (!isRunning) return false
        return nativePushFrame(jpegData)
    }

    /**
     * Push a PCM audio buffer to the native sensor node.
     * Only works when sensor type is TYPE_AUDIO.
     */
    fun pushAudio(pcmData: ByteArray): Boolean {
        if (!isRunning) return false
        return nativePushAudio(pcmData)
    }

    // Native methods
    private external fun nativeStart(
        nodeId: Int, sensorType: Int,
        mcastGroup: String, mcastPort: Int,
        feedbackPort: Int, initialRate: Double,
        assetManager: AssetManager?
    ): Boolean
    private external fun nativeStop()
    private external fun nativePushFrame(jpegData: ByteArray): Boolean
    private external fun nativePushAudio(pcmData: ByteArray): Boolean
    private external fun nativeIsRunning(): Boolean
}
