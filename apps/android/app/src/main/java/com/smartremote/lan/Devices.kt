package com.smartremote.lan

import android.content.Context
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.*
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.*
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.*

internal enum class Availability(val label: String, val color: Color) {
    Ready("在线", Color(0xFF06B47E)),
    Busy("忙碌", Color(0xFFF4A331)),
    Offline("离线", Color(0xFF9AA9BF)),
    Controller("仅主控", Color(0xFF06B47E))
}

internal val AccountDevice.availability get() = when {
    !online -> Availability.Offline
    !canHost -> Availability.Controller
    busy -> Availability.Busy
    else -> Availability.Ready
}

internal fun visibleDevices(devices: List<AccountDevice>, localId: String, pinned: String = "") =
    devices.filter { it.id != localId }
        .sortedWith(compareBy({ it.availability.ordinal }, { it.id != pinned }, { it.name.lowercase() }, { it.id }))

// A legacy directory can omit all metadata on offline rows. A device name can
// be changed by the user and hosting permissions don't tell us the form factor.
internal val AccountDevice.typeLabel get() = when (deviceType) {
    "computer" -> "电脑"
    "phone" -> "手机"
    "tablet" -> "平板"
    else -> when (platform.lowercase()) {
        "windows", "win32", "win" -> "电脑"
        "android", "ios", "harmonyos" -> "移动设备"
        else -> ""
    }
}

internal val AccountDevice.typeIcon get() = when (typeLabel) {
    "电脑" -> Symbol.PC
    "手机" -> Symbol.Phone
    "平板" -> Symbol.Tablet
    else -> Symbol.Devices
}

internal val AccountDevice.systemLabel get() = system.ifBlank {
    when (platform.lowercase()) {
        "android" -> "Android"
        "windows", "win32", "win" -> "Windows"
        "ios" -> "iOS"
        "harmonyos" -> "HarmonyOS"
        else -> platform
    }
}

internal val AccountDevice.productLabel get() = when {
    model.startsWith(brand, ignoreCase = true) -> model
    else -> "$brand $model".trim()
}

@Composable
internal fun DeviceList(account: AccountState, model: LanModel, add: () -> Unit) {
    val context = LocalContext.current
    val prefs = remember { context.getSharedPreferences("device-view", Context.MODE_PRIVATE) }
    val pinKey = "pin." + account.id
    var pinned by remember(pinKey) { mutableStateOf(prefs.getString(pinKey, "").orEmpty()) }
    var compact by remember { mutableStateOf(prefs.getBoolean("compact", false)) }
    val devices = remember(account.devices, account.id, pinned) { visibleDevices(account.devices, account.id, pinned) }
    val count = devices.count { it.availability == Availability.Ready }
    var selected by remember { mutableStateOf<String?>(null) }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        if (largeAccountText()) {
            Column(Modifier.weight(1f)) {
                Title("我的设备")
                Text("$count 台可连接", color = Muted, fontSize = 13.sp)
            }
        } else {
            Text("我的设备", color = Ink, fontSize = 27.sp, fontWeight = FontWeight.Bold)
            Text("  $count 台可连接", Modifier.weight(1f), color = Color(0xFF4D6284), fontSize = 13.sp)
        }
        IconButton(onClick = {
            compact = !compact
            prefs.edit().putBoolean("compact", compact).apply()
        }, modifier = Modifier.semantics {
            contentDescription = if (compact) "切换卡片视图" else "切换列表视图"
        }) { Mark(if (compact) AccountIcon.Grid else AccountIcon.List, Muted) }
    }
    if (devices.isEmpty()) {
        ConnectionArt()
        Paper {
            Text("添加第一台电脑", fontSize = 18.sp, fontWeight = FontWeight.Bold)
            Text("在 Windows 电脑上打开 Smart Remote，登录账号 " + account.user +
                " 后就能在这里连接。", color = Muted, fontSize = 14.sp)
            Submit("添加设备", true, add)
        }
    } else {
        val heroId = devices.find { it.id == pinned }?.id
            ?: devices.firstOrNull { it.availability == Availability.Ready || it.cover != null }?.id
        Column(Modifier.fillMaxWidth().then(if (compact) Modifier.clip(RoundedCornerShape(20.dp)) else Modifier),
            verticalArrangement = Arrangement.spacedBy(if (compact) 0.dp else 13.dp)) {
            devices.forEachIndexed { index, device ->
                key(device.id) {
                    if (compact && index != 0) HorizontalDivider(color = DividerColor)
                    DeviceCard(device, compact, !compact && device.id == heroId, device.id == pinned,
                        show = { selected = device.id }, call = { model.call(device.id) })
                }
            }
        }
    }
    // Resolve the identity again on every directory push. An online/offline
    // change must also invalidate a pending removal or call in the sheet.
    val device = devices.find { it.id == selected }
    if (device != null) key(device.id) {
        DeviceSheet(device, pinned == device.id, model, onPin = {
            pinned = if (device.id == pinned) "" else device.id
            prefs.edit().putString(pinKey, pinned).apply()
        }, dismiss = { selected = null })
    } else if (selected != null) LaunchedEffect(selected) { selected = null }
}

