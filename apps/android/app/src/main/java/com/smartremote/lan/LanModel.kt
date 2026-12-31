package com.smartremote.lan

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import android.app.Application
import android.content.Intent
import android.util.Log
import androidx.lifecycle.AndroidViewModel
import org.json.JSONObject

enum class Phase { Idle, Resuming, Connecting, Waiting, Viewing, Closing }

data class LanState(
    val accountCall: Boolean = false, val reconnecting: Boolean = false, val route: String = "局域网直连",
    val phase: Phase = Phase.Idle, val ip: String = "",
    val control: Boolean = false, val paused: Boolean = false,
    val audio: Boolean = false, val muted: Boolean = false,
    val audioError: Boolean = false, val audioStopped: Boolean = false,
    val display: Boolean = false, val textInput: Boolean = false, val limit: Int = 1080, val latency: Int = -1,
    val width: Int = 0, val height: Int = 0, val epoch: Long = 0L,
    val error: String = "", val blocked: Boolean = false, val ready: Boolean = false,
    val desktopLocked: Boolean = false, val lockGeneration: Long = 0,
    val cursorShape: RemoteCursor = RemoteCursor.Arrow
) {
    // Keep a temporary lock separate from the user's persistent view-only and mute preferences.
    internal val inputPaused get() = desktopLocked || !ready || paused
    internal val canOperate get() = phase == Phase.Viewing && control && !inputPaused && !blocked &&
        width > 0 && height > 0

    internal fun acceptsInput(capturedEpoch: Long) = capturedEpoch == epoch && canOperate
    internal fun playSound(visible: Boolean) = visible && phase == Phase.Viewing && !desktopLocked && audio && !muted

    internal fun withDesktopLock(value: Int): LanState {
        if (phase != Phase.Viewing || value !in 0..1 || desktopLocked == (value == 1)) return this
        return copy(desktopLocked = value == 1, blocked = false, epoch = epoch + 1,
            lockGeneration = lockGeneration + 1, cursorShape = RemoteCursor.Arrow)
    }

    internal fun withCursorShape(value: Int): LanState {
        if (phase != Phase.Viewing || !control || desktopLocked) return this
        val next = RemoteCursor.fromWire(value)
        return if (next == cursorShape) this else copy(cursorShape = next)
    }
}

private const val permissionHint = "局域网访问被拒绝。请在系统设置中允许 Smart Remote 访问本地网络后重试。"

private fun endMessage(reason: Int) = when (reason) {
    0 -> ""
    1 -> "请检查电脑的局域网 IPv4 地址和 24 位连接码。"
    2 -> permissionHint
    3 -> "无法连接电脑。请检查两端网络、电脑监听状态和防火墙。"
    4 -> "安全连接失败。请核对电脑上的最新连接码。"
    5 -> "等待电脑响应超时，请重新连接。"
    6 -> "电脑已拒绝这次连接。"
    7 -> "收到不符合协议的消息，连接已结束。"
    8 -> "画面解码或显示失败，请切换电脑端编码模式后重连。"
    9 -> "操作积压，连接已安全断开。"
    10 -> "电脑已断开连接或网络中断。"
    12 -> "P2P 直连已中断，请重新连接。"
    else -> "无法启动远控会话，请重试。"
}

/** Main-thread owner. Session identity fences network/codec callbacks, epoch fences gestures. */
class LanModel(app: Application) : AndroidViewModel(app) {
    internal val preferences = RemotePreferences(app)
    internal val updates = AndroidUpdater(app)
    var state by mutableStateOf(LanState(limit = preferences.limit))
        private set
    private val service = Intent(app, RemoteSessionService::class.java)
    private var foreground = false
    private var session: NativeSession? = null
    val video get() = session?.video
    private val main = Handler(Looper.getMainLooper())
    private var pending: ByteArray? = null
    private var visible = false
    var checkNetwork: (() -> Unit)? = null

