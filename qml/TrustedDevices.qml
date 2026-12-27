pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Popup {
    id: dialog
    objectName: "trustedDevices"
    property string confirming: ""
    readonly property var account: session.account
    anchors.centerIn: parent
    modal: true; focus: true; width: 510; padding: 26
    height: 170 + Math.min(3, Math.max(1, list.count)) * 82
    background: Rectangle { color: "white"; radius: 17 }
    Overlay.modal: Rectangle { color: "#4410203b" }
    onClosed: confirming = ""
    Timer { id: reset; interval: 5000; onTriggered: dialog.confirming = "" }
    Text {
        text: "受信任设备"; font.pixelSize: 19; font.weight: Font.DemiBold; color: "#172541"
    }
    Text {
        y: 38; font.pixelSize: 14; color: "#5e6c85"
        text: "仅列出单独授权的设备。撤销后，该设备下次连接需要确认。"
    }
    ListView {
        id: list
        y: 72; width: parent.width; height: parent.height - y - 46
        clip: true; model: dialog.account.trustedDevices
        ScrollBar.vertical: ScrollBar {}
        Text {
            anchors.centerIn: parent; visible: !list.count
            font.pixelSize: 14; color: "#5e6c85"; text: "暂无单独授权的设备"
        }
        delegate: Item {
            id: peer
            required property var modelData
            width: list.width - 12; height: 82
            readonly property bool pending: dialog.confirming === modelData.id
            Rectangle { width: parent.width; height: 1; color: "#e1e8f4" }
            DeviceInfo { id: info; device: peer.modelData }
            Glyph { anchors.verticalCenter: parent.verticalCenter; name: info.icon; width: 21 }
            Column {
                x: 34; width: parent.width - 145; anchors.verticalCenter: parent.verticalCenter; spacing: 2
                Text {
                    width: parent.width; elide: Text.ElideMiddle; textFormat: Text.PlainText
                    text: peer.modelData.name; font.pixelSize: 15; font.weight: Font.DemiBold; color: "#172541"
                }
                Text {
                    width: parent.width; elide: Text.ElideMiddle; textFormat: Text.PlainText
                    text: peer.modelData.user + (peer.modelData.administrator ? "  ·  管理员权限" : "  ·  普通权限")
                    font.pixelSize: 12; color: "#5e6c85"
                }
                Text { text: "身份尾号  " + peer.modelData.id.slice(-12); font.pixelSize: 12; color: "#5e6c85" }
            }
            RemoteButton {
                objectName: "accountRevoke_" + peer.modelData.id
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                height: 35; kind: "cancel"; font.pixelSize: 14
                text: peer.pending ? "确认撤销" : "撤销授权"
                onClicked: {
                    if (peer.pending) {
                        dialog.confirming = ""
                        dialog.account.revoke(peer.modelData.id)
                    } else {
                        dialog.confirming = peer.modelData.id
                        reset.restart()
                    }
                }
            }
        }
    }
    RemoteButton {
        objectName: "allDevicesTab"
        anchors.bottom: parent.bottom; anchors.right: parent.right
        height: 36; width: 78; text: "完成"; font.pixelSize: 14; kind: "quiet"
        onClicked: dialog.close()
    }
}