@Composable
private fun DeviceCard(device: AccountDevice, compact: Boolean, hero: Boolean, pinned: Boolean,
                       show: () -> Unit, call: () -> Unit) {
    val width = with(LocalDensity.current) { LocalWindowInfo.current.containerSize.width.toDp() }
    val narrow = width <= 360.dp
    val ready = device.availability == Availability.Ready
    val separateCall = ready && largeAccountText()
    val tight = narrow || (!hero && ready && !separateCall && width < 400.dp)
    Surface(onClick = show, modifier = Modifier.fillMaxWidth(),
        shape = if (compact) RectangleShape else RoundedCornerShape(20.dp),
        color = Color.White, shadowElevation = if (compact) 0.dp else 2.dp) {
        Column {
            if (hero) {
                val height = with(LocalDensity.current) {
                    (LocalWindowInfo.current.containerSize.height.toDp() * .21f).coerceIn(140.dp, 194.dp)
                }
                Box(Modifier.fillMaxWidth().height(height)) {
                    Cover(Modifier.matchParentSize(), device, large = true)
                    if (pinned) Row(Modifier.padding(start = 14.dp, top = 12.dp)
                        .background(Ink.copy(alpha = .6f), CircleShape).padding(horizontal = 10.dp, vertical = 5.dp),
                        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                        Glyph(Symbol.Pin, Color.White, 14.dp)
                        Text("置顶", fontSize = 12.sp, lineHeight = 18.sp, color = Color.White)
                    }
                    MoreButton(show, Modifier.align(Alignment.TopEnd).padding(top = 4.dp, end = 6.dp), overlay = true)
                }
            }
            Row(Modifier.fillMaxWidth().heightIn(min = if (narrow) 75.dp else 83.dp)
                .padding(start = if (hero) 17.dp else 14.dp, end = if (hero) 17.dp else 3.dp,
                    top = 10.dp, bottom = 10.dp), verticalAlignment = Alignment.CenterVertically) {
                if (compact || hero || (!device.canHost && device.cover == null)) {
                    Box(Modifier.size(44.dp).background(LightBlue, RoundedCornerShape(14.dp)),
                        contentAlignment = Alignment.Center) {
                        Glyph(device.typeIcon, if (device.online) Blue else Muted, 23.dp)
                    }
                } else Cover(Modifier.width(if (tight) 59.dp else 78.dp).height(50.dp)
                    .clip(RoundedCornerShape(10.dp)), device)
                Column(Modifier.weight(1f).padding(start = if (tight) 7.dp else 11.dp, end = 6.dp),
                    verticalArrangement = Arrangement.spacedBy(3.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        if (!hero && pinned) Glyph(Symbol.Pin, Blue, 15.dp)
                        Text(device.name, color = Ink, fontWeight = FontWeight.Bold,
                            fontSize = if (hero) 17.sp else 16.sp, lineHeight = 22.sp,
                            maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                    AvailabilityLabel(device)
                }
                if (ready && !separateCall) {
                    Button(onClick = call, shape = RoundedCornerShape(12.dp),
                        colors = ButtonDefaults.buttonColors(containerColor = if (hero) Blue else LightBlue,
                            contentColor = if (hero) Color.White else Blue),
                        contentPadding = PaddingValues(horizontal = if (hero && !narrow) 18.dp else 12.dp,
                            vertical = if (hero) 11.dp else 7.dp)) {
                        Text("连接", fontWeight = FontWeight.Bold, fontSize = if (hero) 15.sp else 14.sp)
                        if (hero) {
                            Spacer(Modifier.width(6.dp))
                            Glyph(Symbol.Diagonal, Color.White, 17.dp)
                        }
                    }
                }
                if (!hero) MoreButton(show)
            }
            if (separateCall) Box(Modifier.fillMaxWidth().padding(start = 14.dp, end = 14.dp, bottom = 14.dp)) {
                Submit("连接", true, call)
            }
        }
    }
}

@Composable
private fun MoreButton(show: () -> Unit, modifier: Modifier = Modifier, overlay: Boolean = false) {
    IconButton(onClick = show, modifier = modifier.semantics { contentDescription = "设备详情" }) {
        if (overlay) Box(Modifier.size(31.dp).background(Ink.copy(alpha = .55f), CircleShape),
            contentAlignment = Alignment.Center) { Glyph(Symbol.More, Color.White, 21.dp) }
        else Glyph(Symbol.More, Muted, 21.dp)
    }
}

@Composable
private fun AvailabilityLabel(device: AccountDevice) {
    val state = device.availability
    val system = remember(device.system, device.platform) {
        compactSystemLabel(device.system, device.platform)
    }.ifBlank { device.typeLabel }
    // Keep the system and its version together when the inline actions leave too little room.
    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(5.dp)) {
            Box(Modifier.size(7.dp).background(state.color, CircleShape))
            Text(state.label, color = Muted, fontSize = 12.sp, lineHeight = 16.sp)
        }
        if (system.isNotBlank()) Text(system, color = Muted, fontSize = 12.sp, lineHeight = 16.sp)
    }
}

