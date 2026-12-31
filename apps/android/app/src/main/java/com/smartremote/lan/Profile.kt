package com.smartremote.lan

import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.*

private enum class ProfilePanel { Account, Local, Quality, Guide, Feedback, Records, About, Logout }

@Composable
internal fun Profile(account: AccountState, model: LanModel, logout: () -> Unit) {
    val feedback = model.feedback
    var panel by remember { mutableStateOf<ProfilePanel?>(null) }
    val close = { panel = null }
    val local = account.localDevice
    val tablet = local?.deviceType == "tablet"
    val deviceIcon = if (tablet) Symbol.Tablet else Symbol.Phone
    val limit = model.state.limit

    Surface(onClick = { panel = ProfilePanel.Account }, shape = RoundedCornerShape(20.dp),
        color = Color.White, shadowElevation = 2.dp) {
        Row(Modifier.fillMaxWidth().padding(horizontal = 17.dp, vertical = 20.dp),
            horizontalArrangement = Arrangement.spacedBy(14.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.size(54.dp).background(Brush.linearGradient(listOf(Color(0xFF70A8FF),
                Color(0xFF3355EE))), CircleShape), contentAlignment = Alignment.Center) {
                Text(account.user.take(1).uppercase(), color = Color.White, fontSize = 21.sp, fontWeight = FontWeight.Bold)
            }
            Column(Modifier.weight(1f)) {
                Text(account.user, color = Ink, fontWeight = FontWeight.Bold, fontSize = 21.sp,
                    maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text("已登录 · 账号管理", color = Muted, fontSize = 13.sp)
            }
            Box(Modifier.size(44.dp).background(LightBlue, RoundedCornerShape(14.dp)),
                contentAlignment = Alignment.Center) { Glyph(deviceIcon, Blue) }
        }
    }
    ProfileGroup("本机") {
        HomeLink(if (tablet) "我的平板" else "我的手机", deviceIcon, "Android") { panel = ProfilePanel.Local }
        HorizontalDivider(color = DividerColor)
        HomeLink("画面设置", Symbol.Quality, displayLimit(limit)) { panel = ProfilePanel.Quality }
        HorizontalDivider(color = DividerColor)
        Row(Modifier.fillMaxWidth().padding(vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                Text("后台在线", color = Ink, fontSize = 16.sp, fontWeight = FontWeight.Medium)
                Text("切换应用后继续同步设备状态，会增加耗电。移除任务或退出登录后停止。",
                    color = Muted, fontSize = 13.sp, lineHeight = 19.sp)
            }
            Switch(checked = model.preferences.keepOnline, onCheckedChange = model::keepOnline,
                modifier = Modifier.semantics { contentDescription = "后台在线" })
        }
    }
    ProfileGroup("帮助与反馈") {
        HomeLink("手势指南", Symbol.Hand) { panel = ProfilePanel.Guide }
        HorizontalDivider(color = DividerColor)
        HomeLink("意见反馈", Symbol.Feedback) { panel = ProfilePanel.Feedback }
        HorizontalDivider(color = DividerColor)
        HomeLink("检查更新", Symbol.Update, model.updates.release?.let { "发现 v" + it.version }
            ?: "v" + BuildConfig.VERSION_NAME, action = model.updates::show)
        HorizontalDivider(color = DividerColor)
        HomeLink("关于 Smart Remote", Symbol.Info) { panel = ProfilePanel.About }
    }

    when (panel) {
        ProfilePanel.Account -> HomeSheet("账号管理", close) {
            InfoLine("当前账号", account.user)
            InfoLine("账号服务器", account.server)
            Text("退出登录后可以更换账号或服务器。", color = Muted, fontSize = 14.sp)
            HomeLink("退出登录", Symbol.Power, danger = true) { panel = ProfilePanel.Logout }
        }
        ProfilePanel.Logout -> AlertDialog(onDismissRequest = close, title = { Text("退出登录？") },
            text = { Text("将退出账号 " + account.user + "，下次登录需要重新输入密码。") },
            confirmButton = { TextButton(onClick = logout) { Text("退出登录") } },
            dismissButton = { TextButton(onClick = close) { Text("取消") } })
        ProfilePanel.Local -> HomeSheet("本机详情", close) {
            InfoLine("设备名称", account.name)
            if (local != null) DeviceInfo(local, account.number)
            else if (account.number.isNotBlank()) SelectionContainer { InfoLine("设备 ID", groupedNumber(account.number)) }
            Text("本机只能发起连接，无法接收远程控制。", color = Muted, fontSize = 14.sp)
        }
        ProfilePanel.Quality -> HomeSheet("画面设置", close) {
            Text("视频分辨率上限", fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
            val sizes = listOf(720, 1080, 1440)
            Choices(sizes.map(::displayLimit), sizes.indexOf(limit)) { model.limit(sizes[it]) }
            Text("电脑允许调整画质时，连接后会应用此上限。电脑的显示分辨率保持不变。", color = Muted, fontSize = 14.sp)
            Submit("完成", true, close)
        }
        ProfilePanel.Guide -> HomeSheet("手势指南", close) {
            GuideLine("屏幕触控", "轻点目标左击，长按松手右击。拖动虚拟鼠标可微调光标。")
            GuideLine("触控板与鼠标指针", "滑动移动光标，轻点左击，双指轻点右击。触控板上长按后滑动可拖拽。鼠标指针下，稍按再滑动，或轻点后立即在原处滑动，即可拖选。")
            GuideLine("滚动与缩放", "在触控板或鼠标指针模式下，双指上下滑动可滚动页面。也可以直接滑动滚轮。在画面上双指捏合可缩放桌面。")
            GuideLine("输入文字", "先点电脑输入框。用手机键盘点候选词或按空格，文字就会出现在电脑上。回车触发电脑回车，换行发送 Shift + 回车。也可以切换到电脑键盘。")
            GuideLine("常用键", "在远控设置中自定义工具栏和常用键。单击 Ctrl 用一次，双击锁定后可连续点选多个文件，点顶部蓝色标记解除。")
            GuideLine("横屏鼠标指针", "按住左键直接拖动，或按住左键用另一根手指滑动画面。松开左键结束拖选。滚轮拖得越远越快，松手即停。在「设置 → 调整按键位置」中可移动三个按键。")
        }
        ProfilePanel.Feedback -> FeedbackSheet(feedback, account.server, model::submitFeedback, close) {
            panel = ProfilePanel.Records
        }
        ProfilePanel.Records -> HomeSheet("反馈记录", close) {
            Text("这里显示本次登录期间最近 20 条已送达的反馈。", fontSize = 13.sp, color = Muted)
            for ((_, kind, text) in feedback.records) {
                Column(Modifier.fillMaxWidth().background(FieldBackground, RoundedCornerShape(14.dp)).padding(15.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(kind.label, color = Blue, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
                    SelectionContainer { Text(text, color = Ink, fontSize = 15.sp) }
                }
            }
            Submit("完成", true, close)
        }
        ProfilePanel.About -> AboutSheet(close)
        null -> Unit
    }
}

@Composable
private fun ProfileGroup(title: String, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.fillMaxWidth().padding(top = 7.dp), verticalArrangement = Arrangement.spacedBy(9.dp)) {
        Text(title, Modifier.padding(start = 4.dp), color = Muted, fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
        Surface(shape = RoundedCornerShape(20.dp), color = Color.White, shadowElevation = 2.dp) {
            Column(Modifier.padding(horizontal = 16.dp), content = content)
        }
    }
}

@Composable
private fun GuideLine(label: String, explanation: String) {
    Column {
        Text(label, color = Ink, fontWeight = FontWeight.SemiBold)
        Text(explanation, color = Muted, fontSize = 14.sp)
    }
}

@Composable
internal fun AboutSheet(close: () -> Unit) {
    val context = LocalContext.current
    val version = remember(context) {
        @Suppress("DEPRECATION")
        context.packageManager.getPackageInfo(context.packageName, 0).versionName.orEmpty()
    }
    HomeSheet("关于 Smart Remote", close) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Brand()
            Text("Smart Remote  $version", fontWeight = FontWeight.Bold)
        }
        Text("在 Android 设备上连接 Windows 电脑，支持同账号设备、验证码协助和局域网直连。", color = Muted)
        Submit("知道了", true, close)
    }
}

private fun displayLimit(height: Int) = if (height == 1440) "2K" else height.toString() + "p"

@Composable
private fun Choices(labels: List<String>, selected: Int, choose: (Int) -> Unit) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        labels.forEachIndexed { index, label ->
            val chosen = index == selected
            Surface(selected = chosen, onClick = { choose(index) }, modifier = Modifier.weight(1f),
                shape = RoundedCornerShape(12.dp), color = if (chosen) LightBlue else Color(0xFFEFF3FA),
                border = if (chosen) BorderStroke(1.dp, Blue) else null) {
                Box(Modifier.heightIn(min = 44.dp), contentAlignment = Alignment.Center) {
                    Text(label, color = if (chosen) Blue else Muted, fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
                }
            }
        }
    }
}

@Composable
private fun FeedbackSheet(feedback: Feedback, server: String, submit: () -> Unit,
                          close: () -> Unit, showRecords: () -> Unit) {
    val focus = androidx.compose.ui.platform.LocalFocusManager.current
    HomeSheet("意见反馈", close) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text("反馈类型", Modifier.weight(1f), fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
            if (feedback.records.isNotEmpty()) TextButton(onClick = showRecords) { Text("反馈记录") }
        }
        Choices(FeedbackType.entries.map { it.label }, feedback.kind.ordinal) {
            feedback.edit(feedback.draft, FeedbackType.entries[it])
        }
        Text("反馈内容", fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
        val interaction = remember { MutableInteractionSource() }
        val focused by interaction.collectIsFocusedAsState()
        val shape = RoundedCornerShape(13.dp)
        BasicTextField(feedback.draft, { feedback.edit(it) },
            Modifier.fillMaxWidth().background(FieldBackground, shape)
                .border(1.dp, if (focused) Blue else DividerColor, shape)
                .padding(horizontal = 14.dp, vertical = 10.dp).semantics { contentDescription = "反馈内容" },
            readOnly = feedback.pending, minLines = 4, maxLines = 5, interactionSource = interaction,
            textStyle = LocalTextStyle.current.copy(fontSize = 15.sp, lineHeight = 24.sp, color = Ink),
            cursorBrush = SolidColor(Blue), decorationBox = { input ->
                Column {
                    Box(Modifier.fillMaxWidth().heightIn(min = 106.dp)) {
                        if (feedback.draft.isEmpty()) Text(feedback.kind.prompt, fontSize = 15.sp, color = Muted)
                        input()
                    }
                    Text(feedback.draft.length.toString() + " / 500", Modifier.align(Alignment.End),
                        color = Muted, fontSize = 12.sp)
                }
            })
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            Mark(AccountIcon.Security, Blue, 16.dp)
            Text(if (feedback.supported) "将提交至 $server，管理员可见账号、设备标识和反馈内容。请勿填写密码或验证码。"
                else "当前账号服务器暂不支持反馈，请联系管理员升级服务。你的内容尚未发送。",
                fontSize = 12.sp, lineHeight = 18.sp, color = Muted)
        }
        if (feedback.status.isNotEmpty()) {
            Text(feedback.status, fontSize = 14.sp,
                color = if (feedback.draft.isEmpty()) Blue else MaterialTheme.colorScheme.error)
        }
        Submit(if (feedback.pending) "正在提交…" else "提交反馈",
            feedback.supported && !feedback.pending && feedback.draft.isNotBlank()) {
            focus.clearFocus()
            submit()
        }
    }
}
