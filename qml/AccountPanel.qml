pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Item {
    id: panel
    readonly property var account: session.account
    readonly property bool online: account.online
    property bool loginVisible: false
    property bool creating: false
    signal serverRequested()
    signal accountRequested()
    function openLogin() {
        loginVisible = true
        user.forceActiveFocus()
    }
    function showTrust() { trusted.open() }
    function closeOverlays() { trusted.close(); details.close() }
    function submit() {
        if (!visible || online || account.busy || !loginVisible) return
        account.login(account.server, account.pin, user.text.trim(), password.text, device.text.trim(), creating)
        password.clear()
        password.revealed = false
    }
    Component.onCompleted: {
        user.text = account.user
        device.text = account.name || session.machine
    }
    onOnlineChanged: {
        closeOverlays()
        creating = false
        if (!online && account.error) loginVisible = true
        if (online) {
            loginVisible = false
            user.text = account.user
        }
        device.text = account.name || session.machine
    }
    onVisibleChanged: {
        if (!visible) {
            closeOverlays()
            password.clear()
            password.revealed = false
        }
    }

    component Label: Text {
        color: "#5e6c85"; font.pixelSize: 14; textFormat: Text.PlainText
    }
    component Heading: Label {
        color: "#172541"; font.pixelSize: 20; font.weight: Font.DemiBold
    }
    TrustedDevices { id: trusted }
    DeviceDetails { id: details }
    Column {
        anchors.centerIn: parent
        visible: !panel.online && !panel.loginVisible
        spacing: 20
        Glyph {
            anchors.horizontalCenter: parent.horizontalCenter
            name: "monitor"; width: 48; weight: 1.35; ink: "#315df4"
        }
        Heading { text: "登录后查看你的设备"; font.pixelSize: 18 }
        RemoteButton {
            anchors.horizontalCenter: parent.horizontalCenter
            objectName: "openAccount"
            text: "打开账户"; height: 40; width: 112; font.pixelSize: 15
            onClicked: panel.accountRequested()
        }
    }
    Rectangle {
        visible: !panel.online && panel.loginVisible
        anchors.centerIn: parent
        color: "white"; radius: 16; border.color: "#e1e6f0"
        width: 430; height: Math.min(410, panel.height)
        Item {
            anchors.fill: parent; anchors.margins: 26
            enabled: !panel.account.busy
            Heading { text: panel.creating ? "注册账号" : "登录账号" }
            RemoteButton {
                objectName: "accountToggle"
                anchors.right: parent.right
                text: panel.creating ? "去登录" : "注册新账号"; kind: "link"
                onClicked: {
                    panel.creating = !panel.creating
                    password.clear(); password.revealed = false; user.forceActiveFocus()
                }
            }
            Column {
                y: 48; width: parent.width; spacing: 8
                Label { text: "账号" }
                Entry {
                    id: user; objectName: "accountUser"; Accessible.name: "账号"
                    width: parent.width; height: 42; font.pixelSize: 15
                    maximumLength: 32; placeholderText: "3–32 位，支持字母、数字和 _ . -"
                    onAccepted: password.forceActiveFocus()
                }
                Label { text: "密码" }
                Entry {
                    id: password; objectName: "accountPassword"; Accessible.name: "密码"
                    width: parent.width; height: 42; font.pixelSize: 15
                    secret: true; secretLabel: "密码"; maximumLength: 128
                    placeholderText: "10–128 个字符"
                    inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    onAccepted: device.text.trim() ? panel.submit() : device.forceActiveFocus()
                }
                Label { text: "本机名称" }
                Entry {
                    id: device; objectName: "accountName"; Accessible.name: "本机名称"
                    width: parent.width; height: 42; font.pixelSize: 15; font.family: "Microsoft YaHei UI"
                    maximumLength: 48; placeholderText: "例如  实验室电脑"; symbol: "monitor"
                    onAccepted: panel.submit()
                }
                Label {
                    text: panel.account.error; width: parent.width; wrapMode: Text.Wrap
                    color: "#bd3943"; font.pixelSize: 13
                }
            }
            Row {
                width: parent.width; anchors.bottom: parent.bottom; spacing: 12
                RemoteButton {
                    objectName: "serverShortcut"; kind: "quiet"; height: 40; width: 130
                    text: panel.account.server === panel.account.defaultServer &&
                          panel.account.pin === panel.account.defaultPin ? "内置服务器" : "自定义服务器"
                    onClicked: panel.serverRequested()
                }
                RemoteButton {
                    objectName: "accountSubmit"; height: 40; width: 236
                    text: panel.account.busy ? "登录中…" : panel.creating ? "注册并登录" : "登录"
                    onClicked: panel.submit()
                }
            }
        }
    }

    GridView {
        id: grid
        objectName: "accountList"
        visible: panel.online
        anchors.fill: parent
        clip: true; boundsBehavior: Flickable.StopAtBounds
        readonly property int gap: 22
        readonly property int columns: Math.max(2, Math.floor((width + gap) / 386))
        readonly property int cardWidth: Math.floor((width - gap * (columns - 1) - 6) / columns)
        readonly property int pictureHeight: Math.min(Math.round(cardWidth * 9 / 16), height - 98)
        cellWidth: Math.floor((width - 6) / columns)
        cellHeight: pictureHeight + 86 + gap
        model: panel.account.devices
        ScrollBar.vertical: ScrollBar { policy: grid.contentHeight > grid.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }
        delegate: Item {
            id: holder
            required property var modelData
            required property int index
            readonly property bool self: modelData.id === panel.account.id
            readonly property bool available: modelData.online && !modelData.busy
            readonly property bool laptop: /笔记本|laptop|notebook/i.test(modelData.name)
            readonly property string icon: laptop ? "laptop" : "monitor"
            readonly property var image: panel.account.wallpapers.images[modelData.id]
            width: grid.cellWidth; height: grid.cellHeight
            Rectangle {
                id: card
                x: 2 + (holder.index % grid.columns) * (grid.gap / grid.columns)
                y: 2
                width: grid.cardWidth; height: grid.pictureHeight + 86
                radius: 16; color: "white"
                Rectangle {
                    anchors.fill: parent; anchors.topMargin: 4; anchors.bottomMargin: -3
                    z: -1; color: "#071a3454"; radius: 16
                }
                DeviceCover {
                    id: photo; objectName: "wallpaper_" + holder.modelData.id
                    width: parent.width; height: grid.pictureHeight
                    image: holder.image || null
                    opacity: holder.modelData.online ? 1 : 0.55
                    Glyph {
                        visible: !holder.image; anchors.centerIn: parent
                        name: holder.icon; width: 54; weight: 1.3; ink: "#7588aa"
                    }
                }
                Rectangle {
                    anchors.fill: parent; radius: 16; color: "transparent"
                    border.color: "#1917355f"
                }
                Item {
                    anchors.top: photo.bottom; anchors.bottom: parent.bottom; width: parent.width
                    Rectangle {
                        id: iconTile
                        x: 20; anchors.verticalCenter: parent.verticalCenter
                        width: 42; height: 42; radius: 12; color: "#f3f5f9"
                        Glyph { anchors.centerIn: parent; name: holder.icon; width: 23; ink: "#384863" }
                    }
                    Item {
                        x: iconTile.x + iconTile.width + 12
                        width: (connectButton.visible ? connectButton.x : more.x) - x - 10
                        anchors.verticalCenter: parent.verticalCenter; height: 43
                        Label {
                            id: title
                            text: holder.modelData.name
                            width: Math.min(implicitWidth, parent.width - (holder.self ? 50 : 0))
                            elide: Text.ElideMiddle; font.pixelSize: 17; font.weight: Font.DemiBold; color: "#15233f"
                            ToolTip.visible: hover.hovered && truncated
                            ToolTip.text: text
                            HoverHandler { id: hover }
                        }
                        Rectangle {
                            visible: holder.self; anchors.left: title.right; anchors.leftMargin: 8
                            anchors.verticalCenter: title.verticalCenter
                            width: 39; height: 21; radius: 5; color: "#eff2f7"
                            Label { anchors.centerIn: parent; text: "本机"; font.pixelSize: 12 }
                        }
                        Row {
                            anchors.bottom: parent.bottom; spacing: 6
                            Rectangle {
                                width: 7; height: 7; radius: 4
                                color: holder.modelData.busy ? "#e89116" : holder.modelData.online ? "#0bb383" : "#9caac0"
                                anchors.verticalCenter: parent.verticalCenter
                            }
                            Label {
                                font.pixelSize: 13
                                text: holder.modelData.busy ? "忙碌" : holder.modelData.online ? "在线" : "离线"
                            }
                        }
                    }
                    RemoteButton {
                        id: connectButton
                        objectName: "accountCall_" + holder.modelData.id
                        visible: !holder.self && holder.available
                        anchors.right: more.left; anchors.rightMargin: 6; anchors.verticalCenter: parent.verticalCenter
                        text: "连接"; width: 80; height: 38; font.pixelSize: 15
                        onClicked: panel.account.call(holder.modelData.id)
                    }
                    RemoteButton {
                        id: more
                        objectName: "deviceDetails_" + holder.modelData.id
                        anchors.right: parent.right; anchors.rightMargin: 12
                        anchors.verticalCenter: parent.verticalCenter
                        width: 36; height: 36; kind: "quiet"
                        Accessible.name: holder.modelData.name + " 设备详情"
                        ToolTip.visible: hovered; ToolTip.text: "设备详情"
                        contentItem: Glyph { name: "more"; weight: 3.2; ink: more.ink }
                        onClicked: details.show(holder.modelData)
                    }
                }
            }
        }
    }
    Label {
        visible: panel.online && (panel.account.error || !grid.count)
        anchors.horizontalCenter: parent.horizontalCenter; anchors.bottom: parent.bottom
        text: panel.account.error || "正在同步设备…"
        color: panel.account.error ? "#bd3943" : "#5e6c85"
    }
}
