package com.thetis.sensor

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.util.Log
import androidx.core.content.ContextCompat

/**
 * AudioRecord PCM capture source.
 *
 * Captures 16kHz mono 16-bit PCM audio and delivers chunks via [onAudio].
 * Each chunk is ~20ms (640 bytes) which fits in a single UDP datagram.
 */
class AudioSource(
    private val context: Context,
    private val onAudio: (ByteArray) -> Unit
) {
    companion object {
        private const val TAG = "AudioSource"
        private const val SAMPLE_RATE = 16000
        private const val CHANNEL = AudioFormat.CHANNEL_IN_MONO
        private const val ENCODING = AudioFormat.ENCODING_PCM_16BIT
        // 20ms of 16kHz mono 16-bit = 320 samples × 2 bytes = 640 bytes
        private const val CHUNK_BYTES = 640
    }

    @Volatile
    private var recording = false
    private var recordThread: Thread? = null

    fun start() {
        if (ContextCompat.checkSelfPermission(context, Manifest.permission.RECORD_AUDIO)
            != PackageManager.PERMISSION_GRANTED) {
            Log.e(TAG, "Audio permission not granted")
            return
        }

        recording = true
        recordThread = Thread({
            val minBuf = AudioRecord.getMinBufferSize(SAMPLE_RATE, CHANNEL, ENCODING)
            val bufSize = maxOf(minBuf, CHUNK_BYTES * 4)

            val recorder = try {
                AudioRecord(
                    MediaRecorder.AudioSource.MIC,
                    SAMPLE_RATE, CHANNEL, ENCODING, bufSize
                )
            } catch (e: SecurityException) {
                Log.e(TAG, "Audio permission denied", e)
                return@Thread
            }

            if (recorder.state != AudioRecord.STATE_INITIALIZED) {
                Log.e(TAG, "AudioRecord init failed")
                recorder.release()
                return@Thread
            }

            recorder.startRecording()
            Log.i(TAG, "Audio capture started (${SAMPLE_RATE}Hz mono 16-bit, ${CHUNK_BYTES}B chunks)")

            val buf = ByteArray(CHUNK_BYTES)
            while (recording) {
                val n = recorder.read(buf, 0, CHUNK_BYTES)
                if (n > 0) {
                    if (n == CHUNK_BYTES) {
                        onAudio(buf.copyOf())
                    } else {
                        onAudio(buf.copyOf(n))
                    }
                } else if (n < 0) {
                    Log.e(TAG, "AudioRecord.read error: $n")
                    break
                }
            }

            recorder.stop()
            recorder.release()
            Log.i(TAG, "Audio capture stopped")
        }, "AudioRecordThread")
        recordThread?.start()
    }

    fun stop() {
        recording = false
        recordThread?.join(2000)
        recordThread = null
    }
}
