import QtQuick
import QtQuick.Controls.Basic

TextField {
    id: root
    property string symbol: ""
    property bool secret: false
    property string secretLabel: "连接码"
    property bool revealed: false
    property bool copyable: false
    implicitHeight: 52
    leftPadding: symbol.length ? 46 : 15
    rightPadding: secret || copyable ? 44 : 15
    selectByMouse: true
    placeholderTextColor: "#8b98af"
    color: "#1d2c49"
    selectionColor: "#c6d9ff"
    selectedTextColor: "#142450"
    font.family: text.length ? "Consolas" : "Microsoft YaHei UI"
    font.pixelSize: text.length ? (text.length > 20 ? 16 : 18) : 15
    echoMode: secret && !revealed ? TextInput.Password : TextInput.Normal
    passwordCharacter: "•"
    background: Rectangle {
        radius: 10
        color: root.readOnly ? "#f6f8fc" : "white"
        border.width: root.activeFocus ? 2 : 1
        border.color: root.activeFocus ? "#4d79f5" : root.hovered ? "#99b1e0" : "#d6deec"
    }
    Glyph {
        visible: root.symbol.length > 0
        name: root.symbol
        anchors.left: parent.left
        anchors.leftMargin: 15
        anchors.verticalCenter: parent.verticalCenter
        ink: root.activeFocus ? "#305fee" : "#7284a1"
    }
    RemoteButton {
        visible: root.secret || root.copyable
        anchors.right: parent.right
        anchors.rightMargin: 6
        anchors.verticalCenter: parent.verticalCenter
        symbol: root.copyable ? "copy" : root.revealed ? "hide" : "eye"
        kind: "quiet"
        Accessible.name: root.copyable ? "复制" : (root.revealed ? "隐藏" : "显示") + root.secretLabel
        onClicked: {
            if (root.copyable) session.copy(root.text)
            else root.revealed = !root.revealed
        }
    }
}
