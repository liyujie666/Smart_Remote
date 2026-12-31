package com.smartremote.lan

import android.content.Context
import android.app.Activity
import android.content.ContextWrapper
import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.view.TextureView
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.*
import androidx.compose.ui.platform.*
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.*
import androidx.compose.ui.unit.*
import androidx.compose.ui.viewinterop.AndroidView

@Composable
fun RemoteScreen(model: LanModel) {
    val state = model.state
    val viewing = state.phase == Phase.Viewing
    // Android may restore the previous Activity's requested landscape lock
    // along with the task. Keep it through the redial and release it on exit.
    val activity = LocalContext.current.activity()
    val direction = if (viewing || state.reconnecting) model.preferences.landscape else null
    LaunchedEffect(activity, direction) {
        val requested = when (direction) {
            true -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
            false -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
            null -> ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
        }
        if (activity != null && activity.requestedOrientation != requested) activity.requestedOrientation = requested
    }
    val colors = if (viewing) darkColorScheme(primary = Color(0xFF9CBBFF), surface = Panel, background = Night)
        else lightColorScheme(primary = Blue, onPrimary = Color.White, surface = Color.White,
            onSurface = Ink, onSurfaceVariant = Muted, outline = Color(0xFFD2DDEF))
    var page by rememberSaveable { mutableStateOf(HomePage.Devices) }
    var address by rememberSaveable { mutableStateOf("") }
    val account = model.account
    var assistTarget by rememberSaveable(account.id) { mutableStateOf("") }
    MaterialTheme(colorScheme = colors) {
        when {
            viewing -> key(model.video) { SessionScreen(model, state) }
            state.phase != Phase.Idle -> ConnectionProgress(state, model::disconnect)
            account.busy && account.online -> AccountProgress(null)
            account.busy && page == HomePage.Manual -> AccountProgress(model::cancelLogin, model.recoveringAccount)
            page == HomePage.Manual -> {
                BackHandler { page = HomePage.Devices }
                ManualConnection(address, { address = it }, if (state.accountCall) "" else state.error,
                    onBack = { page = HomePage.Devices }, connect = model::connect)
            }
            !account.online -> LoginScreen(account, model) { page = HomePage.Manual }
            else -> AccountHome(account, model, page, { page = it },
                assistTarget, { assistTarget = it })
        }
        if (model.updates.open && state.phase == Phase.Idle && activity != null)
            UpdateSheet(model.updates, activity)
    }
}

@Composable
private fun ConnectionProgress(state: LanState, cancel: () -> Unit) {
    val closing = state.phase == Phase.Closing
    val title = when (state.phase) {
        Phase.Waiting -> "等待电脑确认"
        Phase.Closing -> "正在断开连接"
        else -> if (state.reconnecting) "正在恢复远控" else "正在建立安全连接"
    }
    BackHandler { if (!closing) cancel() }
    Box(Modifier.fillMaxSize().background(PageBlue), contentAlignment = Alignment.Center) {
        Column(Modifier.widthIn(max = 450.dp).verticalScroll(rememberScrollState()).padding(22.dp)) {
            Paper {
                CircularProgressIndicator(Modifier.align(Alignment.CenterHorizontally))
                Text(title, Modifier.align(Alignment.CenterHorizontally), fontWeight = FontWeight.Bold, fontSize = 20.sp)
                if (state.ip.isNotBlank()) Text(state.ip, Modifier.align(Alignment.CenterHorizontally), color = Muted)
                if (!closing) {
                    Text(state.route, Modifier.align(Alignment.CenterHorizontally), color = Blue, fontSize = 14.sp)
                    if (state.phase == Phase.Waiting) {
                        Text("可切换到其他应用。电脑需在 30 秒内确认。", color = Muted, fontSize = 14.sp)
                    }
                    OutlinedButton(onClick = cancel, modifier = Modifier.fillMaxWidth().height(48.dp)) { Text("取消连接") }
                }
            }
        }
    }
}

