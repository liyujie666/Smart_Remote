import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Popup {
    id: panel
    objectName: "adminPanel"
    anchors.centerIn: parent
    width: 516
    height: content.implicitHeight + 2 * padding
    padding: 28
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    background: Rectangle { color: "white"; radius: 20 }
    Overlay.modal: Rectangle { color: "#66101f3e" }
    onOpened: cancel.forceActiveFocus()

    Column {
        id: content
        width: parent.width
        spacing: 16
        Row {
            spacing: 10
            Glyph {
                name: "shield"; width: 26; ink: "#305fee"
                anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                text: "以管理员身份重启？"
                font.pixelSize: 22; font.weight: Font.DemiBold; color: "#172541"
            }
        }
        Text {
            width: parent.width; wrapMode: Text.Wrap; lineHeight: 1.3
            font.pixelSize: 15; color: "#344664"
            text: "只在需要对方操作本机任务管理器等高权限窗口时开启。请在本机确认 Windows 的权限请求。"
        }
        Rectangle {
            width: parent.width
            height: warning.implicitHeight + 26
            radius: 10; color: "#fff4e4"
            Text {
                id: warning
                anchors.centerIn: parent
                width: parent.width - 30
                wrapMode: Text.Wrap; lineHeight: 1.3
                font.pixelSize: 14; color: "#8d4c0b"
                text: "允许控制后，对方将能以管理员身份修改本机设置和文件。只有单独授权过管理员控制的同账号设备可以免确认。"
            }
        }
        Text {
            width: parent.width; wrapMode: Text.Wrap; lineHeight: 1.35
            font.pixelSize: 14; color: "#536886"
            text: "重启后需要重新登录。Windows 权限弹窗需在本机确认，安装更新时请使用普通模式。"
        }
        Row {
            anchors.right: parent.right
            spacing: 10
            RemoteButton {
                id: cancel
                objectName: "cancelAdmin"
                text: "取消"; kind: "quiet"; height: 42
                onClicked: panel.close()
            }
            RemoteButton {
                objectName: "confirmAdmin"
                text: "以管理员身份重启"
                height: 42; font.pixelSize: 15
                enabled: session.state === Session.Idle && !session.elevated && !session.account.busy
                onClicked: {
                    panel.close()
                    session.requestAdminRestart()
                }
            }
        }
    }
}
