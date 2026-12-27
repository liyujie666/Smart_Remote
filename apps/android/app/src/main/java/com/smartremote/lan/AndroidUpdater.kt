package com.smartremote.lan

import android.app.Activity
import android.app.Application
import android.content.Intent
import android.content.pm.PackageInfo
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.Settings
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.FileProvider
import androidx.core.content.edit
import androidx.core.content.pm.PackageInfoCompat
import androidx.core.net.toUri
import java.io.File
import java.io.IOException
import java.util.concurrent.Executors

private const val CHECK_INTERVAL = 6 * 60 * 60 * 1000L
private val updateWorker = Executors.newSingleThreadExecutor { Thread(it, "SR Android updates") }

internal enum class UpdatePhase { Idle, Checking, Current, Available, Downloading, Ready, Verifying }

@Suppress("DEPRECATION")
private fun validPackage(app: Application, file: File, release: AndroidRelease): Boolean {
    val manager = app.packageManager
    val flags = if (Build.VERSION.SDK_INT >= 28) PackageManager.GET_SIGNING_CERTIFICATES
        else PackageManager.GET_SIGNATURES
    fun PackageInfo.signers() =
        if (Build.VERSION.SDK_INT >= 28) signingInfo?.apkContentsSigners else signatures
    val apk = manager.getPackageArchiveInfo(file.path, flags) ?: return false
    val installed = manager.getPackageInfo(app.packageName, flags)
    val expected = installed.signers()?.toSet().orEmpty()
    return apk.packageName == app.packageName && apk.versionName == release.version &&
        PackageInfoCompat.getLongVersionCode(apk) == release.versionCode.toLong() &&
        PackageInfoCompat.getLongVersionCode(apk) > PackageInfoCompat.getLongVersionCode(installed) &&
        expected.isNotEmpty() && apk.signers()?.toSet() == expected
}

/** The foreground task owns the UI. A cancelled operation cannot update a newer task or open the installer. */
internal class AndroidUpdater(private val app: Application) {
    private val prefs = app.getSharedPreferences("app-updates", 0)
    private val main = Handler(Looper.getMainLooper())
    private var foreground = false
    private var nextCheck = 0L
    @Volatile private var operation = 0L
    var automatic by mutableStateOf(prefs.getBoolean("automatic", true))
        private set
    var open by mutableStateOf(false)
        private set
    var phase by mutableStateOf(UpdatePhase.Idle)
        private set
    var release by mutableStateOf<AndroidRelease?>(null)
        private set
    var message by mutableStateOf("")
        private set
    var percent by mutableIntStateOf(0)
        private set
    private val polling = Runnable {
        if (automatic && foreground && !open && release == null) check()
    }

    fun idle(visible: Boolean, inSession: Boolean) {
        foreground = visible && !inSession
        if (inSession) dismiss()
        if (!foreground && (phase == UpdatePhase.Verifying || (!open && phase == UpdatePhase.Checking))) cancel()
        schedule()
    }

    private fun schedule() {
        main.removeCallbacks(polling)
        if (foreground && automatic && !open && release == null && phase != UpdatePhase.Checking)
            main.postDelayed(polling, maxOf(3_000L, nextCheck - SystemClock.elapsedRealtime()))
    }

    fun autoCheck(enabled: Boolean) {
        automatic = enabled
        prefs.edit { putBoolean("automatic", enabled) }
        schedule()
    }

    fun show() {
        if (!foreground) return
        open = true
        if (release == null && phase != UpdatePhase.Checking) check()
    }

    fun dismiss() {
        open = false
        cancel()
        schedule()
    }

    fun cancel() {
        operation++
        phase = when (phase) {
            UpdatePhase.Checking -> UpdatePhase.Idle
            UpdatePhase.Downloading -> UpdatePhase.Available
            UpdatePhase.Verifying -> UpdatePhase.Ready
            else -> phase
        }
    }

    fun dispose() {
        foreground = false
        cancel()
        main.removeCallbacks(polling)
    }

    private fun start(state: UpdatePhase, background: (Long) -> (() -> Unit)) {
        message = ""
        phase = state
        val token = ++operation
        updateWorker.execute {
            try {
                if (token != operation) return@execute
                val done = background(token)
                main.post {
                    if (token == operation) {
                        done()
                        schedule()
                    }
                }
            } catch (error: Exception) {
                main.post {
                    if (token != operation) return@post
                    phase = if (release == null) UpdatePhase.Idle else UpdatePhase.Available
                    message = when (error) {
                        is IOException -> "无法从阿里云或 GitHub 获取更新，请检查网络后重试。"
                        is UpdateStorageError -> "无法保存安装包，请检查可用空间后重试。"
                        is IncompatiblePackage -> "安装包的应用标识、版本或签名与当前安装不兼容。"
                        else -> "更新清单或安装包校验失败，已停止更新。"
                    }
                    schedule()
                }
            }
        }
    }

    fun check() {
        if (!foreground || phase == UpdatePhase.Checking || phase == UpdatePhase.Downloading ||
            phase == UpdatePhase.Verifying) return
        main.removeCallbacks(polling)
        nextCheck = SystemClock.elapsedRealtime() + CHECK_INTERVAL
        release = null
        start(UpdatePhase.Checking) { token ->
            val found = AndroidFeed(active = { token == operation }).check()
            return@start {
                release = found.takeIf { it.newerThan(BuildConfig.VERSION_CODE) }
                phase = if (release == null) UpdatePhase.Current else UpdatePhase.Available
            }
        }
    }

    private fun apk(release: AndroidRelease) = File(app.cacheDir, "updates/" + release.sha256 + ".apk")

    fun download() {
        val selected = release ?: return
        if (!foreground || !open || phase != UpdatePhase.Available) return
        percent = 0
        start(UpdatePhase.Downloading) { token ->
            val file = apk(selected)
            val dir = requireNotNull(file.parentFile)
            if (!dir.isDirectory && !dir.mkdirs()) throw UpdateStorageError()
            dir.listFiles()?.filter { it != file && it.isFile && it.extension == "apk" }?.forEach { it.delete() }
            if (!selected.verified(file)) {
                AndroidFeed(active = { token == operation }).download(selected, file) { value ->
                    main.post { if (token == operation) percent = value }
                }
            }
            if (!validPackage(app, file, selected)) {
                file.delete()
                throw IncompatiblePackage()
            }
            return@start { phase = UpdatePhase.Ready }
        }
    }

    fun install(activity: Activity) {
        val selected = release ?: return
        if (!foreground || !open || phase != UpdatePhase.Ready) return
        if (!app.packageManager.canRequestPackageInstalls()) {
            message = "请允许 Smart Remote 安装应用，返回后再次点「安装更新」。"
            launch(activity, Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, ("package:" + app.packageName).toUri()))
            return
        }
        start(UpdatePhase.Verifying) {
            val file = apk(selected)
            require(selected.verified(file))
            if (!validPackage(app, file, selected)) throw IncompatiblePackage()
            val uri = FileProvider.getUriForFile(app, app.packageName + ".updates", file)
            val intent = Intent(Intent.ACTION_VIEW).setDataAndType(uri, "application/vnd.android.package-archive")
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            return@start {
                phase = UpdatePhase.Ready
                if (foreground && open && !activity.isFinishing && !activity.isDestroyed) launch(activity, intent)
            }
        }
    }

    private fun launch(activity: Activity, intent: Intent) {
        try {
            activity.startActivity(intent)
        } catch (_: RuntimeException) {
            message = "无法打开系统安装界面，请检查设备的安装权限或使用官方安装包。"
        }
    }

    private class IncompatiblePackage : Exception()
}
