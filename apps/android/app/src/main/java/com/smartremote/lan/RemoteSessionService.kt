package com.smartremote.lan

import android.app.Application
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Intent
import android.os.Build
import android.util.Log
import androidx.lifecycle.ViewModelProvider
import androidx.lifecycle.ViewModelStore
import androidx.lifecycle.ViewModelStoreOwner

// There is one remote task. Its live sockets and decoders must outlive a
// discarded Activity, but never survive task removal or restart on their own.
class RemoteApplication : Application(), ViewModelStoreOwner {
    override val viewModelStore = ViewModelStore()
    internal var connectionService: RemoteSessionService? = null
    private var taskId = -1
    internal var current: LanModel? = null
        private set

    internal fun attach(task: Int): LanModel {
        if (taskId != task) release(taskId)
        taskId = task
        return current ?: ViewModelProvider(this,
            ViewModelProvider.AndroidViewModelFactory.getInstance(this))[LanModel::class.java].also { current = it }
    }

    internal fun release(task: Int) {
        if (taskId != task) return
        viewModelStore.clear()
        current = null
        taskId = -1
    }

    internal fun task() = taskId
}

class RemoteSessionService : Service() {
    private val channel = "remote_session"
    private var task = -1

    override fun onBind(intent: Intent?) = null

    private var showing: ConnectionStatus? = null

    private fun notification(status: ConnectionStatus): Notification {
        val resume = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        return Notification.Builder(this, channel)
            .setSmallIcon(R.drawable.ic_session)
            .setContentTitle("Smart Remote · " + status.title)
            .setContentText(status.detail)
            .setContentIntent(resume)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .apply {
                if (Build.VERSION.SDK_INT >= 31)
                    setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
            }.build()
    }

    // Already running. A background change of phase must not start a new FGS.
    internal fun refresh(status: ConnectionStatus) {
        if (showing == status) return
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS)
                != android.content.pm.PackageManager.PERMISSION_GRANTED) return
        getSystemService(NotificationManager::class.java).notify(1, notification(status))
        showing = status
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val app = application as RemoteApplication
        task = app.task()
        val status = app.current?.connectionStatus
        val info = NotificationChannel(channel, "设备在线与远控", NotificationManager.IMPORTANCE_LOW)
        getSystemService(NotificationManager::class.java).createNotificationChannel(info)
        try {
            // A cancelled call can race delivery of startForegroundService.
            startForeground(1, notification(status ?: ConnectionStatus.Connecting))
            if (status == null) stopSelf(startId)
            else {
                showing = status
                app.connectionService = this
            }
        } catch (error: IllegalStateException) {
            Log.w("SRSession", "Foreground connection unavailable", error)
            app.current?.serviceUnavailable()
            stopSelf(startId)
        } catch (error: SecurityException) {
            Log.w("SRSession", "Foreground connection denied", error)
            app.current?.serviceUnavailable()
            stopSelf(startId)
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        val app = application as RemoteApplication
        if (app.connectionService === this) {
            app.connectionService = null
            app.current?.serviceUnavailable()
        }
        super.onDestroy()
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        (application as RemoteApplication).release(task)
        stopSelf()
    }
}
