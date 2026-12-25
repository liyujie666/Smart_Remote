pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Rectangle {
    id: panel
    readonly property var account: session.account
    readonly property bool compact: height < 460
    signal saved()
    radius: 20; color: "white"; border.color: "#dee5f0"
    onVisibleChanged: if (visible) {
        server.text = account.server
        pin.text = account.pin
    }
    component LabelText: Text {
        textFormat: Text.PlainText
        font.pixelSize: 14; color: "#344664"; lineHeight: 1.3
    }
    Rectangle {
        width: parent.width * 0.36; height: parent.height
        color: "#eaf1ff"; radius: 20
        Column {
            anchors.fill: parent; anchors.margins: panel.compact ? 24 : 32
            spacing: panel.compact ? 16 : 22
            Glyph { name: "network"; width: 34; ink: "#315fe7" }
            LabelText { text: "自定义服务器"; font.pixelSize: 22; font.weight: Font.DemiBold; color: "#172541" }
            LabelText {
                width: parent.width; wrapMode: Text.Wrap
                text: "登录、设备列表与远程协助使用同一个账号服务器。切换服务器前请先退出登录。"
            }
            LabelText {
                width: parent.width; wrapMode: Text.Wrap
                text: "请通过可信渠道核对管理员提供的证书指纹。切换服务器后，原有的设备信任仅对原服务器有效。"
            }
            LabelText {
                width: parent.width; wrapMode: Text.Wrap
                text: "内置地址  " + panel.account.defaultServer
                color: "#305ccc"
            }
        }
    }
    Item {
        x: parent.width * 0.36; width: parent.width - x; height: parent.height
        Item {
            anchors.fill: parent; anchors.margins: panel.compact ? 24 : 34
            Column {
                width: parent.width; spacing: panel.compact ? 9 : 15
                enabled: !panel.account.online && !panel.account.busy
                LabelText { text: "账号服务器地址" }
                Entry {
                    id: server; objectName: "accountServer"
                    Accessible.name: "账号服务器地址"; width: parent.width; height: 46
                    placeholderText: "域名或 IPv4 地址，信令端口默认 45875"
                    maximumLength: 259; symbol: "network"
                    onAccepted: pin.forceActiveFocus()
                }
                LabelText { text: "服务器证书指纹  ·  SHA-256" }
                TextArea {
                    id: pin; objectName: "accountPin"
                    Accessible.name: "服务器证书指纹"
                    width: parent.width; height: 78; padding: 12
                    placeholderText: "粘贴并核对服务器提供的 64 位指纹"
                    placeholderTextColor: "#75859e"; color: "#1d2c49"
                    font.family: text.length ? "Consolas" : "Microsoft YaHei UI"
                    font.pixelSize: 15; textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.WrapAnywhere; selectByMouse: true; clip: true
                    background: Rectangle {
                        radius: 10; border.width: pin.activeFocus ? 2 : 1
                        border.color: pin.activeFocus ? "#4d79f5" : "#d6deec"
                    }
                }
                LabelText {
                    width: parent.width; wrapMode: Text.Wrap; color: "#b93143"; font.pixelSize: 13
                    text: panel.account.error
                }
            }
            Row {
                anchors.bottom: parent.bottom; anchors.right: parent.right; spacing: 10
                RemoteButton {
                    objectName: "defaultServer"
                    visible: !panel.account.online
                    kind: "quiet"; text: "恢复内置配置"; height: 44
                    onClicked: { server.text = panel.account.defaultServer; pin.text = panel.account.defaultPin }
                }
                RemoteButton {
                    objectName: "saveServer"
                    text: panel.account.online ? "退出登录以修改" : "保存并返回"
                    enabled: !panel.account.busy; height: 44
                    onClicked: {
                        if (panel.account.online) panel.account.logout()
                        else if (panel.account.setServer(server.text, pin.text.replace(/[\s:]/g, ""))) panel.saved()
                    }
                }
            }
        }
    }
}
