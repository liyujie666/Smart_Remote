import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Item {
    id: page
    property bool hotkeyActive: false
    property string captureBackend: ""
    signal helpRequested()
    property Updater updater: null
    signal updateRequested()
    signal filesRequested()
    property bool relayMode: false
    property bool accountMode: false
    Component.onCompleted: accountMode = session.account.pin.length > 0
    function joinPeer() {
        if (relayMode) session.joinRelay(remoteIp.text, codeInput.text)
        else session.join(remoteIp.text, codeInput.text)
    }
    function changeMode(viaRelay) {
        if (!accountMode && relayMode === viaRelay) return
        accountMode = false
        relayMode = viaRelay
        remoteIp.clear()
        codeInput.clear()
        relaySecret.clear()
        relaySecret.revealed = false
        session.clearNotice()
    }
    readonly property bool idle: session.state === Session.Idle
    readonly property bool registering: session.state === Session.Registering
    readonly property bool joining: registering || session.state === Session.Connecting || session.state === Session.Waiting
    readonly property bool listening: session.state === Session.Listening
    readonly property bool pending: session.state === Session.Authorizing
    readonly property bool sharing: session.state === Session.Sharing
    readonly property bool compact: height < 610
    readonly property real pad: compact ? 22 : width < 988 ? 28 : 38
    readonly property int fieldHeight: height < 660 ? 46 : 52
    readonly property int bottomPad: compact ? 22 : height < 660 ? 28 : 38
    readonly property color navy: "#172541"
    readonly property color muted: "#5f718d"

    component Heading: Text {
        font.pixelSize: 26
        font.weight: Font.DemiBold
        color: page.navy
    }
    component Note: Text {
        font.pixelSize: 14
        color: page.muted
        textFormat: Text.PlainText
    }
    component Caption: Text {
        font.pixelSize: 15
        color: "#344664"
        font.weight: Font.Medium
    }
    function duration(n) {
        return ("0" + Math.floor(n / 60)).slice(-2) + ":" + ("0" + n % 60).slice(-2)
    }
    Connections {
        target: session
        function onStateChanged() {
            if (session.state !== Session.Idle) {
                media.close()
                admin.close()
                devices.close()
                relaySecret.clear()
                relaySecret.revealed = false
                codeInput.clear()
                codeInput.revealed = false
            }
            if (session.state === Session.Authorizing) {
                allowAudio.checked = false
                trustControl.checked = false
            }
            if (session.accountSession) page.accountMode = true
        }
    }
    AdminPanel { id: admin }
    StreamSettings { id: media }
    DeviceBook {
        id: devices
        currentAddress: remoteIp.text
        currentRelay: page.relayMode
        onPicked: function(address, viaRelay) {
            page.changeMode(viaRelay)
            remoteIp.text = address
            codeInput.clear()
            codeInput.forceActiveFocus()
        }
    }
    Rectangle {
        id: bar
        width: parent.width
        height: page.compact ? 58 : 76
        color: "white"
        Rectangle { width: parent.width; anchors.bottom: parent.bottom; height: 1; color: "#e5eaf3" }
        Row {
            anchors.left: parent.left
            anchors.leftMargin: page.width < 950 ? 22 : 36
            anchors.verticalCenter: parent.verticalCenter
            spacing: 12
            Image { source: "mark.svg"; width: 37; height: 37; sourceSize: Qt.size(90,90) }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "Smart Remote"
                color: "#162746"
                font.family: "Segoe UI"
                font.pixelSize: 23
                font.weight: Font.DemiBold
            }
        }
        Row {
            anchors.right: parent.right
            anchors.rightMargin: 22
            anchors.verticalCenter: parent.verticalCenter
            spacing: page.width < 950 ? 4 : 12
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: 286; height: 40; radius: 12; color: "#eef2fa"
                enabled: page.idle && !session.account.busy
                Row {
                    anchors.centerIn: parent
                    RemoteButton {
                        objectName: "accountMode"
                        text: "我的设备"; width: 96; height: 34; font.pixelSize: 14
                        kind: page.accountMode ? "primary" : "quiet"
                        onClicked: {
                            page.accountMode = true
                            relaySecret.clear()
                            codeInput.clear()
                            session.clearNotice()
                        }
                        Rectangle {
                            visible: session.account.online
                            x: 7; y: 14; width: 6; height: 6; radius: 3
                            color: page.accountMode ? "#62f5c3" : "#099b75"
                        }
                    }
                    RemoteButton {
                        objectName: "lanMode"
                        text: "局域网"; width: 90; height: 34; font.pixelSize: 14
                        kind: !page.accountMode && !page.relayMode ? "primary" : "quiet"
                        onClicked: page.changeMode(false)
                    }
                    RemoteButton {
                        objectName: "relayMode"
                        text: "公网中继"; width: 94; height: 34; font.pixelSize: 14
                        kind: !page.accountMode && page.relayMode ? "primary" : "quiet"
                        onClicked: page.changeMode(true)
                    }
                }
            }
            RemoteButton {
                objectName: "deviceButton"
                text: "地址簿"; kind: "quiet"
                enabled: page.idle && !session.account.busy
                anchors.verticalCenter: parent.verticalCenter
                onClicked: devices.open()
            }
            RemoteButton {
                objectName: "mediaButton"
                text: "画面设置"; kind: "quiet"
                enabled: page.idle
                anchors.verticalCenter: parent.verticalCenter
                onClicked: media.open()
            }
            Rectangle {
                width: 1; height: 18; color: "#dce3ef"
                anchors.verticalCenter: parent.verticalCenter
            }
            RemoteButton {
                objectName: "helpButton"
                anchors.verticalCenter: parent.verticalCenter
                symbol: "help"
                text: "使用帮助"
                kind: "quiet"
                onClicked: page.helpRequested()
            }
        }
    }

    Item {
        id: cards
        width: Math.min(1050, page.width - (page.width < 988 ? 52 : 80))
        height: Math.min(526, page.height - (page.compact ? 130 : 172))
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: page.compact ? 4 : 15

        AccountPanel {
            id: accountPanel
            anchors.fill: parent
            visible: page.idle && page.accountMode
            pad: page.pad
        }
        Rectangle {
            id: hostCard
            visible: !accountPanel.visible
            width: Math.round((parent.width - 24) * 0.48)
            height: parent.height
            radius: 21
            gradient: Gradient {
                GradientStop { position: 0; color: "#e5eeff" }
                GradientStop { position: 1; color: "#eef4ff" }
            }
            border.color: "#d4e2fc"
            Item {
                id: hostContent
                anchors.fill: parent
                anchors.margins: page.pad
                anchors.bottomMargin: page.bottomPad
                Heading {
                    id: hostTitle
                    text: page.registering ? "正在连接中继" : page.listening ? "等待对方连接" : page.pending ? "收到连接请求" :
                          page.sharing ? "正在共享主屏幕" : page.joining ? "连接远程电脑" : "共享这台电脑"
                }
                Note {
                    id: hostHint
                    objectName: "authorizationHint"
                    anchors.top: hostTitle.bottom
                    anchors.topMargin: 9
                    width: parent.width
                    wrapMode: Text.Wrap
                    color: page.pending && session.elevated ? "#934608" : page.muted
                    text: page.pending && session.elevated ?
                          "管理员模式下，允许控制后对方可操作高权限窗口，临时切换主屏分辨率。仅查看不允许这些操作。" :
                          page.pending ? "允许控制后，对方可操作键鼠并临时切换主屏分辨率。仅查看不允许这些操作。" :
                          page.sharing && session.trustedPeer && !session.elevated ? "受信任设备正在控制本机，可立即撤销授权并断开。" :
                          page.listening ? "把右侧的地址和连接码发给可信任的人。" :
                          page.sharing ? (session.controlAllowed ? "对方可查看主屏幕并操作鼠标和键盘。" : "对方仅可查看主屏幕。") :
                          page.registering ? "注册成功后将生成本次邀请。" :
                          page.joining && session.accountSession ? "优先局域网直连，再尝试 P2P 打洞和服务器中继。" :
                          page.joining ? "对方确认后，你就能看到远程桌面。" :
                          page.relayMode ? "需要自建中继服务，接入密钥只供共享方使用。" :
                          "邀请对方查看或操作你的主屏幕。"
                }
                Image {
                    visible: !page.idle || !page.relayMode
                    source: "devices.svg"
                    sourceSize: Qt.size(1075, 490)
                    fillMode: Image.PreserveAspectFit
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: -6
                    anchors.rightMargin: -6
                    anchors.top: hostHint.bottom
                    anchors.topMargin: 12
                    anchors.bottom: page.idle ? localLabel.top : statusPill.top
                    anchors.bottomMargin: page.idle ? 14 : 26
                }
                Item {
                    id: localLabel
                    visible: page.idle && !page.relayMode
                    height: 28
                    width: parent.width
                    anchors.bottom: picker.top
                    anchors.bottomMargin: 7
                    Caption { anchors.verticalCenter: parent.verticalCenter; text: "本机 IPv4 地址" }
                    RemoteButton {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        anchors.rightMargin: -6
                        symbol: "refresh"
                        iconSize: 16
                        kind: "link"
                        text: "刷新"
                        onClicked: session.refresh()
                    }
                }
                AddressPicker {
                    id: picker
                    visible: page.idle && !page.relayMode
                    height: page.fieldHeight
                    width: parent.width
                    anchors.bottom: hostButton.top
                    anchors.bottomMargin: 26
                }
                Item {
                    visible: page.idle && page.relayMode
                    width: parent.width
                    anchors.bottom: relaySecretLabel.top
                    anchors.bottomMargin: Math.min(45, Math.max(20, (cards.height - 420) * 0.5))
                    height: page.fieldHeight + 33
                    Caption { text: "中继服务器地址" }
                    Entry {
                        id: relayAddress
                        objectName: "relayAddress"
                        width: parent.width
                        anchors.bottom: parent.bottom
                        height: page.fieldHeight
                        maximumLength: 259
                        symbol: "monitor"
                        placeholderText: "例如  relay.example.com:45874"
                        onAccepted: relaySecret.forceActiveFocus()
                    }
                }
                Caption {
                    id: relaySecretLabel
                    visible: page.idle && page.relayMode
                    anchors.bottom: relaySecret.top
                    anchors.bottomMargin: 11
                    text: "中继接入密钥"
                }
                Entry {
                    id: relaySecret
                    objectName: "relaySecret"
                    visible: page.idle && page.relayMode
                    anchors.bottom: hostButton.top
                    anchors.bottomMargin: Math.min(52, Math.max(26, (cards.height - 423) * 0.52))
                    width: parent.width
                    height: page.fieldHeight
                    symbol: "key"; secret: true
                    secretLabel: "接入密钥"
                    maximumLength: 64
                    inputMethodHints: Qt.ImhLatinOnly | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    placeholderText: "粘贴 64 位接入密钥"
                    onAccepted: session.hostRelay(relayAddress.text, text)
                }
                RemoteButton {
                    id: hostButton
                    objectName: "hostButton"
                    visible: page.idle
                    enabled: page.relayMode || picker.current.length > 0
                    width: parent.width
                    height: 50
                    anchors.bottom: parent.bottom
                    text: "开启共享"
                    symbol: "share"
                    kind: "outline"
                    onClicked: {
                        if (page.relayMode) session.hostRelay(relayAddress.text, relaySecret.text)
                        else session.host(picker.current)
                    }
                }
                Rectangle {
                    id: statusPill
                    visible: !page.idle
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 22
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: statusRow.width + 34
                    height: 44
                    radius: 22
                    color: "#cfffffff"
                    Row {
                        id: statusRow
                        spacing: 8
                        anchors.centerIn: parent
                        Glyph {
                            name: page.sharing ? "monitor" : "clock"
                            ink: "#2c5ae0"
                            width: 18
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        Caption {
                            text: page.sharing ? "已共享 " + Math.floor(session.seconds / 60) + " 分 " + session.seconds % 60 + " 秒" :
                                  page.listening ? "连接码有效期  " + page.duration(session.remaining) :
                                  page.pending ? session.remaining + " 秒后自动拒绝" :
                                  session.accountSession ? session.routeLabel : "等待远程响应"
                            color: "#294fc4"
                        }
                    }
                }
            }
        }

        Rectangle {
            id: rightCard
            visible: !accountPanel.visible
            anchors.left: hostCard.right
            anchors.leftMargin: 24
            anchors.right: parent.right
            height: parent.height
            radius: 21
            color: "white"
            border.color: "#dee5f0"
            Item {
                id: form
                anchors.fill: parent
                anchors.margins: page.pad
                anchors.bottomMargin: page.bottomPad
                visible: page.idle || page.listening
                Heading {
                    id: joinTitle
                    text: page.listening ? "本次邀请" : "连接远程电脑"
                }
                Note {
                    anchors.top: joinTitle.bottom
                    anchors.topMargin: 9
                    text: page.listening ? "连接码仅本次有效，连接前还需你确认。" : "输入对方提供的地址和一次性连接码。"
                }
                Item {
                    id: addressGroup
                    anchors.bottom: inviteKeyLabel.top
                    anchors.bottomMargin: Math.min(45, Math.max(20, (cards.height - 420) * 0.5))
                    width: parent.width
                    height: page.fieldHeight + 33
                    Caption { text: page.relayMode ? "中继服务器地址" : page.listening ? "本机 IPv4 地址" : "对方的 IPv4 地址" }
                    Entry {
                        id: remoteIp
                        objectName: "remoteIp"
                        visible: page.idle
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: page.fieldHeight
                        placeholderText: page.relayMode ? "例如  relay.example.com:45874" : "例如  192.168.1.25"
                        Accessible.name: page.relayMode ? "中继服务器地址" : "对方的 IPv4 地址"
                        symbol: "monitor"
                        inputMethodHints: Qt.ImhLatinOnly | Qt.ImhNoPredictiveText
                        maximumLength: 259
                        onAccepted: codeInput.forceActiveFocus()
                    }
                    Entry {
                        visible: page.listening
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: page.fieldHeight
                        symbol: "monitor"
                        readOnly: true
                        copyable: true
                        text: session.address
                    }
                }
                Caption {
                    id: inviteKeyLabel
                    anchors.bottom: codeInput.top
                    anchors.bottomMargin: 11
                    text: "一次性连接码"
                }
                Entry {
                    id: codeInput
                    objectName: "codeInput"
                    visible: page.idle
                    anchors.bottom: joinButton.top
                    anchors.bottomMargin: Math.min(52, Math.max(26, (cards.height - 423) * 0.52))
                    width: parent.width
                    height: page.fieldHeight
                    symbol: "key"
                    secret: true
                    inputMethodHints: Qt.ImhLatinOnly | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    placeholderText: "输入或粘贴 24 位连接码"
                    Accessible.name: "一次性连接码"
                    maximumLength: 64
                    onAccepted: page.joinPeer()
                }
                Entry {
                    visible: page.listening
                    anchors.bottom: codeInput.bottom
                    width: parent.width
                    height: page.fieldHeight
                    symbol: "key"
                    font.pixelSize: width < 365 ? 15 : 16
                    readOnly: true
                    copyable: true
                    text: session.code
                }
                RemoteButton {
                    id: joinButton
                    objectName: "joinButton"
                    width: parent.width
                    height: 50
                    anchors.bottom: parent.bottom
                    text: page.listening ? "关闭共享" : "发起连接"
                    kind: page.listening ? "cancel" : "primary"
                    symbol: page.listening ? "stop" : "arrow"
                    trailing: !page.listening
                    onClicked: {
                        if (page.listening) session.stop()
                        else page.joinPeer()
                    }
                }
            }
            Item {
                visible: page.pending || page.sharing || page.joining
                anchors.fill: parent
                anchors.margins: page.pad
                anchors.bottomMargin: page.bottomPad
                Heading {
                    id: peerTitle
                    text: page.registering ? "验证中继接入密钥" : page.pending ? "是否允许连接？" : page.sharing ? "共享详情" :
                          session.state === Session.Waiting ? "等待对方确认" : "正在验证连接"
                }
                Note {
                    id: peerHint
                    anchors.top: peerTitle.bottom
                    anchors.topMargin: 10
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: page.pending && session.accountSession ? "请核对同账号设备名称和 ID，陌生请求请拒绝。" :
                          page.pending && session.viaRelay ? "下方为中继地址，请另行核实对方身份。" :
                          page.pending ? "请核对请求方的地址，陌生请求请直接拒绝。" :
                          page.sharing ? "你可以随时结束本次共享。" : "请保持窗口打开，也可以随时取消。"
                }
                Rectangle {
                    id: peerInfo
                    width: parent.width
                    height: page.compact || (page.pending && session.accountSession) ? 48 : 66
                    radius: 12
                    color: "#f2f6ff"
                    anchors.top: peerHint.bottom
                    anchors.topMargin: page.compact || (page.pending && session.accountSession) ? 12 : 20
                    Row {
                        anchors.centerIn: parent
                        spacing: 12
                        Glyph { name: "monitor"; width: 26; ink: "#305fee"; anchors.verticalCenter: parent.verticalCenter }
                        Text {
                            text: page.registering ? session.address : session.peer
                            textFormat: Text.PlainText
                            width: Math.min(implicitWidth, peerInfo.width - 68)
                            elide: Text.ElideMiddle
                            font.family: session.accountSession ? "Microsoft YaHei UI" : "Consolas"
                            font.pixelSize: session.viaRelay || session.accountSession ? 17 : 22; color: page.navy
                        }
                    }
                }
                Column {
                    visible: page.pending
                    width: parent.width
                    spacing: page.compact ? 6 : session.accountSession ? 9 : 12
                    anchors.bottom: parent.bottom
                    CheckBox {
                        id: allowAudio
                        objectName: "allowAudio"
                        text: session.accountSession ? "仅本次同时共享系统声音" : "同时共享系统声音"
                        font.pixelSize: 14
                    }
                    CheckBox {
                        id: trustControl
                        objectName: "trustControl"
                        visible: session.accountSession && !session.elevated
                        text: "信任此设备，今后可免确认控制本机"
                        font.pixelSize: 14
                        palette.highlight: "#305fee"
                    }
                    RemoteButton {
                        objectName: "allowControl"
                        width: parent.width; symbol: "pointer"
                        text: session.elevated ? "允许本次管理员控制" :
                              trustControl.checked ? "允许控制并信任此设备" : "允许查看和控制"
                        onClicked: session.approve(true, allowAudio.checked,
                                                   session.accountSession && !session.elevated && trustControl.checked)
                    }
                    RemoteButton {
                        objectName: "allowView"
                        enabled: !trustControl.checked
                        width: parent.width; text: "仅允许查看"; symbol: "eye"; kind: "outline"
                        onClicked: session.approve(false, allowAudio.checked)
                    }
                    RemoteButton {
                        objectName: "refuse"
                        width: parent.width; text: "拒绝连接"; kind: "cancel"
                        onClicked: session.reject()
                    }
                }
                Note {
                    visible: page.sharing
                    anchors.top: peerInfo.bottom
                    anchors.topMargin: page.compact ? 10 : 18
                    width: parent.width
                    font.pixelSize: page.compact ? 13 : 14
                    text: (page.captureBackend ? page.captureBackend + "  ·  " : "") +
                          session.backend + "   " + session.fps + " fps   " + (session.throughput / 1000).toFixed(1) + " Mbps" +
                          "\n目标  " + session.streamInfo +
                          (page.hotkeyActive ? "\n紧急断开  Ctrl + Alt + F8" : "\n快捷键不可用，请使用结束共享按钮。")
                    lineHeight: 1.4
                }
                Row {
                    visible: page.sharing
                    width: parent.width
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 60
                    spacing: 10
                    RemoteButton {
                        objectName: "hostFiles"
                        text: session.transfer.pending ? "查看文件请求" : session.transfer.busy ? "传输进度" : "文件传输"
                        kind: "outline"; height: 40; font.pixelSize: 14
                        onClicked: page.filesRequested()
                    }
                    RemoteButton {
                        enabled: session.audioAllowed
                        text: session.audioAllowed ? "停止共享声音" : "声音未共享"
                        kind: "quiet"; height: 40
                        onClicked: session.stopAudio()
                    }
                    RemoteButton {
                        objectName: "revokePeer"
                        visible: session.accountSession && session.trustedPeer
                        text: "撤销并断开"; kind: "cancel"; height: 40; font.pixelSize: 14
                        onClicked: session.revokePeer()
                    }
                }
                BusyIndicator {
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: 40
                    running: page.joining
                    visible: running
                }
                RemoteButton {
                    objectName: "stopSharing"
                    visible: !page.pending
                    anchors.bottom: parent.bottom
                    width: parent.width
                    text: page.sharing ? "结束共享" : "取消连接"
                    symbol: page.sharing ? "stop" : ""
                    kind: page.sharing ? "danger" : "outline"
                    onClicked: session.stop()
                }
            }
        }
    }
    Item {
        anchors.top: cards.bottom
        anchors.left: cards.left
        anchors.right: cards.right
        height: page.compact ? 56 : 64
        Row {
            id: connectionHint
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8
            Glyph { name: "shield"; width: 17; ink: "#62779a"; anchors.verticalCenter: parent.verticalCenter }
            Note {
                font.pixelSize: 13
                text: session.accountSession ? session.routeLabel + "  ·  加密传输  ·  " +
                          (session.trustedPeer && !session.elevated ? "已授权免确认控制" : "同账号连接") :
                      page.idle && page.accountMode ? "自动连接  ·  局域网直连 → P2P 打洞 → 服务器中继" :
                      (page.relayMode ? "自建中继" : "局域网直连") + "  ·  加密传输  ·  每次连接均需确认"
            }
        }
        Note {
            anchors.left: connectionHint.right
            anchors.leftMargin: 16
            anchors.right: footerActions.left
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            horizontalAlignment: Text.AlignRight
            elide: Text.ElideMiddle
            font.pixelSize: 13
            text: session.streamInfo + "    /    v" + Qt.application.version
        }
        Row {
            id: footerActions
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 4
            RemoteButton {
                objectName: "adminButton"
                visible: page.idle && !session.elevated
                enabled: !session.account.busy
                kind: "quiet"; text: "管理员模式"
                font.pixelSize: 13; height: 32
                onClicked: admin.open()
            }
            Rectangle {
                objectName: "adminBadge"
                visible: session.elevated
                width: badgeLabel.implicitWidth + 24; height: 32
                radius: 10; color: "#ffedce"
                Note {
                    id: badgeLabel
                    anchors.centerIn: parent
                    color: "#874406"; font.weight: Font.DemiBold; font.pixelSize: 13
                    text: "管理员模式  ·  每次需确认"
                }
            }
            RemoteButton {
                objectName: "updateButton"
                visible: page.idle && !session.elevated && !!page.updater
                readonly property bool available: !!page.updater && page.updater.phase === Updater.Available
                kind: available ? "primary" : "link"
                font.pixelSize: 13
                height: 32
                text: available ? "发现新版本  v" + page.updater.version : "检查更新"
                onClicked: page.updateRequested()
            }
        }
    }
}
