import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Item {
    id: page
    property bool hotkeyActive: false
    property bool trayAvailable: false
    signal trayRequested()
    property string captureBackend: ""
    property string consoleStatus: ""
    signal helpRequested()
    property Updater updater: null
    signal updateRequested()
    signal filesRequested()
    property bool relayMode: false
    property bool accountMode: true
    property bool advanced: false
    property bool serverMode: false
    readonly property bool assistance: session.account.assistanceSession
    readonly property bool showManual: !idle || (advanced && !serverMode)
    function clearFields() {
        codeInput.clear()
        codeInput.revealed = false
        relaySecret.clear()
        relaySecret.revealed = false
        session.clearNotice()
    }
    function home(devicesPage) {
        clearFields()
        advanced = false
        serverMode = false
        accountMode = devicesPage
        accountPanel.closeOverlays()
    }
    function showServer() {
        clearFields()
        advanced = true
        serverMode = true
    }
    function joinPeer() {
        if (relayMode) session.joinRelay(remoteIp.text, codeInput.text)
        else session.join(remoteIp.text, codeInput.text)
    }
    function changeMode(viaRelay) {
        clearFields()
        advanced = true
        serverMode = false
        relayMode = viaRelay
        remoteIp.clear()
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
        function onControllersChanged() {
            if (session.state !== Session.Sharing) controllerPanel.close()
            else if (controllerPanel.forRequest && !session.pendingController)
                Qt.callLater(controllerPanel.closeResolved)
        }
        function onControllerAttention() {
            if (session.pendingController && !session.desktopLocked && !controllerPanel.visible) {
                controllerPanel.forRequest = true
                controllerPanel.open()
            }
        }
        function onDismissControllerPanel() {
            if (!session.pendingController) controllerPanel.close()
        }
        function onDesktopChanged() {
            if (session.desktopLocked) controllerPanel.close()
        }
        function onStateChanged() {
            if (session.state !== Session.Idle) {
                menu.close()
                accountMenu.close()
                addDevice.close()
                accountPanel.closeOverlays()
                preferences.close()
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
            if (session.accountSession) {
                page.accountMode = !page.assistance
                page.advanced = false
            }
        }
    }
    PopupLoader { id: admin; sourceComponent: AdminPanel {} }
    PopupLoader {
        id: preferences
        sourceComponent: Preferences {
            consoleStatus: page.consoleStatus
            updater: page.updater
            onAdminRequested: admin.open()
            onTrustRequested: { page.home(true); accountPanel.showTrust() }
        }
    }
    PopupLoader { id: media; sourceComponent: StreamSettings {} }
    PopupLoader {
        id: devices
        sourceComponent: DeviceBook {
            currentAddress: remoteIp.text
            currentRelay: page.relayMode
            onPicked: function(address, viaRelay) {
                page.changeMode(viaRelay)
                remoteIp.text = address
                codeInput.clear()
                codeInput.forceActiveFocus()
            }
        }
    }
    Rectangle {
        id: bar
        width: parent.width
        height: page.height < 565 ? 58 : 76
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
        component Tab: RemoteButton {
            id: tab
            required property bool selected
            width: 110; height: bar.height; kind: "quiet"
            font.pixelSize: 16; font.weight: selected ? Font.DemiBold : Font.Normal
            ink: selected || hovered ? "#315df4" : "#5e6c85"
            background: Item {
                Rectangle {
                    anchors.bottom: parent.bottom; anchors.horizontalCenter: parent.horizontalCenter
                    width: 96; height: 3; radius: 1.5
                    color: tab.selected ? "#315df4" : tab.visualFocus ? "#acc1ff" : "transparent"
                }
            }
        }
        Row {
            visible: page.idle && !page.advanced
            anchors.centerIn: parent; spacing: 24
            enabled: !session.account.busy
            Tab {
                objectName: "accountMode"; text: "我的设备"; symbol: "monitor"
                selected: page.accountMode
                onClicked: page.home(true)
            }
            Tab {
                objectName: "assistMode"; text: "远程协助"; symbol: "partner"
                selected: !page.accountMode
                onClicked: page.home(false)
                Rectangle {
                    visible: session.account.assistanceEnabled
                    anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                    width: 6; height: 6; radius: 3; color: "#099b75"
                }
            }
        }
        RemoteButton {
            id: disableAutoAdminButton
            objectName: "disableAutoAdmin"
            visible: page.sharing && session.elevated && session.autoGranted
            anchors.right: parent.right; anchors.rightMargin: page.width < 950 ? 22 : 36
            anchors.verticalCenter: parent.verticalCenter
            text: "关闭同账号免确认并断开"
            kind: "cancel"; height: 40; font.pixelSize: 14
            onClicked: session.account.allowSameAccountControl = false
        }
        component IconButton: RemoteButton {
            id: icon
            property string label
            Accessible.name: label
            ToolTip.text: label
            ToolTip.delay: 450
            ToolTip.visible: hovered && !down
            width: 36; height: 36; iconSize: 21; kind: "quiet"
            background: Rectangle {
                radius: 18
                color: icon.hovered || icon.symbol === "person" ? "#ebf1ff" : "transparent"
                border.width: icon.visualFocus ? 2 : 0; border.color: "#81aeff"
            }
        }
        Row {
            visible: page.idle && !page.advanced
            anchors.right: parent.right; anchors.rightMargin: page.width < 950 ? 22 : 36
            anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            IconButton {
                objectName: "deviceViewToggle"
                visible: page.accountMode && accountPanel.online && accountPanel.deviceCount > 0
                symbol: accountPanel.listMode ? "grid" : "list"
                label: accountPanel.listMode ? "切换到卡片视图" : "切换到列表视图"
                onClicked: accountPanel.listMode = !accountPanel.listMode
            }
            IconButton {
                objectName: "helpButton"; symbol: "help"; label: "使用帮助"
                onClicked: page.helpRequested()
            }
            IconButton {
                objectName: "settingsButton"; label: "设置"; symbol: "gear"
                enabled: !session.account.busy
                onClicked: menu.open()
                Rectangle {
                    visible: !!page.updater && page.updater.phase === Updater.Available
                    width: 8; height: 8; radius: 4; x: 26; y: 4; color: "#305fee"
                }
            }
            Item {
                width: 16; height: 36
                Rectangle { anchors.centerIn: parent; width: 1; height: 20; color: "#dfe6f0" }
            }
            IconButton {
                objectName: "accountButton"; label: "账户"; symbol: "person"; ink: "#305fee"
                enabled: !session.account.busy
                onClicked: accountMenu.open()
            }
        }
        AccountMenu {
            id: accountMenu
            x: bar.width - width - (page.width < 950 ? 22 : 36); y: bar.height - 6
            onLoginRequested: { page.home(true); accountPanel.openLogin() }
            onSelfRequested: { page.home(true); accountPanel.showSelf() }
            onTrustRequested: { page.home(true); accountPanel.showTrust() }
            onAddRequested: addDevice.open()
        }
        Row {
            visible: page.advanced && page.idle
            anchors.centerIn: parent
            spacing: 4
            RemoteButton {
                objectName: "lanMode"; text: "局域网直连"
                kind: !page.serverMode && !page.relayMode ? "primary" : "quiet"
                height: 38; font.pixelSize: 14; onClicked: page.changeMode(false)
            }
            RemoteButton {
                objectName: "relayMode"; text: "公网中继"
                kind: !page.serverMode && page.relayMode ? "primary" : "quiet"
                height: 38; font.pixelSize: 14; onClicked: page.changeMode(true)
            }
            RemoteButton {
                objectName: "serverMode"; text: "自定义服务器"
                kind: page.serverMode ? "primary" : "quiet"
                height: 38; font.pixelSize: 14; onClicked: page.showServer()
            }
        }
        Row {
            visible: page.advanced && page.idle
            anchors.right: parent.right; anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            RemoteButton {
                objectName: "deviceButton"; visible: !page.serverMode
                text: "地址簿"; kind: "quiet"; onClicked: devices.open()
            }
            IconButton {
                objectName: "advancedHelp"; label: "使用帮助"; symbol: "help"
                onClicked: page.helpRequested()
            }
            RemoteButton {
                objectName: "backHome"; text: "返回"; symbol: "back"; kind: "link"
                onClicked: page.home(page.accountMode)
            }
        }
        Popup {
            id: menu; objectName: "settingsMenu"
            x: bar.width - width - 22; y: bar.height - 6
            width: 248; height: menuColumn.implicitHeight + 16
            padding: 8; focus: true; modal: true; dim: false
            background: Rectangle { color: "white"; radius: 14; border.color: "#d6e2f5" }
            Overlay.modal: Rectangle { color: "#19182c54" }
            component Option: RemoteButton {
                id: option
                width: 232; height: 40; font.pixelSize: 14; kind: "quiet"
                contentItem: Item {
                    Text {
                        anchors.left: parent.left; anchors.leftMargin: 7; anchors.verticalCenter: parent.verticalCenter
                        text: option.text; font: option.font
                        color: option.hovered || option.kind === "link" ? "#305fee" : "#344664"
                    }
                    Glyph {
                        anchors.right: parent.right; anchors.rightMargin: 6; anchors.verticalCenter: parent.verticalCenter
                        width: 15; name: "right"
                    }
                }
            }
            Column {
                id: menuColumn; spacing: 2
                Switch {
                    id: shareWallpaper
                    objectName: "shareWallpaper"
                    width: 232; height: 42; font.pixelSize: 14; palette.highlight: "#305fee"
                    text: "向同账号设备显示本机壁纸"
                    checked: session.account.wallpapers.enabled
                    onClicked: session.account.wallpapers.enabled = checked
                    contentItem: Text {
                        leftPadding: 7; text: shareWallpaper.text; font: shareWallpaper.font
                        color: "#344664"; verticalAlignment: Text.AlignVCenter
                    }
                    indicator: Rectangle {
                        anchors.right: parent.right; anchors.rightMargin: 11; anchors.verticalCenter: parent.verticalCenter
                        width: 34; height: 20; radius: 10
                        color: shareWallpaper.checked ? "#305fee" : "#99a6ba"
                        border.width: shareWallpaper.visualFocus ? 2 : 0; border.color: "#81aeff"
                        Rectangle {
                            x: shareWallpaper.checked ? 17 : 3; y: 3
                            width: 14; height: 14; radius: 7; color: "white"
                        }
                    }
                    ToolTip.visible: hovered
                    ToolTip.delay: 600
                    ToolTip.text: "仅同步主屏壁纸缩略图。关闭后，登录时清除当前账号保存的本机封面。"
                }
                Rectangle { width: 232; height: 1; color: "#e1e8f4" }
                Option {
                    objectName: "generalButton"; text: "常规设置"
                    onClicked: { menu.close(); preferences.show(text) }
                }
                Option {
                    objectName: "mediaButton"; text: "画面设置"
                    onClicked: { menu.close(); media.open() }
                }
                Option {
                    objectName: "securityButton"; text: "安全设置"
                    onClicked: { menu.close(); preferences.show(text) }
                }
                Option {
                    objectName: "advancedButton"; text: "高级连接"
                    onClicked: { menu.close(); page.changeMode(false) }
                }
                Rectangle { width: 232; height: 1; color: "#e1e8f4" }
                Option {
                    objectName: "updateButton"; text: "检查更新"; enabled: !!page.updater
                    visible: !offer.visible
                    onClicked: { menu.close(); page.updateRequested() }
                }
                Option {
                    id: offer; objectName: "updateOffer"
                    visible: !!page.updater && page.updater.phase === Updater.Available
                    kind: "link"
                    text: visible ? "新版本  v" + page.updater.version : ""
                    onClicked: { menu.close(); page.updateRequested() }
                }
                Option {
                    objectName: "aboutButton"; text: "关于 Smart Remote"
                    onClicked: { menu.close(); preferences.show(text) }
                }
                Option {
                    objectName: "trayButton"; text: "收起到托盘"; visible: page.trayAvailable
                    onClicked: { menu.close(); page.trayRequested() }
                }
            }
        }
        RemoteButton {
            objectName: "sessionHelp"
            visible: !page.idle
            anchors.right: disableAutoAdminButton.visible ? disableAutoAdminButton.left : parent.right
            anchors.rightMargin: disableAutoAdminButton.visible ? 8 : 22
            anchors.verticalCenter: parent.verticalCenter
            symbol: "help"; text: "使用帮助"; kind: "quiet"
            onClicked: page.helpRequested()
        }
    }

    Item {
        id: cards
        width: Math.min(accountPanel.visible && accountPanel.online ? 1640 : 1050,
                        page.width - (page.width < 988 ? 52 : 80))
        height: Math.min(page.accountMode && page.idle && !page.advanced ? page.height : 526,
                         page.height - bar.height - 2 * anchors.topMargin)
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: bar.bottom
        anchors.topMargin: page.height < 565 ? 20 : 32

        AccountPanel {
            id: accountPanel
            anchors.fill: parent
            visible: page.idle && !page.advanced && page.accountMode
            onServerRequested: page.showServer()
            onAccountRequested: accountMenu.open()
        }
        AssistPanel {
            anchors.fill: parent
            visible: page.idle && !page.advanced && !page.accountMode
            onLoginRequested: { page.home(true); accountPanel.openLogin() }
        }
        ServerPanel {
            anchors.fill: parent
            visible: page.idle && page.advanced && page.serverMode
            onSaved: { page.home(true); session.inform("已保存服务器设置") }
        }
        Rectangle {
            id: hostCard
            visible: page.showManual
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
                    color: session.elevated && (page.pending || (page.sharing && session.autoGranted)) ? "#934608" : page.muted
                    readonly property bool updateAllowed: !!page.updater && page.updater.installed &&
                                page.updater.allowPeerUpdates && (!session.elevated || page.updater.hasStandardLauncher)
                    text: page.pending ? (session.elevated ?
                          "管理员控制可操作高权限窗口并临时切换主屏分辨率。" :
                          "允许控制后，对方可操作键鼠并临时切换主屏分辨率。") +
                          (session.clipboardEnabled ? "支持时将双向同步剪贴板。" : "") +
                          (updateAllowed ? "对方还可发起官方更新并重连。" : "仅查看不允许这些操作。") :
                          page.sharing && session.controllerCount > 1 ?
                          "每次只接受一台设备的键鼠输入，松开按键并短暂停顿即可交接。多人连接时暂停剪贴板同步。" :
                          page.sharing && session.autoGranted ?
                          (session.elevated ? "同账号设备已免确认获得管理员控制。" : "同账号设备已免确认控制本机。") +
                          "撤销并断开后，该设备下次连接需要确认。" :
                          page.sharing && session.trustedPeer ? "受信任设备正在控制本机，可立即撤销授权并断开。" :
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
            visible: page.showManual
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
                    text: page.registering ? "验证中继接入密钥" : page.pending ? "是否允许连接？" :
                          page.sharing && session.controllerCount ? session.controllerCount + " 台设备控制中" : page.sharing ? "共享详情" :
                          session.state === Session.Waiting ? "等待对方确认" : "正在验证连接"
                }
                RemoteButton {
                    objectName: "manageControllers"
                    visible: page.sharing && (session.controllerCount || session.additionalSessions)
                    text: session.pendingController ? "确认新请求" : "管理设备"
                    kind: "outline"; height: 34; font.pixelSize: 14
                    anchors.right: parent.right
                    onClicked: controllerPanel.open()
                }
                Note {
                    id: peerHint
                    anchors.top: peerTitle.bottom
                    anchors.topMargin: 10
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: page.pending && page.assistance ? "临时验证码已使用，请核实协助者的设备 ID。本次授权仅对本次连接有效。" :
                          page.pending && session.accountSession ? "请核对同账号设备名称和身份尾号，陌生请求请拒绝。" :
                          page.pending && session.viaRelay ? "下方为中继地址，请另行核实对方身份。" :
                          page.pending ? "请核对请求方的地址，陌生请求请直接拒绝。" :
                          page.sharing && session.pendingController ? "有新的控制请求，等待你在本机确认。" :
                          page.sharing && session.clipboardActive ? "正在双向同步剪贴板中的文本和图片。" :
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
                            text: page.registering ? session.address : session.additionalSessions ?
                                  session.controllers.map(p => p.name.split("  ·  ")[0]).join("、") : session.peer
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
                        visible: session.accountSession && !page.assistance
                        text: session.elevated ? "信任此设备，今后免确认授予管理员控制" : "信任此设备，今后可免确认控制本机"
                        font.pixelSize: 14
                        palette.highlight: "#305fee"
                    }
                    RemoteButton {
                        objectName: "allowControl"
                        width: parent.width; symbol: "pointer"
                        text: session.elevated ? (trustControl.checked ? "授权管理员控制并信任" : "允许本次管理员控制") :
                              trustControl.checked ? "允许控制并信任此设备" : "允许查看和控制"
                        onClicked: session.approve(true, allowAudio.checked,
                                                   trustControl.visible && !session.elevated && trustControl.checked,
                                                   trustControl.visible && session.elevated && trustControl.checked)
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
                    text: (session.additionalSessions ? "打开「管理设备」查看身份和断开指定连接。" :
                          (page.captureBackend ? page.captureBackend + "  ·  " : "") +
                          session.backend + "   " + session.fps + " fps   " + (session.throughput / 1000).toFixed(1) + " Mbps" +
                          "\n目标  " + session.streamInfo) +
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
                        enabled: !session.additionalSessions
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
                        visible: !session.additionalSessions && (session.autoGranted || session.trustedPeer)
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
                    text: page.sharing ? (session.controllerCount > 1 ? "结束全部共享" : "结束共享") : "取消连接"
                    symbol: page.sharing ? "stop" : ""
                    kind: page.sharing ? "danger" : "outline"
                    onClicked: session.stop()
                }
            }
        }
    }
    Popup {
        id: controllerPanel
        objectName: "controllerPanel"
        property bool forRequest: false
        function closeResolved() {
            if (forRequest && !session.pendingController) close()
        }
        Timer {
            running: controllerPanel.visible && !session.pendingController
            interval: 30000
            onTriggered: controllerPanel.close()
        }
        anchors.centerIn: parent
        width: 592; height: roster.implicitHeight + 48
        padding: 24; modal: true; focus: true
        closePolicy: session.pendingController ? Popup.NoAutoClose : Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onAboutToShow: session.setManagingControllers(true)
        onClosed: { forRequest = false; session.setManagingControllers(false) }
        background: Rectangle { color: "white"; radius: 18 }
        Overlay.modal: Rectangle { color: "#66101f3e" }
        Column {
            id: roster
            width: parent.width; spacing: 12
            Heading { text: "控制设备  ·  " + session.controllerCount + " / 4"; font.pixelSize: 21 }
            Note {
                width: parent.width; wrapMode: Text.Wrap
                text: session.pendingController ?
                      "已暂停远程输入。请核对新设备的名称和身份尾号。" +
                      (session.elevated ? "本次允许将授予管理员控制。" : "本次允许将授予键鼠控制。") :
                      "仅本机可管理设备。远程单击本窗口可收起，30 秒后自动关闭。"
            }
            Repeater {
                model: session.controllers
                delegate: Rectangle {
                    id: deviceRow
                    required property var modelData
                    width: roster.width; height: 62; radius: 10
                    color: modelData.pending ? "#fff6df" : "#f3f6fc"
                    Column {
                        x: 12; width: actions.x - 22; spacing: 3
                        anchors.verticalCenter: parent.verticalCenter
                        Caption {
                            text: deviceRow.modelData.name; textFormat: Text.PlainText
                            width: parent.width; elide: Text.ElideMiddle
                        }
                        Note {
                            text: deviceRow.modelData.pending ? "等待确认" : deviceRow.modelData.connecting ?
                                  "正在连接" : deviceRow.modelData.controlling ? "已授权控制" : "仅查看"
                            font.pixelSize: 12
                        }
                    }
                    Row {
                        id: actions
                        spacing: 6; anchors.right: parent.right; anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        RemoteButton {
                            objectName: "approveController_" + deviceRow.modelData.id
                            visible: deviceRow.modelData.pending
                            text: "本次允许"; height: 36; font.pixelSize: 14
                            onClicked: session.approveController(deviceRow.modelData.id)
                        }
                        RemoteButton {
                            visible: deviceRow.modelData.canRevoke && deviceRow.modelData.controlling
                            text: "撤销并断开"; kind: "quiet"; height: 36
                            onClicked: session.disconnectController(deviceRow.modelData.id, true)
                        }
                        RemoteButton {
                            objectName: "disconnectController_" + deviceRow.modelData.id
                            text: deviceRow.modelData.pending ? "拒绝" : "断开"
                            kind: "cancel"; height: 36; font.pixelSize: 14
                            onClicked: session.disconnectController(deviceRow.modelData.id)
                        }
                    }
                }
            }
            CheckBox {
                text: "单人控制时同步剪贴板中的文本和图片"
                checked: session.clipboardEnabled
                font.pixelSize: 14; palette.highlight: "#305fee"
                onToggled: session.clipboardEnabled = checked
            }
            RemoteButton {
                objectName: "closeControllers"
                anchors.right: parent.right; height: 38
                text: "完成"; enabled: !session.pendingController
                onClicked: controllerPanel.close()
            }
        }
    }
    Popup {
        id: addDevice
        anchors.centerIn: parent; modal: true; focus: true; width: 370; height: 216; padding: 26
        background: Rectangle { color: "white"; radius: 17 }
        Overlay.modal: Rectangle { color: "#4410203b" }
        Column {
            width: parent.width; spacing: 18
            Heading { text: "添加设备"; font.pixelSize: 19 }
            Note { width: parent.width; wrapMode: Text.Wrap; lineHeight: 1.4
                   text: "在另一台电脑打开 Smart Remote，登录同一账号，设备就会自动出现在这里。" }
            RemoteButton { anchors.right: parent.right; text: "知道了"; height: 38; onClicked: addDevice.close() }
        }
    }
}
