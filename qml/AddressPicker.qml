import QtQuick
import QtQuick.Controls.Basic

Rectangle {
    id: root
    readonly property string current: picker.currentText
    height: 52
    radius: 10
    color: "#faffffff"
    border.width: picker.visualFocus ? 2 : 1
    border.color: picker.visualFocus ? "#4d79f5" : "#c7d7f5"
    ComboBox {
        id: picker
        anchors.fill: parent
        anchors.rightMargin: 46
        model: session.addresses
        enabled: count > 0
        Accessible.name: "本机 IPv4 地址"
        font.family: "Consolas"
        font.pixelSize: 18
        background: Item {}
        leftPadding: 46
        rightPadding: 36
        contentItem: Text {
            text: picker.count === 0 ? "未找到可用地址" : picker.displayText
            font.family: picker.count ? "Consolas" : "Microsoft YaHei UI"
            font.pixelSize: picker.count ? 18 : 14
            color: "#1d2c49"
            verticalAlignment: Text.AlignVCenter
        }
        indicator: Glyph {
            visible: picker.count > 1
            x: picker.width - width - 11
            y: (picker.height - height) / 2
            name: "down"
            rotation: picker.popup.visible ? 180 : 0
        }
        Glyph {
            name: "monitor"
            anchors.left: parent.left
            anchors.leftMargin: 15
            anchors.verticalCenter: parent.verticalCenter
            ink: "#456cd1"
        }
        delegate: ItemDelegate {
            width: picker.width
            text: modelData
            font: picker.font
            highlighted: picker.highlightedIndex === index
        }
        popup: Popup {
            y: picker.height + 5
            width: picker.width
            implicitHeight: Math.min(contentItem.implicitHeight + 10, 180)
            padding: 5
            contentItem: ListView {
                clip: true
                implicitHeight: contentHeight
                model: picker.popup.visible ? picker.delegateModel : null
                currentIndex: picker.highlightedIndex
                ScrollIndicator.vertical: ScrollIndicator {}
            }
            background: Rectangle { radius: 9; border.color: "#d6deec" }
        }
        HoverHandler { cursorShape: Qt.PointingHandCursor }
    }
    Rectangle {
        anchors.verticalCenter: parent.verticalCenter
        anchors.right: parent.right
        anchors.rightMargin: 46
        height: 21; width: 1; color: "#d6deec"
    }
    RemoteButton {
        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        enabled: picker.count > 0
        kind: "quiet"
        symbol: "copy"
        Accessible.name: "复制本机地址"
        onClicked: session.copy(root.current)
    }
}
