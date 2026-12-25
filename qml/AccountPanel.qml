pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Item {
    id: panel
    required property real pad
    readonly property var account: session.account
    readonly property bool online: account.online
    readonly property bool compact: height - pad * 2 < 415
    readonly property int fieldHeight: compact ? 42 : 48
    signal serverRequested()
    property bool creating: false
    property bool trusts: false
    property string removing: ""

    function submit() {
        if (!visible || online || account.busy) return
        account.login(account.server, account.pin,
                      user.text.trim(), password.text, device.text.trim(), creating)
        password.clear()
        password.revealed = false
    }
    // Account fields share a notification signal with login errors. Restore
    // saved values once so validation feedback cannot overwrite user edits.
    Component.onCompleted: {
        user.text = account.user
        device.text = account.name || session.machine
    }
    onOnlineChanged: {
        trusts = false
        removing = ""
        creating = false
    }
    onVisibleChanged: {
        if (!visible) {
            removing = ""
            password.clear()
            password.revealed = false
        }
    }
    onTrustsChanged: removing = ""
    Timer { id: clearRemoval; interval: 4500; onTriggered: panel.removing = "" }

    component LabelText: Text {
        color: "#344664"
        font.pixelSize: 14
        textFormat: Text.PlainText
    }
    component Heading: LabelText {
        color: "#172541"
        font.weight: Font.DemiBold
        font.pixelSize: 25
    }
    component Field: Entry {
        width: parent.width
        height: panel.fieldHeight
        font.pixelSize: 15
    }
    Rectangle {
        id: connection
        visible: !panel.online && !panel.trusts
        enabled: !panel.account.busy
        width: Math.round((parent.width - 24) * 0.48)
        height: parent.height
        radius: 21
        border.color: "#d4e2fc"
        gradient: Gradient {
            GradientStop { position: 0; color: "#e5eeff" }
            GradientStop { position: 1; color: "#eef4ff" }
        }
        Item {
            anchors.fill: parent
            anchors.margins: panel.pad
            Heading { id: heading; text: "随时连接自己的电脑" }
            LabelText {
                id: hint
                anchors.top: heading.bottom
                anchors.topMargin: 8
                width: parent.width; wrapMode: Text.Wrap
                text: "两台电脑登录同一账号，选择在线设备即可连接。"
                color: "#5f718d"
            }
            Image {
                anchors.top: hint.bottom
                anchors.bottom: serverForm.top
                anchors.margins: 10
                width: parent.width
                source: "devices.svg"
                sourceSize: Qt.size(1075, 490)
                fillMode: Image.PreserveAspectFit
            }
            Column {
                id: serverForm
                anchors.bottom: parent.bottom
                width: parent.width
                spacing: panel.compact ? 8 : 14
                Row {
                    spacing: 9
                    Glyph { name: "network"; width: 19; ink: "#315fe7" }
                    LabelText { text: "自动选择局域网、P2P 或服务器中继" }
                }
                Row {
                    spacing: 9
                    Glyph { name: "shield"; width: 19; ink: "#315fe7" }
                    LabelText { text: "端到端加密，免确认权限可随时撤销" }
                }
                RemoteButton {
                    objectName: "serverShortcut"
                    x: -14; kind: "link"
                    text: panel.account.server === panel.account.defaultServer &&
                          panel.account.pin === panel.account.defaultPin ? "内置服务器  ·  更改" : "自定义服务器  ·  更改"
                    onClicked: panel.serverRequested()
                }
            }
        }
    }
    Rectangle {
        visible: connection.visible
        anchors.left: connection.right
        anchors.leftMargin: 24
        anchors.right: parent.right
        height: parent.height
        radius: 21; border.color: "#dee5f0"
        Item {
            anchors.fill: parent
            anchors.margins: panel.pad
            enabled: !panel.account.busy
            Heading { text: panel.creating ? "注册账号" : "登录账号" }
            RemoteButton {
                objectName: "accountToggle"
                anchors.right: parent.right
                text: panel.creating ? "已有账号，去登录" : "注册新账号"
                kind: "link"
                onClicked: {
                    panel.creating = !panel.creating
                    password.clear()
                    password.revealed = false
                    user.forceActiveFocus()
                }
            }
            Column {
                id: credentials
                width: parent.width
                y: panel.compact ? 46 : 62
                spacing: panel.compact ? 5 : 9
                LabelText { text: "账号" }
                Field {
                    id: user
                    objectName: "accountUser"
                    Accessible.name: "账号"
                    maximumLength: 32
                    placeholderText: "3–32 位，支持字母、数字和 _ . -"
                    onAccepted: password.forceActiveFocus()
                }
                Item { width: 1; height: 1 }
                LabelText { text: "密码" }
                Field {
                    id: password
                    objectName: "accountPassword"
                    Accessible.name: "密码"
                    secret: true; secretLabel: "密码"
                    maximumLength: 128
                    placeholderText: "10–128 个字符"
                    inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    onAccepted: device.text.trim() ? panel.submit() : device.forceActiveFocus()
                }
                Item { width: 1; height: 1 }
                LabelText { text: "本机名称" }
                Field {
                    id: device
                    objectName: "accountName"
                    Accessible.name: "本机名称"
                    font.family: "Microsoft YaHei UI"
                    maximumLength: 48
                    placeholderText: "例如  实验室电脑"
                    symbol: "monitor"
                    onAccepted: panel.submit()
                }
            }
            LabelText {
                anchors.top: credentials.bottom
                anchors.bottom: submitButton.top
                verticalAlignment: Text.AlignVCenter
                width: parent.width
                wrapMode: Text.Wrap
                elide: Text.ElideRight
                color: "#bd3943"; font.pixelSize: 13
                text: panel.account.error
            }
            Row {
                id: submitButton
                width: parent.width
                anchors.bottom: parent.bottom
                spacing: 8
                RemoteButton {
                    objectName: "accountSubmit"
                    width: parent.width - (localTrust.visible ? localTrust.width + parent.spacing : 0)
                    height: panel.compact ? 44 : 50
                    text: panel.account.busy ? "正在验证…" : panel.creating ? "注册并登录" : "登录"
                    onClicked: panel.submit()
                }
                RemoteButton {
                    id: localTrust
                    objectName: "localTrust"
                    visible: panel.account.trustedDevices.length > 0
                    text: "管理本机授权"; kind: "quiet"
                    anchors.verticalCenter: parent.verticalCenter
                    onClicked: {
                        password.clear()
                        password.revealed = false
                        panel.trusts = true
                    }
                }
            }
        }
    }
    Rectangle {
        visible: panel.online || panel.trusts
        anchors.fill: parent
        border.color: "#dee5f0"
        radius: 21
        Item {
            anchors.fill: parent
            anchors.margins: panel.pad
            Row {
                id: tabs
                spacing: 12
                RemoteButton {
                    objectName: "allDevicesTab"
                    text: panel.online ? "我的设备" : "返回登录"
                    kind: panel.trusts ? "quiet" : "primary"
                    height: 38; font.pixelSize: 15
                    onClicked: panel.trusts = false
                }
                RemoteButton {
                    objectName: "trustedTab"
                    text: "受信任设备  " + panel.account.trustedDevices.length
                    kind: panel.trusts ? "primary" : "quiet"
                    height: 38; font.pixelSize: 15
                    onClicked: panel.trusts = true
                }
            }
            LabelText {
                visible: panel.online
                anchors.left: tabs.right
                anchors.leftMargin: 24
                anchors.right: logout.left
                anchors.rightMargin: 6
                anchors.verticalCenter: tabs.verticalCenter
                color: "#516687"
                text: panel.account.user + "   ·   " + (panel.account.deviceNumber ? "设备 ID  " +
                      panel.account.deviceNumber.replace(/(\d{3})(\d{3})(\d{3})/, "$1 $2 $3") : "兼容模式")
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideMiddle
            }
            RemoteButton {
                id: logout
                objectName: "accountLogout"
                visible: panel.online
                anchors.right: parent.right
                anchors.verticalCenter: tabs.verticalCenter
                text: "退出登录"; kind: "quiet"
                onClicked: panel.account.logout()
            }
            LabelText {
                id: summary
                anchors.top: tabs.bottom
                anchors.topMargin: panel.compact ? 12 : 18
                width: parent.width
                text: panel.trusts ? "这些设备已获准免确认控制本机。撤销后，下次连接需重新确认。" :
                      "在另一台电脑登录同一账号即可加入列表。首次连接需要被控端确认。"
                color: "#5f718d"
            }
            ListView {
                id: list
                objectName: "accountList"
                anchors.top: summary.bottom
                anchors.topMargin: panel.compact ? 12 : 18
                anchors.bottom: status.top
                anchors.bottomMargin: 8
                width: parent.width
                clip: true
                spacing: 6
                model: panel.trusts ? panel.account.trustedDevices : panel.account.devices
                ScrollBar.vertical: ScrollBar {}
                LabelText {
                    anchors.centerIn: parent
                    visible: !list.count
                    color: "#5f718d"
                    text: panel.trusts ? "尚未授权任何设备免确认控制本机" : "正在同步设备…"
                }
                delegate: Rectangle {
                    id: row
                    required property var modelData
                    readonly property bool self: modelData.id === panel.account.id
                    readonly property bool trusted: panel.trusts || !!modelData.trusted
                    width: list.width - 14
                    height: panel.compact ? 72 : 82
                    color: self ? "#edf4ff" : "#f6f8fc"
                    radius: 13
                    Glyph {
                        name: panel.trusts ? "shield" : "monitor"
                        ink: "#3560d8"; width: 25
                        x: 20; anchors.verticalCenter: parent.verticalCenter
                    }
                    Column {
                        x: 62
                        width: parent.width - (panel.trusts ? 210 : 470)
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 4
                        LabelText {
                            width: parent.width
                            elide: Text.ElideMiddle
                            text: row.modelData.name + (row.self ? "   ·   本机" : "")
                            font.weight: Font.DemiBold
                            font.pixelSize: 16
                            color: "#172541"
                        }
                        LabelText {
                            width: parent.width
                            elide: Text.ElideMiddle
                            text: (panel.trusts ? row.modelData.user + "    " : "") +
                                  (row.modelData.administrator ? "管理员授权    " : row.trusted ? "普通授权    " : "") +
                                  "身份尾号  " + row.modelData.id.slice(-12)
                            color: "#5f718d"; font.pixelSize: 13
                        }
                    }
                    Row {
                        visible: !panel.trusts
                        x: parent.width - 388
                        spacing: 8
                        anchors.verticalCenter: parent.verticalCenter
                        Rectangle {
                            width: 8; height: 8; radius: 4
                            anchors.verticalCenter: parent.verticalCenter
                            color: row.modelData.busy ? "#e59227" : row.modelData.online ? "#0ba67e" : "#9caac0"
                        }
                        LabelText {
                            text: row.modelData.busy ? "忙碌" : row.modelData.online ? "在线" : "离线"
                            color: row.modelData.busy ? "#9c5c0b" : row.modelData.online ? "#08795e" : "#637492"
                        }
                    }
                    Row {
                        anchors.right: parent.right
                        anchors.rightMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 8
                        RemoteButton {
                            objectName: "accountRevoke_" + row.modelData.id
                            visible: row.trusted
                            text: "撤销授权"; kind: "cancel"
                            height: 36; font.pixelSize: 14
                            onClicked: panel.account.revoke(row.modelData.id)
                        }
                        RemoteButton {
                            objectName: "accountRemove_" + row.modelData.id
                            visible: !panel.trusts && !row.self && !row.modelData.online
                            text: panel.removing === row.modelData.id ? "确认移除" : "移除"
                            kind: panel.removing === row.modelData.id ? "cancel" : "quiet"
                            height: 36; font.pixelSize: 14
                            onClicked: {
                                if (panel.removing === row.modelData.id) {
                                    panel.removing = ""
                                    panel.account.remove(row.modelData.id)
                                } else {
                                    panel.removing = row.modelData.id
                                    clearRemoval.restart()
                                }
                            }
                        }
                        RemoteButton {
                            objectName: "accountCall_" + row.modelData.id
                            visible: !panel.trusts && !row.self
                            enabled: !!row.modelData.online && !row.modelData.busy
                            text: "远程控制"; height: 36; width: 106; font.pixelSize: 14
                            onClicked: panel.account.call(row.modelData.id)
                        }
                    }
                }
            }
            LabelText {
                id: status
                anchors.bottom: parent.bottom
                width: parent.width
                color: panel.account.error ? "#bd3943" : "#617593"
                font.pixelSize: 13
                text: panel.account.error || (panel.trusts ? "免确认授权不含系统声音。请仅信任自己管理的设备。" :
                      "在本机选择「受信任设备」可查看或撤销无人值守授权。")
                wrapMode: Text.Wrap
            }
        }
    }
}