    var account by mutableStateOf(AccountState())
        private set
    private val storage = HubProfile(app)
    private var hub: HubClient? = null
    private var cards = false
    private val covers = DeviceCovers({ account.devices },
        { id -> hub?.send(JSONObject().put("op", "getCover").put("id", id)) },
        { row -> account = account.copy(devices = account.devices.map { if (it.id == row.id) row else it }) })
    private var route: HubRoute? = null
    private var permission: ((Boolean) -> Unit)? = null
    private var initialized = false
    private var disposed = false
    private var restoring = false
    private var disconnected = false
    internal var recoveringAccount by mutableStateOf(false)
        private set
    private var callInterrupted = false
    private val mayReconnect get() = visible || (preferences.keepOnline && recoveringAccount)
    internal val connectionStatus get() = if (disposed) null else
        ConnectionStatus.current(state.phase, account.online && !account.busy,
            recoveringAccount, preferences.keepOnline, state.desktopLocked)
    private val recovery = LoginRecovery()
    private val task = RemoteTask(app)
    private val background = BackgroundWindow()
    private var returning: ReturnTarget? = null
    private val canRestoreLogin get() = state.phase == Phase.Idle || state.phase == Phase.Resuming
    private val returnTimeout = Runnable {
        if (returning != null && visible && account.online && route == null)
            finish(0, "原电脑暂时离线或忙碌，未能恢复远控。")
    }
    private var resuming = false
    private val reconnect = Runnable {
        if (mayReconnect && disconnected && canRestoreLogin) restore()
    }
    private var awaitingBegin = false
    private var remoteEnd: String? = null
    private val loginTimeout = Runnable {
        hub?.let { lost(it, "账号服务响应超时，请检查网络后重试。", resuming) }
    }
    private val routeTimeout = Runnable {
        if (awaitingBegin) hub?.let { lost(it, "账号服务未响应，请检查网络。", retryable = true) }
        else if (route != null) finish(0, "连接超时，请确认电脑在线并检查中继。")
    }

    fun initialize(saved: Bundle?) {
        if (initialized) return
        initialized = true
        task.consume(saved)?.let(::resumeScreen)
        restore()
    }

    private fun currentTarget() = ReturnTarget.capture(state, account.id, route?.takeIf { it.sameAccount }?.target)

    fun saveTask(out: Bundle) {
        if (account.remember) (returning ?: currentTarget())?.let { task.save(out, it) }
    }

    private fun resumeScreen(target: ReturnTarget) {
        returning = target
        state = LanState(phase = Phase.Resuming, ip = state.ip, accountCall = true, reconnecting = true,
            route = if (account.online && hub != null) "正在等待原电脑就绪" else "正在恢复账号连接",
            ready = state.ready, limit = state.limit, epoch = state.epoch + 1)
        syncService()
    }

    private fun watchReturn() {
        val target = returning ?: return
        if (!visible || route != null || hub == null || !account.online) return
        state = state.copy(route = "正在等待原电脑就绪")
        main.removeCallbacks(returnTimeout)
        // A half-open Hub socket expires after 31 s. Don't discard the target
        // first if its old busy row is all we have following a media timeout.
        val retiring = account.devices.any { it.id == target.host && it.busy }
        main.postDelayed(returnTimeout, if (retiring) 35_000 else 15_000)
        tryReturn()
    }

    private fun tryReturn() {
        val target = returning ?: return
        if (!visible || !state.ready || route != null || hub == null || !account.online) return
        if (account.id != target.viewer) return finish(0, "登录身份已变更，请重新选择设备。")
        // A new devices push follows welcome or retirement of the old sid.
        // The old busy row is never a reason to call a different machine.
        val device = target.available(account) ?: return
        dial(device.id, device.name, false, JSONObject().put("op", "call").put("id", device.id), target)
    }

