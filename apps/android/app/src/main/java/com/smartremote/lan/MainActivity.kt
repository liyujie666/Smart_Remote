package com.smartremote.lan

import android.Manifest
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.os.Build
import android.os.Bundle
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.runtime.DisposableEffect
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalConfiguration
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.compose.runtime.LaunchedEffect

class MainActivity : ComponentActivity() {
    private val model by lazy { (application as RemoteApplication).attach(taskId) }
    private val requestNotifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) {}
    private val requestNetwork = registerForActivityResult(ActivityResultContracts.RequestPermission()) {
        model.networkResult(it)
    }
    private var resumed = false
    private var immersive = false
    private val formInputMode by lazy { window.attributes.softInputMode }

    @Suppress("DEPRECATION")
    private val sessionBarColors by lazy { window.statusBarColor to window.navigationBarColor }

    @Suppress("DEPRECATION")
    private fun applySessionWindow(viewing: Boolean, landscape: Boolean) {
        immersive = viewing && landscape
        val params = window.attributes
        if (Build.VERSION.SDK_INT >= 28) {
            params.layoutInDisplayCutoutMode = when {
                !immersive -> WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_DEFAULT
                Build.VERSION.SDK_INT >= 30 -> WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                else -> WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
        // Keep the desktop's window fixed. Account forms still follow the IME.
        params.softInputMode = if (viewing) WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING else formInputMode
        window.attributes = params
        val bars = WindowCompat.getInsetsController(window, window.decorView)
        // The account UI already supplies an opaque light navigation background.
        // The default dark-theme three-button scrim obscures its dark icons.
        if (Build.VERSION.SDK_INT >= 29) window.isNavigationBarContrastEnforced = viewing
        // Before Android 15 the theme may still supply opaque black bars.
        // Let the account background show through, then restore session colors.
        if (Build.VERSION.SDK_INT < 35) {
            val (status, nav) = sessionBarColors
            window.statusBarColor = if (viewing) status else android.graphics.Color.TRANSPARENT
            window.navigationBarColor = if (viewing) nav else android.graphics.Color.TRANSPARENT
        }
        bars.isAppearanceLightStatusBars = !viewing
        bars.isAppearanceLightNavigationBars = !viewing
        if (immersive) {
            bars.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            bars.hide(WindowInsetsCompat.Type.systemBars())
        } else {
            bars.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_DEFAULT
            bars.show(WindowInsetsCompat.Type.systemBars())
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        model.checkNetwork = {
            if (Build.VERSION.SDK_INT >= 37 &&
                checkSelfPermission(Manifest.permission.ACCESS_LOCAL_NETWORK) != PackageManager.PERMISSION_GRANTED) {
                requestNetwork.launch(Manifest.permission.ACCESS_LOCAL_NETWORK)
            } else model.networkResult(true)
        }
        model.initialize(savedInstanceState)
        setContent {
            val viewing = model.state.phase == Phase.Viewing
            val connected = (model.account.online && model.preferences.keepOnline) || viewing
            LaunchedEffect(connected) {
                if (connected && Build.VERSION.SDK_INT >= 33 &&
                    checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED &&
                    !getPreferences(MODE_PRIVATE).getBoolean("notificationOffered", false)) {
                    getPreferences(MODE_PRIVATE).edit().putBoolean("notificationOffered", true).apply()
                    requestNotifications.launch(Manifest.permission.POST_NOTIFICATIONS)
                }
            }
            val landscape = LocalConfiguration.current.orientation == Configuration.ORIENTATION_LANDSCAPE
            DisposableEffect(viewing, landscape) {
                applySessionWindow(viewing, landscape)
                if (viewing) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
                onDispose { window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) }
            }
            // safeDrawing includes the keyboard. In a session only the extra key
            // strip moves above it, and only the controls avoid landscape cutouts.
            val edges = when {
                !viewing -> Modifier.safeDrawingPadding()
                landscape -> Modifier
                else -> Modifier.windowInsetsPadding(WindowInsets.systemBars.union(WindowInsets.displayCutout))
            }
            val backdrop = if (viewing) Modifier.background(Color(0xFF0B1220))
                else Modifier.background(Brush.verticalGradient(listOf(Color(0xFFEAF1FF), Color.White)))
            Box(Modifier.fillMaxSize().then(backdrop).then(edges)) {
                RemoteScreen(model)
            }
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        model.saveTask(outState)
    }

    override fun onStart() {
        super.onStart()
        model.visible(true)
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        model.focus(hasWindowFocus())
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) restoreImmersiveMode()
        model.focus(hasFocus && resumed)
    }

    internal fun restoreImmersiveMode() {
        if (immersive) WindowCompat.getInsetsController(window, window.decorView).hide(WindowInsetsCompat.Type.systemBars())
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        model.focus(false)
        super.onConfigurationChanged(newConfig)
        if (resumed) model.focus(hasWindowFocus())
    }

    override fun onPause() {
        resumed = false
        model.focus(false)
        super.onPause()
    }

    override fun onStop() {
        model.visible(false)
        super.onStop()
    }

    override fun onDestroy() {
        model.checkNetwork = null
        if (isFinishing) (application as RemoteApplication).release(taskId)
        super.onDestroy()
    }
}
