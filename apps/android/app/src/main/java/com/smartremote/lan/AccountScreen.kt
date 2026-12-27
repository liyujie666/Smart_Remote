package com.smartremote.lan

import androidx.activity.compose.BackHandler
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.draw.rotate
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.*
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.*
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.*

internal enum class HomePage(val title: String) {
    Devices("我的设备"), Assist("远程协助"), Profile("我的"), Manual("局域网直连")
}

@Composable
internal fun largeAccountText() = with(LocalDensity.current) {
    val width = LocalWindowInfo.current.containerSize.width.toDp()
    fontScale >= 1.5f || (fontScale >= 1.2f && width < 380.dp)
}

internal val DividerColor = Color(0xFFE6ECF5)
internal val FieldBackground = Color(0xFFF8FAFF)

@Composable
internal fun HomeColumn(assist: Boolean = false, content: @Composable ColumnScope.() -> Unit) {
    val width = with(LocalDensity.current) { LocalWindowInfo.current.containerSize.width.toDp() }
    val gutter = if (width <= 360.dp) 15.dp else 20.dp
    Box(Modifier.fillMaxSize().drawBehind {
        drawRect(Brush.verticalGradient(listOf(Color(0xFFEAF1FF), Color(0xFFF4F7FC)), endY = 330.dp.toPx()))
        if (assist) drawRect(Brush.radialGradient(listOf(Color(0xFFCFE0FF), Color.Transparent),
            center = Offset(size.width * .58f, 220.dp.toPx()), radius = 240.dp.toPx()))
    }, contentAlignment = Alignment.TopCenter) {
        Column(Modifier.widthIn(max = 550.dp).fillMaxWidth().verticalScroll(rememberScrollState())
            .padding(horizontal = gutter, vertical = 13.dp), horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(14.dp), content = content)
    }
}