    private fun clearReturn() {
        main.removeCallbacks(returnTimeout)
        returning = null
        background.clear()
        task.invalidate()
    }

    private fun restore() {
        if (disposed || restoring || (account.busy && !disconnected) || hub != null || !canRestoreLogin) return
        main.removeCallbacks(reconnect)
        disconnected = false
        restoring = true
        account = account.copy(busy = true)
        accountWorker.execute {
            val result = runCatching { storage.load() }
            main.post {
                if (disposed || !restoring) return@post
                restoring = false
                val saved = result.getOrNull()
                account = saved?.profile ?: account.copy(busy = false)
                if (result.isFailure) problem("无法读取本机登录信息，请输入密码。")
                if (saved != null && saved.ticket.isNotEmpty() && canRestoreLogin) {
                    authenticate(saved.profile, JSONObject().put("op", "resumeLogin")
                        .put("create", false).put("loginTicket", saved.ticket))
                } else {
                    recoveringAccount = false
                    callInterrupted = false
                    if (returning != null) finish(0, account.error.ifBlank { "请重新登录后连接电脑。" })
                    syncService()
                }
            }
        }
    }

    private fun problem(message: String) {
        account = account.copy(error = message)
    }

    fun login(server: String, pin: String, user: String, password: String, name: String,
              create: Boolean, remember: Boolean) {
        if (account.busy || hub != null || state.phase != Phase.Idle) return
        val address = endpoint(server) ?: return problem("请输入正确的账号服务器地址。")
        val fingerprint = pin.replace(":", "").filterNot { it.isWhitespace() }.lowercase()
        val username = user.trim().lowercase()
        val device = name.trim()
        if (!validHex.matches(fingerprint)) return problem("请填写 64 位 SHA-256 证书指纹。")
        if (!username.matches(Regex("[a-z0-9_.-]{3,32}"))) return problem("请检查账号格式。")
        if (password.length !in 10..128 || password.isBlank()) return problem("请输入 10–128 位密码。")
        if (!validName(device)) return problem("请检查设备名称。")
        val profile = AccountState(server = address, pin = fingerprint, user = username,
            name = device, remember = remember)
        recovery.reset()
        authenticate(profile, JSONObject().put("op", "login").put("password", password)
            .put("create", create).put("rememberLogin", remember))
    }

    private fun authenticate(profile: AccountState, credentials: JSONObject) {
        account = profile.copy(busy = true)
        resuming = credentials.optString("op") == "resumeLogin"
        disconnected = false
        val host = profile.server.substringBefore(':')
        fun start() {
            val connection = HubClient(storage, profile, ::receive, ::lost)
            hub = connection
            main.postDelayed(loginTimeout, 17_000)
            connection.start(credentials)
        }
        if (localIp(host) || !host.first().isDigit()) {
            fun authorized(granted: Boolean) {
                if (granted || !localIp(host)) start()
                else {
                    account = profile.copy(error = permissionHint)
                    recoveringAccount = false
                    callInterrupted = false
                    if (returning != null) finish(0, permissionHint)
                    syncService()
                }
            }
            if (!visible && resuming) {
                // No permission dialog from the background or a discarded Activity.
                val app = getApplication<Application>()
                authorized(android.os.Build.VERSION.SDK_INT < 37 ||
                    app.checkSelfPermission(android.Manifest.permission.ACCESS_LOCAL_NETWORK) ==
                        android.content.pm.PackageManager.PERMISSION_GRANTED)
            } else requestNetwork(::authorized)
        } else start()
    }

    fun cancelLogin() {
        if (account.online || !account.busy) return
        restoring = false
        disconnected = false
        main.removeCallbacks(reconnect)
        recovery.reset()
        main.removeCallbacks(loginTimeout)
        permission = null
        hub?.cancel()
        hub = null
        account = account.copy(busy = false, error = "")
        recoveringAccount = false
        callInterrupted = false
        syncService()
    }

