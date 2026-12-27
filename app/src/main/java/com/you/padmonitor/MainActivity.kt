package com.you.padmonitor

import android.app.Activity
import android.os.Bundle
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.TextView

class MainActivity : Activity(), SurfaceHolder.Callback {

    private lateinit var surfaceView: SurfaceView
    private lateinit var statusView: TextView
    private lateinit var streamClient: FrameStreamClient

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        // Ask Android for the fastest 2560x1600 mode (120 Hz on the Pad 5).
        val display = windowManager.defaultDisplay
        val best = display.supportedModes
            .filter { it.physicalWidth == 2560 && it.physicalHeight == 1600 }
            .maxByOrNull { it.refreshRate }
            ?: display.supportedModes.maxByOrNull { it.refreshRate }
        best?.let { mode ->
            window.attributes = window.attributes.apply { preferredDisplayModeId = mode.modeId }
        }
        setContentView(R.layout.activity_main)

        window.insetsController?.let {
            it.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
            it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        surfaceView = findViewById(R.id.surfaceView)
        statusView = findViewById(R.id.statusText)
        streamClient = FrameStreamClient { msg ->
            runOnUiThread { statusView.text = msg }
        }

        surfaceView.holder.addCallback(this)
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        streamClient.start(holder.surface, width = 2560, height = 1600)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        streamClient.stop()
    }

    override fun onDestroy() {
        streamClient.stop()
        super.onDestroy()
    }
}
