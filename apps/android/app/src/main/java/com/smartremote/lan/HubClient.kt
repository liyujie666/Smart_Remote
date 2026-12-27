package com.smartremote.lan

import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import org.json.JSONObject
import java.io.IOException
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.Executors
import java.util.concurrent.Semaphore

internal val accountWorker = Executors.newSingleThreadExecutor { Thread(it, "SR account") }
private class HubFailure(val reason: String, val retry: Boolean = false) : Exception()

internal class HubClient(
    private val storage: HubProfile,
    private val profile: AccountState,
    private val receive: (HubClient, JSONObject) -> Unit,
    private val failed: (HubClient, String, Boolean) -> Unit
) {
    private val main = Handler(Looper.getMainLooper())
    private val outgoing = ArrayBlockingQueue<JSONObject>(32)
    private val dispatch = Semaphore(48)
    @Volatile private var cancelled = false
    @Volatile private var currentSocket: Socket? = null
    @Volatile private var signingOut = false
    private var handle = 0L
    private var login: JSONObject? = null
    private var resuming = false
    private var online = false
    private var supportsLogout = false
    private var error = "无法连接账号服务，请检查服务器地址和网络。"
    private var expiry = 0L
    private var nextPing = 0L
    private var identity: Identity? = null
    var ip = ""
        private set
    val signalPort get() = profile.server.substringAfter(':').toInt()
    var networks = emptyList<Subnet>()
        private set
    private var logoutSent = false
    private var logoutConfirmed = false
    private var forgetFailed = false

    fun start(credentials: JSONObject) {
        login = credentials
        resuming = credentials.optString("op") == "resumeLogin"
        accountWorker.execute {
            var retry = false
            try {
                connect()
            } catch (e: HubFailure) {
                error = e.reason
                retry = e.retry
            } catch (_: IOException) {
                retry = true
            } catch (_: Exception) {
                // No exception payloads, passwords, tickets or protocol dumps in logs/UI.
            } finally {
                currentSocket = null
                login = null
                identity?.clear()
                if (signingOut) {
                    if (!logoutSent) clearLogin()
                    error = when {
                        forgetFailed -> "无法清除本机登录信息，请清除应用数据。"
                        supportsLogout && !logoutConfirmed -> "本机已退出，服务器未确认撤销登录票据。"
                        else -> ""
                    }
                }
                if (!cancelled) main.post { failed(this, error, retry && (online || resuming)) }
            }
        }
    }

    fun send(message: JSONObject) {
        if (!cancelled && !signingOut && !outgoing.offer(message)) {
            cancel()
            failed(this, "账号服务发送积压，请重新登录。", online)
        }
    }

    fun session(msg: JSONObject) = checkNotNull(identity).session(msg.getString("sid"), msg.getString("id"),
        msg.getString("pub"), msg.getString("secret"))

    fun logout() { signingOut = true }
    fun cancel() {
        cancelled = true
        // The worker owns SSL and the duplicate descriptor. Wake a pending TCP
        // connect or TLS poll without freeing a handle in use by that worker.
        currentSocket?.let { socket ->
            runCatching { socket.shutdownInput() }
            runCatching { socket.close() }
        }
    }

    private fun clearLogin() {
        try { storage.forget() } catch (_: Exception) { forgetFailed = true }
    }

    private fun connect() {
        if (cancelled) return
        val start = SystemClock.elapsedRealtime()
        expiry = start + 15_000
        val address = InetAddress.getAllByName(profile.server.substringBefore(':')).filterIsInstance<Inet4Address>()
            .firstOrNull() ?: throw IOException()
        if (cancelled) return
        ip = address.hostAddress ?: throw IOException()
        Socket().use { socket ->
            currentSocket = socket
            if (cancelled) return
            socket.tcpNoDelay = true
            socket.connect(InetSocketAddress(address, signalPort), 6000)
            if (cancelled) return
            ParcelFileDescriptor.fromSocket(socket).use { descriptor ->
                handle = HubNative.open(descriptor.fd, profile.pin.bytes32())
                // Tagged arm64 pointers may also be negative. Only -1 is the pin failure sentinel.
                if (handle == -1L) throw HubFailure("服务器证书已过期或指纹不符，未发送登录信息。")
                if (handle == 0L) throw HubFailure("无法建立安全的账号连接，请检查服务器。", retry = true)
                try {
                    if (cancelled) return
                    error = "无法读取本机的安全设备凭据。"
                    val keys = storage.identity(profile)
                    identity = keys
                    val credentials = keys.identify(checkNotNull(login))
                        .put("user", profile.user).put("name", profile.name)
                        .put("deviceCards", true).put("keepName", resuming || profile.name == androidName() || runCatching {
                            val saved = storage.load()?.profile
                            saved?.user == profile.user && saved.pin == profile.pin && saved.name == profile.name
                        }.getOrDefault(false))
                    storage.describe(profile, credentials)
                    login = null
                    if (cancelled) return
                    error = "账号连接已中断，请检查网络后重试。"
                    try { write(credentials) } finally {
                        for (field in listOf("password", "loginTicket", "installation", "token", "deviceKey"))
                            credentials.remove(field)
                    }
                    pump()
                } finally {
                    HubNative.close(handle)
                    handle = 0
                }
            }
        }
    }

    private fun write(obj: JSONObject) {
        val bytes = (obj.toString() + "\n").toByteArray()
        try {
            if (!HubNative.write(handle, bytes)) throw IOException()
        } finally { bytes.fill(0) }
    }

    private fun pump() {
        val block = ByteArray(8192)
        val line = ByteArray(65536)
        var size = 0
        while (!cancelled && !logoutConfirmed) {
            val now = SystemClock.elapsedRealtime()
            if (signingOut && !logoutSent) {
                clearLogin()
                logoutSent = true
                if (!supportsLogout) return
                expiry = now + 3000
                write(JSONObject().put("op", "logout"))
            }
            if (now >= expiry) throw HubFailure("账号服务响应超时，请检查网络。", retry = true)
            if (!signingOut && online) {
                if (now >= nextPing) {
                    nextPing = now + 10_000
                    write(JSONObject().put("op", "ping"))
                }
                while (true) write(outgoing.poll() ?: break)
            }
            val n = HubNative.read(handle, block)
            if (n < 0) throw IOException()
            for (i in 0 until n) {
                if (cancelled) return
                if (block[i] != 10.toByte()) {
                    if (size >= line.lastIndex) throw HubFailure("账号服务消息过长。")
                    line[size++] = block[i]
                } else {
                    val msg = JSONObject(line.decodeToString(0, size, throwOnInvalidSequence = true))
                    line.fill(0, 0, size)
                    size = 0
                    handleMessage(msg)
                }
            }
            block.fill(0, 0, n)
        }
    }

    private fun handleMessage(msg: JSONObject) {
        val op = msg.getString("op")
        if (signingOut) {
            if (logoutSent && op == "loggedOut") logoutConfirmed = msg.optBoolean("revoked")
            return
        }
        if (op == "fatal") {
            if (resuming && !online && msg.optString("code") == "loginInvalid") clearLogin()
            throw HubFailure(msg.optString("message").take(180).ifBlank { "登录失败，请重新输入密码。" },
                retry = resuming && !online && msg.optString("code") == "loginRetry")
        }
        if (!online) {
            if (op != "welcome" || msg.optString("user") != profile.user || msg.optString("id") != identity?.id)
                throw HubFailure("服务器返回的设备身份不符。")
            val number = msg.optString("number")
            if (number.isNotEmpty() && !deviceNumber.matches(number)) throw HubFailure("服务器返回的设备号无效。")
            supportsLogout = msg.optBoolean("savedLogin")
            val ticket = msg.optString("loginTicket").takeIf {
                supportsLogout && number.isNotEmpty() && profile.remember && validHex.matches(it)
            }.orEmpty()
            if (resuming && ticket.isEmpty()) throw HubFailure("自动登录响应无效，请重新输入密码。")
            val name = msg.optString("name").takeIf(::validName) ?: profile.name
            try { storage.save(profile.copy(name = name), ticket) }
            catch (_: Exception) { throw HubFailure("无法安全保存登录信息，请检查本机存储。") }
            msg.remove("loginTicket")
            msg.put("name", name).put("remembered", ticket.isNotEmpty())
            online = true
            nextPing = SystemClock.elapsedRealtime() + 10_000
            expiry = nextPing + 21_000
        } else if (op == "pong") {
            expiry = SystemClock.elapsedRealtime() + 31_000
            return
        } else if (op == "welcome") {
            throw HubFailure("账号服务响应异常。")
        }
        if (op == "lan") networks = localNetworks()
        if (!dispatch.tryAcquire()) throw HubFailure("账号服务消息积压，请重新登录。")
        main.post {
            try { if (!cancelled && !signingOut) receive(this, msg) }
            finally { dispatch.release() }
        }
    }
}