@Composable
internal fun Header(actions: @Composable RowScope.() -> Unit = {}) {
    Row(Modifier.fillMaxWidth().heightIn(min = 52.dp), verticalAlignment = Alignment.CenterVertically) {
        Brand()
        Spacer(Modifier.width(9.dp))
        Text("Smart Remote", Modifier.weight(1f), fontSize = 19.sp, fontWeight = FontWeight.Bold,
            color = Ink, letterSpacing = (-.6).sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
        actions()
    }
}

@Composable
internal fun Title(text: String) {
    Box(Modifier.fillMaxWidth().heightIn(min = 44.dp), contentAlignment = Alignment.CenterStart) {
        Text(text, fontSize = 27.sp, fontWeight = FontWeight.Bold, color = Ink)
    }
}

@Composable
internal fun AccountHome(account: AccountState, model: LanModel, page: HomePage,
                         changePage: (HomePage) -> Unit, target: String, changeTarget: (String) -> Unit) {
    val focus = LocalFocusManager.current
    val state = model.state
    val error = account.error.ifBlank { if (state.accountCall) state.error else "" }
    val errorPage = remember(error) { page }
    var help by remember(account.id, page) { mutableStateOf(false) }
    val go: (HomePage) -> Unit = {
        focus.clearFocus()
        help = false
        changePage(it)
    }
    BackHandler(page != HomePage.Devices) { go(HomePage.Devices) }
    Column(Modifier.fillMaxSize()) {
        BoxWithConstraints(Modifier.weight(1f).fillMaxWidth()) {
            val pageHeight = maxHeight
            key(account.id, page) {
                HomeColumn(assist = page == HomePage.Assist) {
                    Header {
                        if (page == HomePage.Devices) {
                            var refresh by remember { mutableIntStateOf(0) }
                            val rotation by animateFloatAsState(refresh * 360f, tween(550), label = "刷新设备")
                            IconButton(onClick = {
                                refresh++
                                model.refreshDevices()
                            }, modifier = Modifier.rotate(rotation).semantics { contentDescription = "刷新设备" }) {
                                Mark(AccountIcon.Refresh, Ink, 20.dp)
                            }
                            IconButton(onClick = { help = true },
                                modifier = Modifier.semantics { contentDescription = "添加设备" }) {
                                Box(Modifier.size(32.dp).background(Blue, CircleShape), contentAlignment = Alignment.Center) {
                                    Glyph(Symbol.Plus, Color.White, 21.dp)
                                }
                            }
                        } else {
                            IconButton(onClick = { help = true },
                                modifier = Modifier.semantics { contentDescription = "帮助" }) { Glyph(Symbol.Help, Ink) }
                        }
                    }
                    if (page != HomePage.Devices) Title(page.title)
                    if (page == HomePage.Devices && model.updates.release != null)
                        TextButton(onClick = model.updates::show) {
                            Glyph(Symbol.Update, Blue, 17.dp)
                            Text("  发现新版 v" + model.updates.release?.version + "，查看更新")
                        }
                    if (page == errorPage && error.isNotBlank())
                        Text(error, Modifier.fillMaxWidth(), color = MaterialTheme.colorScheme.error)
                    when (page) {
                        HomePage.Devices -> DeviceList(account, model) { help = true }
                        HomePage.Assist -> Assistance(pageHeight, account.number, target, changeTarget, model::assist)
                        HomePage.Profile -> Profile(account, model) {
                            go(HomePage.Devices)
                            model.logout()
                        }
                        HomePage.Manual -> Unit
                    }
                }
            }
        }
        if (WindowInsets.ime.getBottom(LocalDensity.current) == 0) {
            HorizontalDivider(color = DividerColor)
            NavigationBar(Modifier.fillMaxWidth(), containerColor = Color.White, tonalElevation = 0.dp,
                windowInsets = WindowInsets(0, 0, 0, 0)) {
                for (tab in listOf(HomePage.Devices, HomePage.Assist, HomePage.Profile)) {
                    val tint = if (tab == page) Blue else Muted
                    NavigationBarItem(tab == page, { go(tab) },
                        icon = {
                            when (tab) {
                                HomePage.Devices -> Glyph(Symbol.PC, tint, 23.dp)
                                HomePage.Assist -> Mark(AccountIcon.Assist, tint, 23.dp)
                                else -> Mark(AccountIcon.Person, tint, 23.dp)
                            }
                        }, label = { Text(tab.title, color = tint, fontSize = 12.sp,
                            fontWeight = if (tab == page) FontWeight.Bold else FontWeight.Medium) },
                        colors = NavigationBarItemDefaults.colors(indicatorColor = Color(0xFFE6EEFF)))
                }
            }
        }
    }
    if (help) {
        val close = { help = false }
        when (page) {
            HomePage.Devices -> HomeSheet("添加设备", close) {
                Text("在 Windows 电脑上打开 Smart Remote，登录同一账号后，电脑会自动出现在「我的设备」。", color = Muted)
                HomeLink("连接其他账号的电脑", Symbol.Devices) { go(HomePage.Assist) }
                HomeLink("局域网直连", Symbol.Signal) { go(HomePage.Manual) }
                Submit("知道了", true, close)
            }
            HomePage.Assist -> HomeSheet("如何发起协助？", close) {
                Text("1. 请对方在 Windows 电脑上登录 Smart Remote，在「远程协助」中开启接收。")
                Text("2. 输入对方的 9 位设备 ID 和 6 位临时验证码。验证码默认 5 分钟内有效，只能使用一次。")
                Text("3. 对方在电脑上确认后即可连接。对方可以允许控制或仅允许查看。")
                Submit("知道了", true, close)
            }
            HomePage.Profile -> AboutSheet(close)
            HomePage.Manual -> Unit
        }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun HomeSheet(title: String, dismiss: () -> Unit, content: @Composable ColumnScope.() -> Unit) {
    val height = with(LocalDensity.current) { LocalWindowInfo.current.containerSize.height.toDp() }
    ModalBottomSheet(onDismissRequest = dismiss, sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
        shape = RoundedCornerShape(topStart = 26.dp, topEnd = 26.dp), containerColor = Color.White, contentColor = Ink,
        scrimColor = Ink.copy(alpha = .35f), dragHandle = null) {
        Column(Modifier.fillMaxWidth().heightIn(max = height * .94f).padding(horizontal = 22.dp),
            horizontalAlignment = Alignment.CenterHorizontally) {
            Box(Modifier.padding(top = 8.dp).size(38.dp, 5.dp).background(Color(0xFFDCE3EE), CircleShape))
            Row(Modifier.fillMaxWidth().heightIn(min = 56.dp), verticalAlignment = Alignment.CenterVertically) {
                Text(title, Modifier.weight(1f), fontSize = 21.sp, fontWeight = FontWeight.Bold,
                    maxLines = 1, overflow = TextOverflow.Ellipsis)
                IconButton(onClick = dismiss, modifier = Modifier.semantics { contentDescription = "关闭" }) {
                    Glyph(Symbol.Close, Muted)
                }
            }
            Column(Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(top = 6.dp, bottom = 20.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp), content = content)
        }
    }
}

@Composable
internal fun HomeLink(label: String, icon: Symbol, summary: String = "", danger: Boolean = false, action: () -> Unit) {
    val text = if (danger) MaterialTheme.colorScheme.error else Ink
    Row(Modifier.fillMaxWidth().heightIn(min = 61.dp).clickable(role = Role.Button, onClick = action),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        Glyph(icon, if (danger) text else Color(0xFF4566B2), 21.dp)
        val stack = largeAccountText()
        Column(Modifier.weight(1f)) {
            Text(label, color = text, fontSize = 15.sp, fontWeight = FontWeight.SemiBold)
            if (stack && summary.isNotEmpty()) Text(summary, color = Muted, fontSize = 13.sp)
        }
        if (!stack && summary.isNotEmpty()) Text(summary, color = Muted, fontSize = 13.sp)
        Mark(AccountIcon.Next, Color(0xFF8796AD), 15.dp)
    }
}

@Composable
private fun Assistance(pageHeight: Dp, own: String, number: String, change: (String) -> Unit,
                       assist: (String, String) -> Unit) {
    if (own.isEmpty()) {
        Paper { Text("当前账号服务未提供设备 ID，无法使用验证码协助。请升级账号服务。", color = Muted) }
        return
    }
    val focus = LocalFocusManager.current
    var code by remember { mutableStateOf("") }
    var reveal by remember { mutableStateOf(false) }
    val largeText = largeAccountText()
    val problem = assistanceProblem(number, own)
    val enabled = problem == null && code.length == 6
    val submit = {
        if (enabled) {
            focus.clearFocus()
            val once = code
            code = ""
            reveal = false
            assist(number, once)
        }
    }
    // Leave room for both fields, the submit button and the confirmation note
    // above the bottom navigation, including on three-button phones.
    val artHeight = (pageHeight - 526.dp).coerceAtMost(190.dp)
    if (!largeText && WindowInsets.ime.getBottom(LocalDensity.current) == 0 && artHeight >= 78.dp) {
        Box(Modifier.width(artHeight * (348f / 190f))) { ConnectionArt() }
    }
    Surface(Modifier.fillMaxWidth(), shape = RoundedCornerShape(20.dp), color = Color.White, shadowElevation = 2.dp) {
        Column(Modifier.padding(20.dp)) {
            val colors = OutlinedTextFieldDefaults.colors(unfocusedContainerColor = FieldBackground,
                focusedContainerColor = Color.White, unfocusedBorderColor = Color(0xFFDFE6F1),
                unfocusedPlaceholderColor = Color(0xFF8695AD), focusedPlaceholderColor = Color(0xFF8695AD))
            val digits = LocalTextStyle.current.copy(color = Ink,
                fontSize = if (largeText) 16.sp else 19.sp,
                letterSpacing = if (largeText) 0.sp else 1.6.sp)
            Text("对方的设备 ID", fontWeight = FontWeight.SemiBold, fontSize = 14.sp)
            Spacer(Modifier.height(10.dp))
            OutlinedTextField(number, { proposed ->
                val raw = proposed.filterNot { it.isWhitespace() || it == '-' }
                if (raw.length <= 9 && raw.all { it in '0'..'9' }) change(raw)
            }, Modifier.fillMaxWidth().semantics { contentDescription = "对方的设备 ID" }, singleLine = true,
                textStyle = digits, colors = colors, placeholder = { Text("请输入 9 位设备 ID", fontSize = 15.sp) },
                leadingIcon = if (largeText) null else ({ Glyph(Symbol.PC, Muted, 21.dp) }),
                shape = RoundedCornerShape(13.dp), visualTransformation = NumberGroups,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number, imeAction = ImeAction.Next))
            if (problem != null && (number.startsWith('0') || number.length == 9))
                Text(problem, fontSize = 13.sp, color = MaterialTheme.colorScheme.error)
            Spacer(Modifier.height(18.dp))
            Text("临时验证码", fontWeight = FontWeight.SemiBold, fontSize = 14.sp)
            Spacer(Modifier.height(10.dp))
            OutlinedTextField(code, { value ->
                if (value.length <= 6 && value.all { it in '0'..'9' }) code = value
            }, Modifier.fillMaxWidth().semantics { contentDescription = "6 位临时验证码" }, singleLine = true,
                textStyle = digits, colors = colors, placeholder = { Text("请输入 6 位验证码", fontSize = 15.sp) },
                leadingIcon = if (largeText) null else ({ Glyph(Symbol.Key, Muted, 21.dp) }),
                trailingIcon = {
                    IconButton(onClick = { reveal = !reveal }, modifier = Modifier.semantics {
                        contentDescription = if (reveal) "隐藏验证码" else "显示验证码"
                    }) { Glyph(if (reveal) Symbol.EyeOff else Symbol.Eye, Muted, 20.dp) }
                },
                visualTransformation = if (reveal) VisualTransformation.None else PasswordVisualTransformation(),
                shape = RoundedCornerShape(13.dp),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.NumberPassword,
                    autoCorrectEnabled = false, imeAction = ImeAction.Go),
                keyboardActions = KeyboardActions(onGo = { submit() }, onDone = { submit() }))
            Spacer(Modifier.height(23.dp))
            Submit("发起协助", enabled, submit)
        }
    }
    SecureHint("每次连接都需要对方确认")
}
