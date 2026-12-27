package com.you.padmonitor

import android.media.MediaCodec
import android.media.MediaFormat
import android.util.Log
import android.view.Surface
import java.io.DataInputStream
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.atomic.AtomicBoolean

class FrameStreamClient(
    private val port: Int = 27183,
    private val onStatus: (String) -> Unit
) {
    private val running = AtomicBoolean(false)
    private var workerThread: Thread? = null
    private var serverSocket: ServerSocket? = null
    private var clientSocket: Socket? = null
    private var decoder: MediaCodec? = null

    fun start(surface: Surface, width: Int = 2560, height: Int = 1600) {
        if (running.getAndSet(true)) return
        workerThread = Thread {
            runLoop(surface, width, height)
        }.apply {
            name = "PadMonitor-H264-Receiver"
            start()
        }
    }

    fun stop() {
        running.set(false)
        try { clientSocket?.close() } catch (_: Exception) {}
        try { serverSocket?.close() } catch (_: Exception) {}
        releaseDecoder()
        workerThread?.join(500)
    }

    private fun initDecoder(surface: Surface, width: Int, height: Int): MediaCodec {
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {
            setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            setInteger(MediaFormat.KEY_PRIORITY, 0)
            setInteger(MediaFormat.KEY_OPERATING_RATE, 120)
        }
        return MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC).apply {
            configure(format, surface, null, 0)
            start()
        }
    }

    private fun releaseDecoder() {
        try {
            decoder?.stop()
            decoder?.release()
        } catch (_: Exception) {}
        decoder = null
    }

    private fun runLoop(surface: Surface, width: Int, height: Int) {
        while (running.get()) {
            try {
                onStatus("Waiting for USB host on port $port…")
                serverSocket = ServerSocket(port).apply { reuseAddress = true }
                val socket = serverSocket!!.accept().apply { tcpNoDelay = true }
                clientSocket = socket
                onStatus("Connected — decoding H.264")

                decoder = initDecoder(surface, width, height)
                val input = DataInputStream(socket.getInputStream())
                val bufferInfo = MediaCodec.BufferInfo()

                while (running.get()) {
                    val size = input.readInt()
                    val ptsUs = input.readLong()
                    val flags = input.readUnsignedByte()
                    if (size <= 0 || size > 16 * 1024 * 1024) break

                    val nalData = ByteArray(size)
                    input.readFully(nalData)

                    val dec = decoder ?: break
                    val inIdx = dec.dequeueInputBuffer(10_000)
                    if (inIdx >= 0) {
                        dec.getInputBuffer(inIdx)?.apply {
                            clear()
                            put(nalData)
                        }
                        val codecFlags = if ((flags and 1) != 0) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0
                        dec.queueInputBuffer(inIdx, 0, size, ptsUs, codecFlags)
                    }

                    var outIdx = dec.dequeueOutputBuffer(bufferInfo, 0)
                    while (outIdx >= 0) {
                        dec.releaseOutputBuffer(outIdx, true)
                        outIdx = dec.dequeueOutputBuffer(bufferInfo, 0)
                    }
                }
            } catch (e: Exception) {
                Log.w("PadMonitor", "Stream interrupted: ${e.message}")
            } finally {
                try { clientSocket?.close() } catch (_: Exception) {}
                try { serverSocket?.close() } catch (_: Exception) {}
                releaseDecoder()
            }
            if (running.get()) {
                onStatus("Disconnected — auto-reconnecting…")
                Thread.sleep(500)
            }
        }
    }
}
