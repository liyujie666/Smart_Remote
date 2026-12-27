package com.smartremote.lan

// The phone's device-list subscription and the desktop session have
// independent lifetimes. Only the latter ever carries input permissions.
internal enum class ConnectionStatus(val title: String, val detail: String) {
    Online("设备在线", "正在同步设备状态。可在「我的」关闭后台在线。"),
    Recovering("正在恢复账号连接", "网络恢复后将重试。点按查看状态。"),
    Connecting("正在连接电脑", "点按查看进度或取消连接。"),
    Waiting("等待电脑确认", "可切换应用，电脑需在 30 秒内确认。"),
    Locked("等待电脑解锁", "远控连接已保留，暂时停止输入和声音。"),
    Viewing("远控已连接", "点按返回远控。后台暂停输入和声音。"),
    Returning("等待返回远控", "点按返回应用，重新连接原电脑。");

    companion object {
        fun current(phase: Phase, online: Boolean, recovering: Boolean, keepOnline: Boolean,
                    desktopLocked: Boolean = false): ConnectionStatus? =
            when {
                phase == Phase.Connecting -> Connecting
                phase == Phase.Waiting -> Waiting
                phase == Phase.Viewing -> if (desktopLocked) Locked else Viewing
                !keepOnline -> null
                recovering -> Recovering
                online && phase == Phase.Resuming -> Returning
                online -> Online
                else -> null
            }
    }
}
