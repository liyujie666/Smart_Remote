pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Popup {
    id: dialog
    objectName: "exitConfirmation"
    required property bool trayAvailable
    signal hideRequested()
    signal exitConfirmed()
    anchors.centerIn: parent
    width: 472
    height: content.implicitHeight + 56
    padding: 28
    z: 1000
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    onClosed: session.cancelExit()
    onOpened: cancel.forceActiveFocus()
    background: Rectangle { radius: 18; color: "white" }
    Overlay.modal: Rectangle { color: "#77101f3e" }
    Connections {
        target: session
        function onExitRemainingChanged() {
            if (!session.exitRemaining) dialog.close()
            else if (!dialog.visible) dialog.open()
        }
    }
    Column {
        id: content
        width: parent.width
        spacing: 18
        Row {
            spacing: 12
            Rectangle {
                width: 40; height: 40; radius: 12; color: "#fff0f1"
                Glyph { anchors.centerIn: parent; name: "monitor"; width: 23; ink: "#cc364a" }
            }
            Text {
                objectName: "exitTitle"
                anchors.verticalCenter: parent.verticalCenter
                text: session.controlAllowed ? "本机正在被远程控制" : "本机正在共享屏幕"
                color: "#172541"; font.pixelSize: 21; font.weight: Font.DemiBold
            }
        }
        Text {
            width: parent.width; wrapMode: Text.Wrap
            text: "确定要断开当前连接并退出 Smart Remote 吗？"
            font.pixelSize: 15; lineHeight: 1.35; color: "#344664"
        }
        Text {
            width: parent.width; wrapMode: Text.Wrap
            text: (session.controlAllowed ? "远程控制仍可使用，" : "") +
                  session.exitRemaining + " 秒后自动取消退出。"
            font.pixelSize: 14; color: "#526582"
        }
        Row {
            anchors.right: parent.right
            spacing: 10
            RemoteButton {
                objectName: "exitToTray"; visible: dialog.trayAvailable
                text: "收起到托盘"; kind: "quiet"; font.pixelSize: 14; height: 42
                onClicked: dialog.hideRequested()
            }
            RemoteButton {
                id: cancel
                objectName: "cancelExit"
                text: "取消"; kind: "outline"; font.pixelSize: 15; width: 86; height: 42
                onClicked: session.cancelExit()
            }
            RemoteButton {
                objectName: "confirmExit"
                text: "断开并退出"; kind: "danger"; font.pixelSize: 15; height: 42
                onClicked: if (session.confirmExit()) dialog.exitConfirmed()
            }
        }
    }
}
