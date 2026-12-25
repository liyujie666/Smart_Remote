import QtQuick
import QtQuick.Controls.Basic

ComboBox {
    id: box
    leftPadding: 14
    rightPadding: 32
    font.pixelSize: 14
    palette.highlight: "#305fee"
    background: Rectangle {
        color: box.hovered ? "#f5f8ff" : "#ffffff"
        border.color: box.activeFocus ? "#4d79f5" : "#c7d7f5"
        radius: 10
    }
    contentItem: Text {
        text: box.displayText
        elide: Text.ElideRight
        verticalAlignment: Text.AlignVCenter
        color: "#223653"
        font: box.font
    }
    indicator: Glyph {
        name: "down"
        width: 16
        ink: "#46619a"
        x: box.width - width - 12
        y: (box.height - height) / 2
        rotation: box.popup.visible ? 180 : 0
    }
}