    fun logout() {
        if (!account.online || account.busy || state.phase != Phase.Idle) return
        disconnected = false
        main.removeCallbacks(reconnect)
        recovery.reset()
        feedback.clear()
        main.removeCallbacks(feedbackTimeout)
        account = account.copy(busy = true, error = "")
        hub?.logout()
        syncService()
    }

    private fun lost(client: HubClient, message: String, retryable: Boolean = false) {
        if (client !== hub) return
        val signingOut = account.online && account.busy
        client.cancel()
        hub = null
        main.removeCallbacks(loginTimeout)
        main.removeCallbacks(routeTimeout)
        awaitingBegin = false
        val wasConnected = account.online || recoveringAccount
        val delay = recovery.nextDelay(retryable, account.remember, signingOut,
            continuous = wasConnected && preferences.keepOnline)
        disconnected = delay != null
        recoveringAccount = disconnected && wasConnected
        // A lost signalling socket ends this sid on the Hub. Recover the login
        // but never resend a pending invitation or an assistance code.
        if (!disconnected) callInterrupted = false
        else if (route != null && (state.phase == Phase.Waiting || state.phase == Phase.Connecting))
            callInterrupted = true
        main.removeCallbacks(feedbackTimeout)
        feedback.disconnect()
        main.removeCallbacks(returnTimeout)
        if (route != null || returning != null) {
            val target = if (disconnected) returning ?: currentTarget()?.takeIf { background.hubLost(retryable) }
                else null
            finish(0, message, notify = false, resume = target)
        }
        cards = false
        covers.clear()
        account = account.copy(online = false, busy = disconnected && canRestoreLogin,
            number = "", id = "", localDevice = null,
            devices = emptyList(), error = message)
        syncService()
        if (delay != null && mayReconnect && canRestoreLogin) main.postDelayed(reconnect, delay)
    }

    private fun receive(client: HubClient, msg: JSONObject) {
        if (client !== hub) return
        try {
            when (msg.getString("op")) {
                "welcome" -> {
                    main.removeCallbacks(loginTimeout)
                    recovery.reset()
                    feedback.connect(account.pin, account.user, msg.getString("id"), msg.optBoolean("feedback"))
                    recoveringAccount = false
                    val remembered = msg.getBoolean("remembered")
                    cards = msg.optBoolean("deviceCards")
                    val local = localDevice(getApplication()).copy(name = msg.getString("name"),
                        id = msg.getString("id"), number = msg.optString("number"))
                    account = account.copy(online = true, busy = false, name = msg.getString("name"),
                        id = local.id, number = local.number, localDevice = local,
                        error = if (account.remember && !remembered) "此服务未启用自动登录，下次需输入密码。" else "",
                        remember = remembered)
                    if (callInterrupted) problem("账号连接已恢复，上次请求已中断，请重新连接电脑。")
                    callInterrupted = false
                    syncService()
                    watchReturn()
                }
                "devices" -> {
                    val list = msg.getJSONArray("list")
                    require(list.length() <= 64)
                    val previous = account.devices.associateBy { it.id }
                    val devices = List(list.length()) { index ->
                        val row = list.getJSONObject(index)
                        directoryDevice(row, account.localDevice, previous[row.optString("id")])
                    }.sortedWith(compareBy<AccountDevice> { !it.online }.thenBy { it.busy }.thenBy { it.name })
                    val local = devices.firstOrNull { it.id == account.id } ?: account.localDevice
                    account = account.copy(devices = devices, name = local?.name ?: account.name, localDevice = local)
                    if (cards && visible) covers.update()
                    tryReturn()
                }
                "cover" -> if (cards) covers.receive(msg)
                "feedbackResult" -> {
                    if (feedback.result(msg.optString("requestId"), msg.opt("ok") == true,
                            msg.optString("error").take(180))) main.removeCallbacks(feedbackTimeout)
                }
                "renamed" -> problem(msg.optString("error").take(180))
                "error" -> {
                    val message = msg.optString("message").take(180).ifEmpty { "请求被拒绝。" }
                    if (awaitingBegin) {
                        awaitingBegin = false
                        main.removeCallbacks(routeTimeout)
                    } else if (route?.sid == "") finish(0, message)
                    else problem(message)
                }
                "begin" -> {
                    val id = msg.getString("sid")
                    require(validHex.matches(id))
                    val current = route
                    if (current == null || !current.accepts(msg)) {
                        client.send(JSONObject().put("op", "end").put("sid", id))
                        if (msg.opt("host") == false && awaitingBegin) {
                            awaitingBegin = false
                            main.removeCallbacks(routeTimeout)
                        }
                        return
                    }
                    current.begin(msg)
                    val name = msg.optString("name")
                    if (validName(name)) state = state.copy(ip = name)
                }
                "end" -> {
                    val current = route ?: return
                    if (current.sid.isEmpty() || current.sid != msg.optString("sid")) return
                    val message = msg.optString("message").take(180).ifBlank { "电脑已结束连接。" }
                    if (current.committed && state.phase in listOf(Phase.Connecting, Phase.Waiting)) {
                        // Stop accepting grants immediately. A more specific Deny may
                        // still be in flight on the independent desktop channel.
                        remoteEnd = message
                        state = state.copy(phase = Phase.Closing, epoch = state.epoch + 1)
                        main.postDelayed({ if (route === current) finish(0, message, false) }, 180)
                    } else finish(0, if (state.phase == Phase.Closing) "" else message, false)
                }
                else -> route?.message(msg)
            }
        } catch (_: Exception) {
            if (route != null) finish(0, "电脑身份或协商消息无效，连接已结束。")
            else lost(client, "账号服务消息无效，请重新登录。")
        }
    }