@Composable
private fun ManualConnection(address: String, change: (String) -> Unit, error: String,
                             onBack: () -> Unit, connect: (String, String) -> Unit) {
    var secret by remember { mutableStateOf("") }
    val focus = LocalFocusManager.current
    val normalized = secret.replace("-", "").replace(" ", "")
    val valid = normalized.length == 24 && normalized.all { it.uppercaseChar() in "ABCDEFGHJKLMNPQRSTUVWXYZ23456789" }
    val submit = {
        if (valid && address.isNotBlank()) {
            focus.clearFocus()
            connect(address.trim(), secret)
            secret = ""
        }
    }
    HomeColumn {
        Row(verticalAlignment = Alignment.CenterVertically) {
            IconButton(onClick = onBack, modifier = Modifier.semantics { contentDescription = "返回" }) {
                Mark(AccountIcon.Back)
            }
            Text("局域网直连", color = Ink, fontSize = 25.sp, fontWeight = FontWeight.Bold)
        }
        Text("请将本机和 Windows 电脑接入同一局域网", color = Muted, fontSize = 14.sp)
        if (WindowInsets.ime.getBottom(LocalDensity.current) == 0 &&
            with(LocalDensity.current) { LocalWindowInfo.current.containerSize.height.toDp() >= 670.dp }) ConnectionArt()
        Paper {
            OutlinedTextField(address, { change(it.take(32)) }, Modifier.fillMaxWidth(), singleLine = true,
                label = { Text("电脑 IPv4 地址") }, placeholder = { Text("192.168.1.100") },
                leadingIcon = { Glyph(Symbol.PC, Muted) }, shape = RoundedCornerShape(12.dp),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Ascii, imeAction = ImeAction.Next))
            SecretField("24 位连接码", secret, { secret = it.take(64) }, done = submit)
            Text("在电脑上选择「局域网直连」并点「开启共享」。连接码可带连字符。", color = Muted, fontSize = 13.sp)
            if (normalized.length >= 24 && !valid)
                Text("连接码由 24 位字母和数字组成，不含 I、O、0、1。", color = MaterialTheme.colorScheme.error)
            if (error.isNotBlank()) Text(error, color = MaterialTheme.colorScheme.error)
            Submit("发起连接", address.isNotBlank() && valid, submit)
        }
        SecureHint("每次连接都需要在电脑上确认")
    }
}

internal enum class Menu { Settings, More, Quality, Info, Guide, Disconnect, Toolbar, CommonKeys, PointerLayout }

private tailrec fun Context.activity(): Activity? = when (this) {
    is Activity -> this
    is ContextWrapper -> baseContext.activity()
    else -> null
}

internal class SessionUi(
    val model: LanModel, val activity: Activity?, val wide: Boolean,
    val surface: DesktopSurface
) {
    val preferences = model.preferences
    val tools = ToolPreferences(model.getApplication<android.app.Application>())
    var commonOpen by mutableStateOf(false)
    private var keyboardOverride by mutableStateOf(false)
    var computerKeyboard: Boolean
        get() = !model.state.textInput || keyboardOverride || preferences.landscapeSystem == false
        set(value) {
            keyboardOverride = false
            preferences.landscapeSystem = !value
        }
    var currentInput: RemoteInput? = null
    var collapsed by preferences::collapsed
        private set
    var fit by preferences::fit
    var direct: Boolean
        get() = if (wide) preferences.directLandscape else preferences.directPortrait
        set(value) {
            if (wide) preferences.directLandscape = value else preferences.directPortrait = value
        }
    var buttons by preferences::buttons
    var floating by preferences::floating
    var shortcuts by mutableStateOf(false)
    var keyboard by mutableStateOf(false)
        private set
    var menu by mutableStateOf<Menu?>(null)

    fun edit(open: Boolean) {
        // The keyboard has its own pointer mode. Close the old input gate
        // before a late up, tap or IME callback can reach another tool.
        if (open == keyboard) return
        commonOpen = false
        val previous = currentInput
        keyboardOverride = open && previous != null && model.state.canOperate &&
            modifierLabels.keys.any(previous::active)
        // An ordinary keyboard close must not fence away freshly queued text
        // or Enter. End the old pointer/key ownership in that same FIFO.
        previous?.endTool(keepModifiers = keyboardOverride)
        keyboard = open
    }

    fun show(page: Menu?) {
        if (page != null && menu == null && model.state.canOperate) model.release()
        commonOpen = false
        keyboardOverride = false
        keyboard = false
        menu = page
    }

    fun rotate() = setOrientation(!wide)

    fun setOrientation(landscape: Boolean?) {
        model.release()
        show(null)
        preferences.landscape = landscape
    }

    fun collapse(value: Boolean) {
        if (model.state.canOperate) model.release()
        commonOpen = false
        collapsed = value
    }
}

internal val LanState.viewOnly get() = paused || !control
internal val LanState.delayText get() = if (latency < 0) "—" else "$latency ms"
internal val LanState.grantText get() = if (!control) "只读授权" else if (paused) "仅观看" else route
internal val LanState.quality get() = if (!display) "电脑决定" else if (limit == 1440) "2K" else "$limit" + "p"

