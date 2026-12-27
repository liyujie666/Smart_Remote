package com.smartremote.lan

import android.app.Activity
import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.util.Locale

@Composable
internal fun UpdateSheet(updates: AndroidUpdater, activity: Activity) {
    val phase = updates.phase
    val release = updates.release
    HomeSheet("检查更新", updates::dismiss) {
        InfoLine("当前版本", "v" + BuildConfig.VERSION_NAME)
        if (release != null) {
            InfoLine("新版本", "v" + release.version)
            InfoLine("安装包", String.format(Locale.ROOT, "%.1f MiB", release.size / 1048576.0))
            if (release.notes.isNotBlank()) Text(release.notes, color = Ink, fontSize = 14.sp)
        }
        if (updates.message.isNotBlank()) Text(updates.message, color = MaterialTheme.colorScheme.error)
        when (phase) {
            UpdatePhase.Idle -> Submit("重新检查", true, updates::check)
            UpdatePhase.Current -> {
                Text("已是最新版本", color = Blue)
                Submit("完成", true, updates::dismiss)
            }
            UpdatePhase.Checking, UpdatePhase.Downloading, UpdatePhase.Verifying -> {
                if (phase == UpdatePhase.Downloading) {
                    Text(if (updates.percent == 100) "正在校验安装包…" else "正在下载 " + updates.percent + "%")
                    LinearProgressIndicator(progress = { updates.percent / 100f }, modifier = Modifier.fillMaxWidth())
                } else {
                    Text(if (phase == UpdatePhase.Checking) "正在检查新版本…" else "正在核对安装包…")
                    LinearProgressIndicator(Modifier.fillMaxWidth())
                }
                OutlinedButton(onClick = updates::cancel, modifier = Modifier.fillMaxWidth()) { Text("取消") }
            }
            UpdatePhase.Available -> {
                Submit("下载更新", true, updates::download)
                TextButton(onClick = updates::check) { Text("重新检查") }
            }
            UpdatePhase.Ready -> {
                Text("安装包已验证，请在系统界面中确认安装。", color = Muted, fontSize = 14.sp)
                Submit("安装更新", true) { updates.install(activity) }
            }
        }
        HorizontalDivider(color = DividerColor)
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text("自动检查更新", fontWeight = FontWeight.Medium, color = Ink)
                Text("前台空闲时每 6 小时检查一次，不会自动下载。优先使用阿里云，网络不可用时尝试 GitHub。",
                    fontSize = 13.sp, lineHeight = 19.sp, color = Muted)
            }
            Switch(checked = updates.automatic, onCheckedChange = updates::autoCheck)
        }
    }
}
