pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Rectangle {
    id: card
    required property var device
    required property var image
    required property bool listMode
    signal callRequested()
    signal detailsRequested()
    objectName: "deviceCard_" + device.id
    readonly property bool compact: listMode || width < 380 || height < 264
    DeviceInfo { id: details; device: card.device }
    readonly property string icon: details.icon
    readonly property string summary: (listMode ? [details.label, details.brand, details.model, details.system] :
                                       [details.label, details.system]).filter(value => !!value).join(" · ")
    radius: listMode ? 12 : 16
    color: "white"
    Rectangle {
        anchors.fill: parent; anchors.topMargin: 4; anchors.bottomMargin: -3
        z: -1; color: "#071a3454"; radius: card.radius
    }
    DeviceCover {
        id: photo; objectName: "wallpaper_" + card.device.id
        visible: !card.listMode
        width: parent.width; height: card.listMode ? 0 : Math.max(0, card.height - (card.compact ? 66 : 86))
        source: visible && Window.visibility !== Window.Hidden && Window.visibility !== Window.Minimized
                ? card.image : null
        opacity: card.device.online ? 1 : 0.55
        Glyph {
            visible: !photo.hasImage; anchors.centerIn: parent
            name: card.icon; width: card.compact ? 40 : 54; weight: 1.3; ink: "#7588aa"
        }
    }
    Rectangle {
        anchors.fill: parent; radius: card.radius; color: "transparent"
        border.color: "#1917355f"
    }
    Item {
        id: info
        anchors.top: photo.bottom; anchors.bottom: parent.bottom; width: parent.width
        Rectangle {
            id: iconTile
            visible: card.width >= 245
            x: card.compact ? 12 : 20; anchors.verticalCenter: parent.verticalCenter
            width: card.compact ? 34 : 42; height: width; radius: 10; color: "#f3f5f9"
            Glyph { anchors.centerIn: parent; name: card.icon; width: card.compact ? 20 : 23; ink: "#384863" }
        }
        Text {
            id: title
            x: iconTile.visible ? iconTile.x + iconTile.width + (card.compact ? 9 : 12) : 14
            y: (info.height - height) / 2 - (card.listMode ? (card.summary ? 9 : 0) : 11)
            width: (card.listMode ? status.x : connectButton.visible ? connectButton.x : more.x) - x - 8
            text: card.device.name; textFormat: Text.PlainText
            elide: Text.ElideMiddle; font.pixelSize: card.compact ? 15 : 17
            font.weight: Font.DemiBold; color: "#15233f"
            ToolTip.visible: hover.hovered && truncated
            ToolTip.text: text
            HoverHandler { id: hover }
        }
        Row {
            id: status
            x: card.listMode ? more.x - 220 : title.x
            y: (info.height - height) / 2 + (card.listMode ? 0 : 12)
            spacing: 6
            Rectangle {
                width: 7; height: 7; radius: 4
                color: card.device.busy ? "#e89116" : card.device.online ? "#0bb383" : "#9caac0"
                anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                font.pixelSize: 13; color: "#5e6c85"
                text: card.device.controllers > 0 ? card.device.controllers + " 台控制中" :
                      card.device.busy ? "忙碌" : !card.device.online ? "离线" :
                      card.device.canHost === false ? "在线 · 仅主控" : "在线"
            }
            Text {
                visible: !!card.device.pinned
                font.pixelSize: 13; color: "#305fee"; text: "·  置顶"
            }
        }
        Text {
            objectName: "deviceSummary_" + card.device.id
            x: card.listMode ? title.x : status.x + status.width + 8
            width: card.listMode ? title.width : Math.max(0, title.x + title.width - x)
            y: (info.height - height) / 2 + (card.listMode ? 10 : 12)
            text: card.summary; textFormat: Text.PlainText
            visible: width >= 30 && !!text
            elide: Text.ElideRight; font.pixelSize: 12; color: "#697b95"
            ToolTip.visible: summaryHover.hovered && truncated
            ToolTip.text: text
            HoverHandler { id: summaryHover }
        }
        RemoteButton {
            id: connectButton
            objectName: "accountCall_" + card.device.id
            visible: card.device.online && !card.device.busy && card.device.canHost !== false
            anchors.right: more.left; anchors.rightMargin: card.compact ? 4 : 6
            anchors.verticalCenter: parent.verticalCenter
            text: "连接"; width: card.compact ? 62 : 80; height: card.compact ? 34 : 38
            font.pixelSize: card.compact ? 14 : 15
            onClicked: card.callRequested()
        }
        RemoteButton {
            id: more
            objectName: "deviceDetails_" + card.device.id
            anchors.right: parent.right; anchors.rightMargin: card.compact ? 6 : 12
            anchors.verticalCenter: parent.verticalCenter
            width: 36; height: 36; kind: "quiet"
            Accessible.name: card.device.name + " 设备详情"
            ToolTip.visible: hovered; ToolTip.text: "设备详情"
            contentItem: Glyph { name: "more"; weight: 3.2; ink: more.ink }
            onClicked: card.detailsRequested()
        }
    }
}