@Composable
private fun Cover(modifier: Modifier, device: AccountDevice, large: Boolean = false) {
    val bitmap = device.cover
    if (bitmap != null) {
        val image = remember(bitmap) { bitmap.asImageBitmap() }
        Image(image, device.name + "的壁纸", modifier, contentScale = ContentScale.Crop,
            alpha = if (device.online) 1f else .65f)
    } else {
        Box(modifier.background(Brush.linearGradient(listOf(Color(0xFFE3F1FF), Color(0xFFC5D8FF)))),
            contentAlignment = Alignment.Center) { Glyph(device.typeIcon, Blue, if (large) 46.dp else 24.dp) }
    }
}

@Composable
internal fun DeviceInfo(device: AccountDevice, number: String = device.number) {
    SelectionContainer {
        Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
            if (deviceNumber.matches(number)) InfoLine("设备 ID", groupedNumber(number))
            InfoLine("设备类型", device.typeLabel.ifBlank { "未提供" })
            if (device.brand.isNotBlank()) InfoLine("品牌", device.brand)
            if (device.model.isNotBlank()) InfoLine("型号", device.model)
            InfoLine("系统", device.systemLabel.ifBlank { "未提供" })
        }
    }
}

@Composable
internal fun InfoLine(label: String, value: String) {
    if (largeAccountText()) Column(Modifier.fillMaxWidth()) {
        Text(label, color = Muted, fontSize = 14.sp)
        Text(value, color = Ink, fontSize = 14.sp)
    } else Row(Modifier.fillMaxWidth()) {
        Text(label, color = Muted, fontSize = 14.sp, modifier = Modifier.widthIn(min = 86.dp))
        Text(value, color = Ink, fontSize = 14.sp)
    }
}

@Composable
private fun DeviceSheet(device: AccountDevice, pinned: Boolean, model: LanModel,
                        onPin: () -> Unit, dismiss: () -> Unit) {
    var rename by remember(device.busy) { mutableStateOf(false) }
    var removing by remember(device.online) { mutableStateOf(false) }
    if (removing && !device.online) {
        AlertDialog(onDismissRequest = { removing = false }, title = { Text("移除离线设备？") },
            text = { Text("将从当前账号移除「" + device.name + "」。设备重新登录后会再次出现在列表中。") },
            confirmButton = {
                TextButton(onClick = { dismiss(); model.removeDevice(device.id) }) {
                    Text("移除设备", color = MaterialTheme.colorScheme.error)
                }
            }, dismissButton = { TextButton(onClick = { removing = false }) { Text("取消") } })
    } else if (rename && !device.busy) {
        var input by remember { mutableStateOf(device.name) }
        val name = input.trim()
        HomeSheet("修改名称", dismiss) {
            OutlinedTextField(input, { if (it.length <= 48) input = it }, Modifier.fillMaxWidth(),
                label = { Text("设备名称") }, singleLine = true, shape = RoundedCornerShape(13.dp))
            if (!validName(name)) Text("名称限 1–48 个字符，不能含 < > & 或控制字符。", color = MaterialTheme.colorScheme.error)
            Submit("保存名称", validName(name) && name != device.name) {
                dismiss()
                model.renameDevice(device.id, name)
            }
        }
    } else {
        HomeSheet("设备详情", dismiss) {
            InfoLine("设备名称", device.name)
            if (device.cover != null) Cover(Modifier.fillMaxWidth().aspectRatio(2.2f)
                .clip(RoundedCornerShape(14.dp)), device)
            AvailabilityLabel(device)
            DeviceInfo(device)
            val explanation = when {
                !device.canHost -> "这台设备仅能发起连接，无法接收远程控制。"
                !device.online -> "请检查设备是否开机、网络是否正常，并确认已登录同一账号。"
                device.busy -> "设备正在另一个会话中，结束后即可连接。"
                else -> "电脑会按授权设置允许或询问本次控制请求。"
            }
            Text(explanation, color = Muted, fontSize = 14.sp)
            Column {
                if (!device.busy) HomeLink("修改名称", Symbol.Edit) { rename = true }
                HomeLink(if (pinned) "取消置顶" else "置顶设备", Symbol.Pin) {
                    onPin()
                    dismiss()
                }
                if (!device.online) HomeLink("移除离线设备", Symbol.Remove, danger = true) { removing = true }
            }
            if (device.availability == Availability.Ready) Submit("连接", true) {
                dismiss()
                model.call(device.id)
            }
        }
    }
}