    internal val feedback = Feedback()
    private val feedbackTimeout = Runnable { feedback.timeout() }

    internal fun submitFeedback() {
        val client = hub ?: return
        if (!account.online || account.busy || state.phase != Phase.Idle) return
        val request = feedback.begin() ?: return
        main.postDelayed(feedbackTimeout, 15_000)
        client.send(JSONObject().put("op", "feedback").put("requestId", request.id)
            .put("kind", request.kind.wire).put("text", request.text))
    }

    fun refreshDevices() {
        if (!account.online || account.busy || state.phase != Phase.Idle) return
        problem("")
        hub?.send(JSONObject().put("op", "ping").put("refresh", true))
        if (cards) covers.update(retry = true)
    }

    fun removeDevice(id: String) {
        if (!account.online || account.busy || state.phase != Phase.Idle) return
        if (id == account.id || account.devices.none { it.id == id && !it.online })
            return problem("只能移除离线设备。")
        problem("")
        hub?.send(JSONObject().put("op", "remove").put("id", id))
    }

    fun renameDevice(id: String, name: String) {
        if (!account.online || account.busy || state.phase != Phase.Idle) return
        if (!cards) return problem("请升级账号服务后再修改名称。")
        if (account.devices.none { it.id == id && !it.busy }) return problem("设备已移除或正在使用。")
        if (!validName(name.trim())) return problem("请检查设备名称。")
        problem("")
        hub?.send(JSONObject().put("op", "renameDevice").put("id", id).put("name", name.trim()))
    }

    fun call(id: String) {
        val device = account.devices.firstOrNull { it.id == id && it.id != account.id }
        if (device == null || !device.online || device.busy || !device.canHost)
            return problem("请选择当前可连接的在线电脑。")
        dial(id, device.name, false, JSONObject().put("op", "call").put("id", id))
    }

