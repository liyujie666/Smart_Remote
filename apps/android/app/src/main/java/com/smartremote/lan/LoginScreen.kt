package com.smartremote.lan

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.selection.toggleable
import androidx.compose.ui.semantics.Role
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.font.*
import androidx.compose.ui.text.input.*
import androidx.compose.ui.unit.*

@Composable
internal fun AccountProgress(cancel: (() -> Unit)?, recovering: Boolean = false) {
    BackHandler { cancel?.invoke() }
    Box(Modifier.fillMaxSize().background(PageBlue), contentAlignment = Alignment.Center) {
        Column(Modifier.verticalScroll(rememberScrollState()).padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
            horizontalAlignment = Alignment.CenterHorizontally) {
            CircularProgressIndicator()
            Text(when {
                cancel == null -> "正在退出登录…"
                recovering -> "正在恢复账号连接…"
                else -> "正在登录…"
            }, color = Ink, fontWeight = FontWeight.Bold)
            if (cancel != null) TextButton(onClick = cancel) { Text(if (recovering) "取消重连" else "取消登录") }
        }
    }
}

internal fun compactPin(text: String) = text.filterNot { it == ':' || it.isWhitespace() }.lowercase()

internal fun serverProblem(server: String, pin: String): String? {
    if (endpoint(server) == null) return "请输入正确的账号服务器地址和端口"
    if (!validHex.matches(compactPin(pin)))
        return "请核对 64 位 SHA-256 证书指纹"
    return null
}

// A nickname belongs to the previous account on the pinned directory.
// A different account starts with the local product name instead.
internal fun signInName(account: AccountState, user: String, pin: String, fallback: String): String =
    if (account.user.isNotEmpty() && account.user.equals(user.trim(), ignoreCase = true) &&
        account.pin == compactPin(pin)) account.name else fallback