@Composable
private fun SessionScreen(model: LanModel, state: LanState) {
    val activity = LocalContext.current.activity()
    val wide = LocalConfiguration.current.orientation == Configuration.ORIENTATION_LANDSCAPE
    val surface = remember { DesktopSurface() }
    // Recreate menus and the editor even if lock and unlock were coalesced into
    // a single composition while the Activity was hidden. Keep the video attached.
    val ui = remember(wide, state.lockGeneration) { SessionUi(model, activity, wide, surface) }
    val output = model.video
    val ratio = if (state.width > 0 && state.height > 0) state.width.toFloat() / state.height else 16f / 9f
    val keyboard = ui.keyboard && state.canOperate
    val modifiers = remember(ui, state.epoch, state.canOperate, ui.menu) { InputModifiers() }
    val input = remember(modifiers, keyboard) {
        RemoteInput(model::input, state.epoch, state.canOperate && ui.menu == null, ui.surface, modifiers,
            if (keyboard && state.textInput) model::sendText else null)
    }
    DisposableEffect(input) {
        ui.currentInput = input
        input.dismissKeys = { ui.commonOpen = false }
        onDispose {
            input.retire()
            if (ui.currentInput === input) ui.currentInput = null
        }
    }
    LaunchedEffect(state.canOperate) {
        if (!state.canOperate) {
            ui.commonOpen = false
            ui.edit(false)
            ui.shortcuts = false
        }
    }
    BackHandler {
        when {
            ui.commonOpen -> {
                ui.commonOpen = false
                input.clearOneShot()
            }
            keyboard -> ui.edit(false)
            ui.menu != null -> ui.show(null)
            else -> ui.show(Menu.Disconnect)
        }
    }
    BoxWithConstraints(Modifier.fillMaxSize().background(Night)) {
        val windowWidth = maxWidth
        val desktopHeight = (maxWidth / ratio).coerceAtMost(maxHeight * .45f)
        var keyboardHeight by remember(ui) { mutableIntStateOf(0) }
        val keyboardCap = maxHeight / 2
        val follow = wide && keyboard
        val imageHeight = if (ui.fit) minOf(constraints.maxHeight.toFloat(), constraints.maxWidth / ratio)
            else constraints.maxHeight.toFloat()
        val visibleHeight = if (follow && imageHeight > 0)
            ((constraints.maxHeight - keyboardHeight) / imageHeight).coerceIn(0f, 1f) else 1f
        Column(Modifier.fillMaxSize()) {
            if (!wide && !state.desktopLocked) PortraitHeader(ui, state)
            // The TextureView and input use exactly the same rectangle. Neither
            // the floating rails nor the IME participate in measuring that box.
            val bounds = if (wide) Modifier.fillMaxSize() else Modifier.fillMaxWidth().height(desktopHeight)
            Box(bounds.background(Color(0xFF090E18)),
                contentAlignment = if (follow) Alignment.TopCenter else Alignment.Center) {
                val video = if (wide && !ui.fit) Modifier.fillMaxSize() else Modifier.aspectRatio(ratio)
                Box(video.clipToBounds()) {
                    if (output != null) key(output) {
                        AndroidView(factory = { TextureView(it).also(output::attach) }, onRelease = { output.detach(it) },
                            modifier = Modifier.matchParentSize().graphicsLayer {
                                val view = surface.view.aboveKeyboard(surface.cursor, visibleHeight)
                                transformOrigin = TransformOrigin(0f, 0f)
                                scaleX = view.scale
                                scaleY = view.scale
                                translationX = view.left * size.width
                                translationY = view.top * size.height
                            }, update = {})
                    }
                    if (keyboard) {
                        // The moving image never changes the hit area of the trackpad.
                        Box(Modifier.matchParentSize().gestures(input, Mode.Pointer))
                    } else if (ui.menu == Menu.PointerLayout && state.canOperate) {
                        MouseKeys(input, ui, windowWidth)
                    } else if (!state.desktopLocked && ui.menu == null && state.width > 0 && state.height > 0) {
                        DesktopGestures(ui, state, input, windowWidth)
                    }
                    if (state.canOperate) DesktopCursor(surface, keyboard || !ui.direct || ui.wide && ui.floating,
                        visibleHeight, state.cursorShape)
                }
                if (state.width <= 0 || state.height <= 0) Text("正在等待首帧…", color = Silver)
                if (state.blocked) Text("电脑暂未接受输入，请稍后重试", color = Color.White,
                    modifier = Modifier.align(Alignment.TopCenter).padding(6.dp)
                        .background(Color(0xDA172030), RoundedCornerShape(16.dp)).padding(8.dp))
            }
            if (!wide && !keyboard && !state.desktopLocked) key(input) { PortraitTools(ui, state, input) }
        }
        // Keep the decoder and its frame acknowledgements active underneath
        // an opaque screen, including while the first protected frame is in flight.
        if (state.desktopLocked) {
            Column(Modifier.fillMaxSize().background(Night).safeDrawingPadding().padding(20.dp)
                .verticalScroll(rememberScrollState()),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(12.dp, Alignment.CenterVertically)) {
                Glyph(Symbol.EyeOff, Silver, 36.dp)
                Text("等待电脑解锁", color = Color.White, fontSize = 22.sp, fontWeight = FontWeight.Bold)
                Text("连接已保留，电脑解锁后自动恢复。", color = Silver, fontSize = 14.sp)
                TextButton(onClick = { ui.show(Menu.Disconnect) }) { Text("断开远控", color = Red) }
            }
        } else if (keyboard) key(input) {
            KeyboardBar(input, ui, keyboardCap) { keyboardHeight = it }
        } else if (wide && ui.menu != Menu.PointerLayout) key(input) {
            LandscapeTools(ui, state, input)
        }
        if (state.canOperate && ui.menu == null) {
            CommonOverlay(ui, input, if (keyboard) keyboardHeight else 0)
        }
        SessionPanel(ui, state)
    }
}