    fun assist(number: String, code: String) {
        val target = number.trim().replace(" ", "").replace("-", "")
        if (account.number.isEmpty()) return problem("此服务器未启用验证码协助。")
        if (target == account.number || !deviceNumber.matches(target)) return problem("请输入其他设备的 9 位设备 ID。")
        if (!code.trim().matches(Regex("[0-9]{6}"))) return problem("请输入 6 位临时验证码。")
        dial(target, target, true, JSONObject().put("op", "assist").put("number", target).put("code", code.trim()))
    }

    private fun dial(target: String, name: String, assist: Boolean, request: JSONObject,
                     recovery: ReturnTarget? = null) {
        val client = hub ?: return
        if (!account.online || account.busy || !canRestoreLogin || returning != recovery) return
        if (awaitingBegin) return problem("上次连接正在结束，请稍后再试。")
        clearReturn()
        problem("")
        val relayOnly = recovery?.relayOnly == true
        state = LanState(phase = Phase.Connecting, ip = name, accountCall = true, reconnecting = recovery != null,
            route = when {
                relayOnly -> "直连中断，正在通过中继重新连接"
                recovery != null -> "正在重新连接原电脑"
                else -> "正在协商连接"
            },
            paused = recovery?.viewOnly ?: preferences.paused,
            muted = recovery?.muted ?: preferences.muted,
            ready = state.ready, limit = state.limit, epoch = state.epoch + 1)
        syncService()
        val current = HubRoute(client, target, assist, relayOnly, ::drop,
            open = { ip, port, key, token, punch ->
                newSession().openRoute(ip, port, key, token, punch).also { if (!it) drop() }
            },
            label = { state = state.copy(route = it) },
            commit = {
                main.removeCallbacks(routeTimeout)
                checkNotNull(session).commitRoute()
            },
            fail = { finish(0, it) })
        route = current
        if (relayOnly) {
            main.postDelayed(routeTimeout, 35_000)
            current.request(request, false)
            return
        }
        requestNetwork { granted ->
            if (route !== current) return@requestNetwork
            main.postDelayed(routeTimeout, 35_000)
            current.request(request, granted)
        }
    }

    private fun requestNetwork(action: (Boolean) -> Unit) {
        permission = action
        checkNetwork?.invoke() ?: networkResult(false)
    }

    fun networkResult(granted: Boolean) {
        val action = permission
        permission = null
        action?.invoke(granted)
    }

    private fun newSession(): NativeSession {
        val current = NativeSession(::event) { source, width, height ->
            if (session === source && state.phase == Phase.Viewing) {
                if (state.width > 0) release()
                state = state.copy(width = width, height = height, epoch = state.epoch + 1)
            }
        }
        session = current
        current.video.setVisible(visible)
        return current
    }

    private fun drop() {
        val old = session
        session = null
        old?.close()
    }

    fun connect(ip: String, code: String) {
        if (state.phase != Phase.Idle || account.busy) return
        if (awaitingBegin) {
            state = state.copy(accountCall = false, error = "上次连接正在结束，请稍后再试。")
            return
        }
        state = LanState(phase = Phase.Connecting, ip = ip.trim(), limit = state.limit,
            paused = preferences.paused, muted = preferences.muted,
            epoch = state.epoch + 1, ready = state.ready)
        syncService()
        if (account.number.isNotEmpty()) hub?.send(JSONObject().put("op", "manual").put("busy", true))
        pending = code.toByteArray()
        requestNetwork { granted ->
            val secret = pending ?: return@requestNetwork
            pending = null
            try {
                if (!granted) finish(2)
                else if (!newSession().open(state.ip, secret)) finish(11)
            } finally { secret.fill(0) }
        }
    }

