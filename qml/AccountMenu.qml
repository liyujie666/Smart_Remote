pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Popup {
    id: menu
    objectName: "accountMenu"
    readonly property var account: session.account
    signal addRequested()
    signal selfRequested()
    signal loginRequested()
    signal trustRequested()
    width: 292; height: content.implicitHeight + 20
    focus: true; modal: true; dim: false; padding: 10
    background: Rectangle { color: "white"; radius: 15; border.color: "#dce3ef" }

    component Action: Button {
        id: item
        required property string symbol
        width: menu.availableWidth; height: 44
        hoverEnabled: true
        background: Rectangle {
            radius: 8
            color: item.hovered || item.visualFocus ? "#edf3ff" : "transparent"
        }
        contentItem: Item {
            Glyph {
                name: item.symbol; width: 18
                x: 7; anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                x: 36; anchors.verticalCenter: parent.verticalCenter
                text: item.text; font.pixelSize: 14; color: "#344664"
            }
            Glyph {
                visible: item.symbol !== "logout"
                name: "right"; width: 15
                anchors.right: parent.right; anchors.rightMargin: 6; anchors.verticalCenter: parent.verticalCenter
            }
        }
        HoverHandler { cursorShape: Qt.PointingHandCursor }
    }
    Column {
        id: content
        width: parent.width; spacing: 3
        Item {
            width: parent.width; height: 68
            Rectangle {
                x: 10; anchors.verticalCenter: parent.verticalCenter
                width: 42; height: 42; radius: 21; color: "#ebf1ff"
                Glyph { anchors.centerIn: parent; name: "person"; ink: "#315df4"; width: 24 }
            }
            Column {
                x: 64; width: parent.width - x - 10; spacing: 4
                anchors.verticalCenter: parent.verticalCenter
                Text {
                    width: parent.width; textFormat: Text.PlainText; elide: Text.ElideMiddle
                    text: menu.account.online ? menu.account.user : "未登录"
                    font.pixelSize: 17; font.weight: Font.DemiBold; color: "#162746"
                    ToolTip.visible: userHover.hovered && truncated
                    ToolTip.text: text
                    HoverHandler { id: userHover }
                }
                Text {
                    visible: menu.account.online && !!menu.account.deviceNumber
                    text: "本机 ID   " + menu.account.deviceNumber.replace(/(\d{3})(\d{3})(\d{3})/, "$1 $2 $3")
                    color: "#5e6c85"; font.pixelSize: 13
                }
            }
        }
        Rectangle { width: parent.width; height: 1; color: "#e1e8f4" }
        Action {
            objectName: "accountLogin"
            text: "登录或注册"; symbol: "person"; visible: !menu.account.online
            onClicked: { menu.close(); menu.loginRequested() }
        }
        Action {
            objectName: "accountSelf"; text: "本机详情"; symbol: "monitor"; visible: menu.account.online
            enabled: menu.account.devices.some(row => row.id === menu.account.id)
            onClicked: { menu.close(); menu.selfRequested() }
        }
        Action {
            objectName: "accountAdd"; text: "添加设备"; symbol: "plus"; visible: menu.account.online
            onClicked: { menu.close(); menu.addRequested() }
        }
        Action {
            objectName: "trustedTab"; text: "受信任设备"; symbol: "shield"
            onClicked: { menu.close(); menu.trustRequested() }
        }
        Rectangle { width: parent.width; height: 1; color: "#e1e8f4"; visible: menu.account.online }
        Action {
            objectName: "accountLogout"; text: "退出登录"; symbol: "logout"; visible: menu.account.online
            onClicked: { menu.close(); menu.account.logout() }
        }
    }
}
