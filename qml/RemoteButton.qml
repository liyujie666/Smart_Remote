import QtQuick
import QtQuick.Controls.Basic

Button {
    id: root
    property string symbol: ""
    property string kind: "primary"
    property bool trailing: false
    property int iconSize: 19
    property color ink: {
        switch (kind) {
        case "outline": case "link": return "#285ae3"
        case "light": return "#f4f6ff"
        case "quiet": return hovered ? "#295be5" : "#596a84"
        case "cancel": return "#ca3548"
        default: return "white"
        }
    }
    implicitWidth: row.implicitWidth + (text.length === 0 ? 14 : 28)
    implicitHeight: kind === "link" || kind === "quiet" ? 34 : 48
    font.family: "Microsoft YaHei UI"
    font.pixelSize: kind === "quiet" || kind === "link" ? 14 : 16
    font.weight: kind === "quiet" || kind === "link" ? Font.Normal : Font.DemiBold
    hoverEnabled: true
    opacity: enabled ? 1 : 0.46
    scale: down ? 0.99 : 1
    focusPolicy: Qt.StrongFocus
    background: Rectangle {
        radius: 10
        color: {
            switch (root.kind) {
            case "outline": return root.hovered ? "#f6faff" : "white"
            case "danger": return root.hovered ? "#be293e" : "#dd3e50"
            case "cancel": return root.hovered ? "#ffe3e7" : "#fff1f3"
            case "light": return root.hovered ? "#39445d" : "#2b354b"
            case "link": case "quiet": return root.hovered ? "#182d5cff" : "transparent"
            default: return root.hovered ? "#204bda" : "#305fee"
            }
        }
        border.width: root.visualFocus ? 2 : (root.kind === "outline" ? 1 : 0)
        border.color: root.visualFocus ? "#81aeff" : "#a1baff"
        Behavior on color { ColorAnimation { duration: 110 } }
    }
    contentItem: Item {
        Row {
            id: row
            anchors.centerIn: parent
            spacing: 8
            layoutDirection: root.trailing ? Qt.RightToLeft : Qt.LeftToRight
            Glyph {
                visible: root.symbol.length > 0
                name: root.symbol
                ink: root.ink
                width: root.iconSize
                anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                visible: root.text.length > 0
                text: root.text
                color: root.ink
                font: root.font
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }
    HoverHandler { cursorShape: Qt.PointingHandCursor }
}