    private fun event(source: NativeSession, kind: Int, value: Int) {
        if (session !== source) return
        if (kind == NativeSession.ENDED) {
            remoteEnd?.let { return finish(0, if (value == 6) endMessage(value) else it, false) }
            val current = route
            val forceRelay = value == NativeSession.PUNCH_LOST && current?.canRecover == true
            val target = currentTarget()?.copy(relayOnly = forceRelay)
            if (current != null && !current.committed && state.phase != Phase.Closing) {
                drop()
                current.interrupted()
            } else if (target != null && (forceRelay || background.recoverable(value))) {
                // Local failures (including P2P timeout) close the transport
                // first. The host can echo that close via the Hub. Retire the
                // sid immediately so that echo can't cancel the pending redial.
                if (value != 10 && value != 3) return finish(0, resume = target)
                // EOF or a failed write may instead be the host hanging up.
                // Keep the sid briefly to honor an End on the independent Hub.
                drop()
                resumeScreen(target)
                main.postDelayed({
                    if (route === current && returning === target) finish(0, resume = target)
                }, 600)
            } else finish(if (state.phase == Phase.Closing) 0 else value)
            return
        }
        if (state.phase == Phase.Closing) return
        when (kind) {
            NativeSession.ROUTE_READY -> route?.ready()
            NativeSession.WAITING -> {
                state = state.copy(phase = Phase.Waiting)
                syncService()
            }
            NativeSession.VIEWING -> {
                state = state.copy(phase = Phase.Viewing, reconnecting = false, control = value and 1 != 0,
                    paused = state.paused && value and 1 != 0, audio = value and 2 != 0,
                    display = value and 4 != 0, textInput = value and 8 != 0, epoch = state.epoch + 1)
                // Approval can arrive after onStop. Preserve this session's
                // eligibility for foreground recovery without enabling input.
                if (!visible) background.hide(true)
                syncService()
                if (state.display) source.setLimit(state.limit)
                source.setPaused(state.inputPaused)
                updateSound()
            }
            NativeSession.CURSOR_SHAPE -> state = state.withCursorShape(value)
            NativeSession.DESKTOP_LOCK -> {
                val next = state.withDesktopLock(value)
                if (next === state) return
                main.removeCallbacks(unblock)
                state = next
                source.setPaused(next.inputPaused)
                updateSound()
                syncService()
            }
            NativeSession.AUDIO_STOPPED -> state = state.copy(audio = false, audioStopped = true, audioError = false)
            NativeSession.AUDIO_FAILED -> if (state.audio) state = state.copy(audioError = true, muted = true)
            NativeSession.LATENCY -> {
                if (visible) background.clear()
                state = state.copy(latency = value)
            }
            NativeSession.BLOCKED -> if (!state.desktopLocked) {
                state = state.copy(blocked = true, epoch = state.epoch + 1)
                main.removeCallbacks(unblock)
                main.postDelayed(unblock, value.toLong())
            }
        }
    }

    private val unblock = Runnable { state = state.copy(blocked = false, epoch = state.epoch + 1) }

    fun focus(ready: Boolean) {
        if (state.ready == ready) return
        state = state.copy(ready = ready, epoch = state.epoch + 1)
        session?.setPaused(state.inputPaused)
        if (ready) tryReturn()
    }

    internal fun serviceUnavailable() { foreground = false }

    internal fun keepOnline(enabled: Boolean) {
        preferences.keepOnline = enabled
        syncService()
    }

    private fun syncService() {
        updates.idle(visible && !disposed, state.phase != Phase.Idle)
        val app = getApplication<RemoteApplication>()
        val status = connectionStatus
        if (status == null) {
            if (foreground || app.connectionService != null) {
                // Detach now so a fast off/on cannot update a stopping service.
                app.connectionService = null
                app.stopService(service)
            }
            foreground = false
            return
        }
        app.connectionService?.let {
            it.refresh(status)
            return
        }
        if (foreground || !visible) return
        try {
            foreground = app.startForegroundService(service) != null
        } catch (error: IllegalStateException) {
            Log.w("SRSession", "Cannot start foreground connection while hidden", error)
        } catch (error: SecurityException) {
            Log.w("SRSession", "Foreground connection not allowed", error)
        }
    }

