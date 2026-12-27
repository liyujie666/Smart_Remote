package com.smartremote.lan

import org.json.JSONObject
import java.util.ArrayDeque

/** One outgoing call, owned by the main thread. A stage change invalidates its
 * native session before anything from the next transport is accepted. */
internal class HubRoute(
    private val hub: HubClient,
    val target: String,
    private val assistance: Boolean,
    private val relayOnly: Boolean,
    private val drop: () -> Unit,
    private val open: (String, Int, ByteArray, ByteArray, Boolean) -> Boolean,
    private val label: (String) -> Unit,
    private val commit: () -> Unit,
    private val fail: (String) -> Unit
) {
    private enum class Stage(val wire: String) { LAN("lan"), PUNCH("p2p"), RELAY("relay") }

    private var stage = Stage.LAN
    private var key = byteArrayOf()
    private var room = byteArrayOf()
    private var observed = ""
    private var port = 0
    private val queue = ArrayDeque<String>()
    private var allowLan = false
    private var announced = false
    private var up = false
    private var advancing = false
    private var started = false
    var sid = ""
        private set
    var committed = false
        private set
    val sameAccount get() = committed && !assistance
    val canRecover get() = sameAccount && stage == Stage.PUNCH && !relayOnly

    fun request(message: JSONObject, local: Boolean) {
        allowLan = local && !relayOnly
        started = true
        hub.send(message)
    }

    fun accepts(msg: JSONObject): Boolean = started && sid.isEmpty() && msg.opt("host") == false &&
        msg.optBoolean("assist") == assistance &&
        (if (assistance) msg.optString("number") else msg.optString("id")) == target

    fun begin(msg: JSONObject) {
        sid = msg.getString("sid")
        observed = msg.optString("observed")
        key = hub.session(msg)
    }

    private fun signal(op: String) {
        hub.send(JSONObject().put("op", op).put("sid", sid).put("stage", stage.wire))
    }

    private fun next() {
        if (advancing) return
        advancing = true
        label(if (stage == Stage.LAN && !relayOnly) "正在协商 P2P 直连" else "正在切换服务器中继")
        signal("next")
    }

    private fun switchTo(value: Stage) {
        drop()
        stage = value
        queue.clear()
        announced = false
        up = false
        advancing = false
    }

    fun message(msg: JSONObject) {
        if (committed || sid.isEmpty() || msg.optString("sid") != sid) return
        when (msg.optString("op")) {
            "lan" -> if (stage == Stage.LAN && !announced) {
                announced = true
                port = msg.optInt("port")
                val addresses = msg.optJSONArray("addresses")
                if (allowLan && port == 45873 && addresses != null && addresses.length() <= 16) {
                    val list = List(addresses.length()) { addresses.optString(it) }
                    queue.addAll(candidates(hub.ip, observed, list, hub.networks))
                }
                tryLan()
            }
            "punch" -> if (stage == Stage.LAN) {
                val ticket = msg.getString("key").bytes32()
                switchTo(Stage.PUNCH)
                try {
                    if (relayOnly) return next()
                    announced = true
                    label("正在尝试 P2P 打洞直连")
                    if (!open(hub.ip, hub.signalPort, key, ticket, true)) next()
                } finally { ticket.fill(0) }
            }
            "relay" -> if (stage == Stage.PUNCH) {
                switchTo(Stage.RELAY)
                port = msg.getInt("port")
                require(port in 1..65535)
                room = msg.getString("room").bytes32()
            }
            "ready" -> if (stage == Stage.RELAY && !announced) {
                announced = true
                if (!open(hub.ip, port, key, room, false)) fail("无法启动服务器中继。")
            }
            "commit" -> {
                check(up && !advancing)
                committed = true
                wipe()
                label(when (stage) {
                    Stage.LAN -> "局域网直连"
                    Stage.PUNCH -> "P2P 打洞直连"
                    Stage.RELAY -> "服务器中继"
                })
                commit()
            }
        }
    }

    private fun tryLan() {
        while (queue.isNotEmpty()) {
            label("尝试局域网直连")
            if (open(queue.removeFirst(), port, key, byteArrayOf(), false)) return
        }
        next()
    }

    fun ready() {
        if (!up && !advancing && !committed && announced) {
            up = true
            signal("connected")
        }
    }

    fun interrupted() {
        if (advancing) return
        when (stage) {
            Stage.LAN -> if (!up) tryLan() else next()
            Stage.PUNCH -> next()
            Stage.RELAY -> fail("连接失败，请检查电脑网络和服务器中继。")
        }
    }

    fun end(notify: Boolean) {
        wipe()
        if (notify && sid.isNotEmpty()) signal("end")
    }

    private fun wipe() {
        key.fill(0)
        room.fill(0)
        queue.clear()
    }
}
