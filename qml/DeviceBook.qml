import QtQuick
import QtQuick.Controls.Basic

Popup {
    id: book
    objectName: "deviceBook"
    anchors.centerIn: parent
    width: 630
    height: 478
    modal: true
    focus: true
    padding: 28
    background: Rectangle { color: "white"; radius: 20 }
    Overlay.modal: Rectangle { color: "#66101f3e" }
    property string currentAddress
    property bool currentRelay
    property int editing: -1
    property int deleting: -1
    signal picked(string address, bool viaRelay)
    function edit(i) {
        editing = i
        deleting = -1
        const item = session.devices.entries[i]
        label.text = item ? item.label : ""
        address.text = item ? item.address : currentAddress
        mode.currentIndex = (item ? item.relay : currentRelay) ? 1 : 0
        feedback.text = ""
    }
    onAboutToShow: edit(-1)
    Text {
        text: "我的设备"
        font.pixelSize: 23
        font.weight: Font.DemiBold
        color: "#172541"
    }
    RemoteButton {
        objectName: "closeDeviceBook"
        anchors.right: parent.right
        text: "关闭"; kind: "quiet"
        onClicked: book.close()
    }
    Text {
        y: 45
        text: "只保存在本机。选择设备后仍需填写当次连接码。"
        font.pixelSize: 14
        color: "#5f718d"
    }
    Rectangle {
        y: 82; width: parent.width; height: 206
        color: "#f4f7fd"; radius: 12
        Text {
            anchors.centerIn: parent
            visible: list.count === 0
            text: "还没有设备，可在下方添加"
            color: "#73839c"
        }
        ListView {
            id: list
            clip: true
            anchors.fill: parent
            anchors.margins: 8
            model: session.devices.entries
            ScrollBar.vertical: ScrollBar {}
            delegate: Item {
                required property var modelData
                required property int index
                width: list.width; height: 62
                Column {
                    x: 10
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 4
                    Text {
                        width: 280; elide: Text.ElideRight
                        textFormat: Text.PlainText
                        text: modelData.label
                        font.pixelSize: 15; font.weight: Font.DemiBold; color: "#172541"
                    }
                    Text {
                        width: 280; elide: Text.ElideMiddle
                        textFormat: Text.PlainText
                        text: (modelData.relay ? "公网中继    " : "局域网    ") + modelData.address
                        font.pixelSize: 13; color: "#5f718d"
                    }
                }
                Row {
                    anchors.right: parent.right
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    RemoteButton {
                        text: "编辑"; kind: "quiet"
                        onClicked: book.edit(index)
                    }
                    RemoteButton {
                        text: book.deleting === index ? "确认删除" : "删除"
                        kind: "cancel"; font.pixelSize: 14; height: 34
                        onClicked: {
                            if (book.deleting !== index) { book.deleting = index; return }
                            const msg = session.devices.remove(index)
                            if (msg) feedback.text = msg
                            else book.edit(-1)
                        }
                    }
                    RemoteButton {
                        text: "选用"; kind: "link"
                        onClicked: {
                            book.picked(modelData.address, modelData.relay)
                            book.close()
                        }
                    }
                }
            }
        }
    }
    Row {
        y: 306; spacing: 8
        Entry {
            id: label
            width: 146; height: 42; maximumLength: 40
            placeholderText: "设备名称"
            font.family: "Microsoft YaHei UI"; font.pixelSize: 14
        }
        ChoiceBox {
            id: mode
            width: 132; height: 42
            model: ["局域网", "公网中继"]
        }
        Entry {
            id: address
            width: 280; height: 42; maximumLength: 259
            placeholderText: mode.currentIndex ? "中继域名或 IP:端口" : "对方的 IPv4 地址"
            font.pixelSize: 15
        }
    }
    Text {
        id: feedback
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 12
        color: "#bd3943"; font.pixelSize: 13
    }
    Row {
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        spacing: 12
        RemoteButton {
            visible: book.editing >= 0
            text: "取消编辑"; kind: "quiet"; height: 42
            onClicked: book.edit(-1)
        }
        RemoteButton {
            text: book.editing < 0 ? "添加设备" : "保存修改"
            height: 42; font.pixelSize: 15
            onClicked: {
                const msg = session.devices.save(book.editing, label.text, address.text, mode.currentIndex === 1)
                if (msg) feedback.text = msg
                else book.edit(-1)
            }
        }
    }
}