    fun visible(show: Boolean) {
        if (!show) {
            updates.idle(false, state.phase != Phase.Idle)
            background.hide(state.phase == Phase.Viewing)
            focus(false)
            main.removeCallbacks(returnTimeout)
        }
        visible = show
        if (!show) {
            if (!mayReconnect) main.removeCallbacks(reconnect)
        } else {
            if (disconnected) restore()
            watchReturn()
            if (cards && account.online) covers.update()
            syncService()
        }
        video?.setVisible(show)
        updateSound()
    }

    fun mute(value: Boolean) {
        if (state.phase != Phase.Viewing || state.desktopLocked || !state.audio) return
        preferences.muted = value
        state = state.copy(muted = value, audioError = false)
        updateSound()
    }

    private fun updateSound() {
        session?.playAudio(state.playSound(visible))
    }

    fun pause(paused: Boolean) {
        if (!state.control || state.phase != Phase.Viewing || state.desktopLocked || state.paused == paused) return
        preferences.paused = paused
        state = state.copy(paused = paused, epoch = state.epoch + 1)
        session?.setPaused(state.inputPaused)
    }

    fun release() {
        state = state.copy(epoch = state.epoch + 1)
        session?.releaseAll()
    }

    fun sendText(epoch: Long, text: String): Boolean =
        state.acceptsInput(epoch) && state.textInput && session?.sendText(text) == true

    fun input(epoch: Long, action: Int, code: Int = 0, x: Int = 0, y: Int = 0, value: Int = 0) {
        if (!state.acceptsInput(epoch)) return
        session?.send(action, code, x, y, value)
    }

    fun limit(height: Int) {
        if (height !in listOf(720, 1080, 1440)) return
        if (state.phase == Phase.Viewing && state.display) session?.setLimit(height)
        else if (state.phase != Phase.Idle) return
        preferences.limit = height
        state = state.copy(limit = height)
    }

    fun disconnect() {
        if (state.phase == Phase.Idle || state.phase == Phase.Closing) return
        // Cancel the desktop return only. Account recovery has its own cancel button.
        if (returning != null) return finish(0)
        clearReturn()
        if (route?.sid == "" && permission == null) awaitingBegin = true
        state = state.copy(phase = Phase.Closing, epoch = state.epoch + 1)
        session?.cancel() ?: finish(0)
    }

    private fun finish(reason: Int, message: String = endMessage(reason), notify: Boolean = true,
                       resume: ReturnTarget? = null) {
        val wasReturning = returning != null
        if (resume == null) clearReturn()
        remoteEnd = null
        permission = null
        pending?.fill(0)
        pending = null
        main.removeCallbacks(unblock)
        main.removeCallbacks(routeTimeout)
        if (awaitingBegin) main.postDelayed(routeTimeout, 10_000)
        drop()
        val current = route
        route = null
        if (current != null || wasReturning) {
            current?.end(notify)
            problem(if (resume == null) message else "")
        } else if (state.phase != Phase.Idle && account.number.isNotEmpty()) {
            hub?.send(JSONObject().put("op", "manual").put("busy", false))
        }
        if (resume != null) {
            resumeScreen(resume)
            watchReturn()
            return
        }
        val accountCall = current != null || wasReturning
        state = LanState(ip = if (accountCall) "" else state.ip, limit = state.limit, epoch = state.epoch + 1,
            ready = state.ready, accountCall = accountCall, error = if (accountCall) "" else message)
        syncService()
        if (!accountCall && disconnected && mayReconnect && !disposed) restore()
    }

    override fun onCleared() {
        updates.dispose()
        main.removeCallbacks(reconnect)
        main.removeCallbacks(feedbackTimeout)
        feedback.clear()
        covers.clear(close = true)
        disposed = true
        restoring = false
        disconnected = false
        checkNetwork = null
        awaitingBegin = false
        main.removeCallbacks(loginTimeout)
        finish(0)
        hub?.cancel()
        hub = null
    }
}