@Composable
internal fun LoginScreen(account: AccountState, model: LanModel, manual: () -> Unit) {
    val focus = LocalFocusManager.current
    val spacious = with(LocalDensity.current) { LocalWindowInfo.current.containerSize.height.toDp() >= 790.dp }
    var create by rememberSaveable { mutableStateOf(false) }
    var user by rememberSaveable(account.user) { mutableStateOf(account.user) }
    var server by rememberSaveable(account.server) { mutableStateOf(account.server) }
    var pin by rememberSaveable(account.pin) { mutableStateOf(account.pin) }
    val initialName = signInName(account, user, pin, remember { androidName() })
    var name by rememberSaveable(initialName) { mutableStateOf(initialName) }
    var keep by rememberSaveable(account.remember) { mutableStateOf(account.remember) }
    var advanced by rememberSaveable { mutableStateOf(false) }
    // Never save a password or reuse it for a different server.
    var password by remember(create, server, pin, account.busy) { mutableStateOf("") }
    if (account.busy) {
        AccountProgress(model::cancelLogin, model.recoveringAccount)
        return
    }
    val builtin = server == DefaultHub.SERVER && compactPin(pin) == DefaultHub.PIN
    val formError = signInProblem(user, password, name)
    val configError = serverProblem(server, pin)
    val enabled = formError == null && configError == null
    val submit = {
        if (enabled) {
            focus.clearFocus()
            model.login(server.trim(), compactPin(pin), user.trim().lowercase(), password, name.trim(), create, keep)
            password = ""
        }
    }
    BackHandler(advanced || create) {
        if (advanced) advanced = false else create = false
    }
    HomeColumn {
        Header { TextButton(onClick = manual) { Text("局域网直连") } }
        Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Text(if (create) "注册账号" else "连接我的电脑", color = Ink, fontSize = 27.sp, fontWeight = FontWeight.Bold)
            Text(if (create) "注册后，请在电脑和本机登录同一账号。"
                else "和电脑登录同一账号，点选在线电脑即可连接。", color = Muted, fontSize = 14.sp)
        }
        if (spacious && !advanced && account.error.isBlank() && WindowInsets.ime.getBottom(LocalDensity.current) == 0)
            Box(Modifier.width(230.dp)) { ConnectionArt() }
        Paper {
            if (!builtin && !advanced) Text("账号服务器  $server", color = Muted, fontSize = 13.sp)
            OutlinedTextField(user, { user = it }, Modifier.fillMaxWidth(),
                label = { Text("账号") }, leadingIcon = { Mark(AccountIcon.Person, Muted) },
                shape = RoundedCornerShape(12.dp), singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Ascii,
                    autoCorrectEnabled = false, imeAction = ImeAction.Next))
            key(create, server, pin) { SecretField("密码", password, { password = it }, done = submit) }
            if (create || advanced || !validName(initialName) || !validName(name.trim())) {
                OutlinedTextField(name, { name = it }, Modifier.fillMaxWidth(),
                    label = { Text("本机名称") }, leadingIcon = { Glyph(Symbol.Devices, Muted) },
                    shape = RoundedCornerShape(12.dp), singleLine = true)
            }
            if (create && password.isEmpty()) Text("账号可用 3–32 位英文字母、数字、下划线、点或短横线。密码需 10–128 个字符。",
                color = Muted, fontSize = 12.sp)
            if ((password.isNotEmpty() || !validName(name.trim())) && formError != null)
                Text(formError, color = MaterialTheme.colorScheme.error, fontSize = 13.sp)
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Row(Modifier.weight(1f).heightIn(min = 48.dp)
                    .toggleable(keep, role = Role.Checkbox, onValueChange = { keep = it }), verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(checked = keep, onCheckedChange = null)
                    Spacer(Modifier.width(8.dp))
                    Text("记住登录", fontSize = 14.sp, color = Ink)
                }
                TextButton(onClick = {
                    focus.clearFocus()
                    create = !create
                }) { Text(if (create) "去登录" else "注册新账号") }
            }
            if (account.error.isNotBlank()) Text(account.error, color = MaterialTheme.colorScheme.error)
            Submit(if (create) "注册并登录" else "登录", enabled, submit)
            Row(Modifier.fillMaxWidth().heightIn(min = 44.dp).clickable {
                focus.clearFocus()
                advanced = !advanced
            }, verticalAlignment = Alignment.CenterVertically) {
                Mark(AccountIcon.Server, Muted, 18.dp)
                Text("  服务器设置", Modifier.weight(1f), color = Muted, fontSize = 13.sp)
                Text(if (advanced) "收起" else if (builtin)
                    "内置服务器" else "自定义服务器", color = Blue, fontSize = 13.sp)
                Mark(AccountIcon.Next, Blue, 16.dp)
            }
            if (advanced) {
                OutlinedTextField(server, { server = it }, Modifier.fillMaxWidth(),
                    label = { Text("账号服务器地址") }, placeholder = { Text("IP:端口") },
                    shape = RoundedCornerShape(12.dp), singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Ascii, imeAction = ImeAction.Next))
                OutlinedTextField(pin, { pin = it }, Modifier.fillMaxWidth(),
                    label = { Text("服务器证书指纹 · SHA-256") },
                    minLines = 3, maxLines = 6, textStyle = LocalTextStyle.current.copy(
                        fontFamily = FontFamily.Monospace, fontSize = 13.sp),
                    shape = RoundedCornerShape(12.dp),
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Ascii, imeAction = ImeAction.Done))
                Text("请核对管理员提供的证书指纹。更换服务器后需重新输入密码。",
                    color = Muted, fontSize = 13.sp)
                TextButton(onClick = {
                    server = DefaultHub.SERVER
                    pin = DefaultHub.PIN
                }) { Text("恢复内置服务器") }
            }
            if (configError != null) Text(configError, color = MaterialTheme.colorScheme.error, fontSize = 13.sp)
        }
        SecureHint("本机仅用于控制电脑")
        TextButton(onClick = model.updates::show) {
            Text(model.updates.release?.let { "发现新版 v" + it.version } ?: "检查更新")
        }
    }
}
