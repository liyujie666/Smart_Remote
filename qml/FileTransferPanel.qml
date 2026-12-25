import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import SmartRemote 1.0

Item {
    id: panel
    anchors.fill: parent
    z: 20
    readonly property var transfer: session.transfer
    readonly property bool opened: dialog.opened
    function open() {
        if (transfer.active) dialog.open()
    }
    function close() {
        chooseFile.close()
        chooseFolder.close()
        dialog.close()
    }
    function openPicker(picker) {
        picker.revision = transfer.revision
        // Protect native dialogs before open(), even if it enters a modal loop.
        transfer.setPickerOpen(true)
        picker.open()
        if (!picker.visible) transfer.setPickerOpen(false)
    }
    function sizeLabel(n) {
        if (n >= 1073741824) return (n / 1073741824).toFixed(2) + " GiB"
        if (n >= 1048576) return (n / 1048576).toFixed(2) + " MiB"
        if (n >= 1024) return (n / 1024).toFixed(1) + " KiB"
        return n + " B"
    }
    Connections {
        target: panel.transfer
        function onDismissRequested() {
            if (!chooseFile.visible && !chooseFolder.visible) dialog.close()
        }
        function onIncoming() {
            if (panel.Window.window) panel.Window.window.alert(10000)
        }
        function onChanged() {
            if (!panel.transfer.active) {
                panel.close()
                return
            }
            // A picker can outlive the request that opened it, including when
            // the other endpoint cancels and immediately offers another file.
            if (chooseFile.visible && chooseFile.revision !== panel.transfer.revision)
                chooseFile.close()
            if (chooseFolder.visible && chooseFolder.revision !== panel.transfer.revision)
                chooseFolder.close()
        }
    }
    FileDialog {
        id: chooseFile
        property double revision: 0
        title: "选择要发送的文件"
        fileMode: FileDialog.OpenFile
        acceptLabel: "发送请求"
        onVisibleChanged: panel.transfer.setPickerOpen(visible)
        onAccepted: {
            if (dialog.visible && revision === panel.transfer.revision)
                panel.transfer.offer(selectedFile)
        }
    }
    FolderDialog {
        id: chooseFolder
        property double revision: 0
        title: "选择接收文件的保存位置"
        acceptLabel: "接收并保存"
        onVisibleChanged: panel.transfer.setPickerOpen(visible)
        onAccepted: {
            if (dialog.visible && revision === panel.transfer.revision)
                panel.transfer.accept(selectedFolder)
        }
    }
    Rectangle {
        visible: panel.transfer.pending && !dialog.visible
        anchors.horizontalCenter: parent.horizontalCenter
        y: 76
        height: 60
        width: Math.min(560, panel.width - 32)
        radius: 13
        color: "#203050"
        Text {
            anchors.left: parent.left
            anchors.leftMargin: 18
            anchors.right: bannerActions.left
            anchors.rightMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
            text: "收到文件请求    " + panel.transfer.name
            color: "white"
            font.pixelSize: 14
        }
        Row {
            id: bannerActions
            anchors.right: parent.right
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8
            RemoteButton {
                objectName: "declineFile"
                text: "拒绝"
                kind: "light"
                height: 36
                font.pixelSize: 14
                onClicked: panel.transfer.cancel()
            }
            RemoteButton {
                objectName: "reviewFile"
                text: "查看请求"
                height: 36
                font.pixelSize: 14
                onClicked: panel.open()
            }
        }
    }
    Popup {
        id: dialog
        objectName: "fileTransferDialog"
        anchors.centerIn: parent
        width: 514
        height: 348
        padding: 28
        focus: true
        modal: true
        closePolicy: Popup.CloseOnEscape
        onAboutToShow: panel.transfer.setPanelOpen(true)
        onClosed: panel.transfer.setPanelOpen(false)
        background: Rectangle { color: "white"; radius: 20 }
        Overlay.modal: Rectangle { color: "#66101f3e" }
        Text {
            text: panel.transfer.pending ? "接收文件" : "文件传输"
            color: "#172541"
            font.pixelSize: 23
            font.weight: Font.DemiBold
        }
        RemoteButton {
            objectName: "closeFileTransfer"
            anchors.right: parent.right
            kind: "quiet"
            text: panel.transfer.busy ? "收起" : "关闭"
            onClicked: dialog.close()
        }
        Rectangle {
            width: parent.width
            y: 52
            height: 106
            radius: 12
            color: "#eef4ff"
            Column {
                anchors.centerIn: parent
                width: parent.width - 36
                spacing: 10
                Text {
                    width: parent.width
                    elide: Text.ElideMiddle
                    textFormat: Text.PlainText
                    text: panel.transfer.name || "选择文件，向对方发送接收请求"
                    color: "#172541"
                    font.weight: Font.DemiBold
                    font.pixelSize: 16
                }
                Text {
                    width: parent.width
                    color: "#49628c"
                    font.pixelSize: 13
                    text: !panel.transfer.name ? "单个文件最大 2 GiB，每次仅传输一个文件。" :
                          (panel.transfer.busy && !panel.transfer.pending ?
                              panel.sizeLabel(panel.transfer.completed) + "  /  " : "") +
                          panel.sizeLabel(panel.transfer.total)
                }
                ProgressBar {
                    width: parent.width
                    visible: panel.transfer.busy && !panel.transfer.pending
                    value: panel.transfer.total > 0 ?
                           panel.transfer.completed / panel.transfer.total : 0
                }
            }
        }
        Text {
            y: 174
            width: parent.width
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: panel.transfer.status || "对方确认后才会传输文件。请仅接收可信文件。"
            color: "#344664"
            font.pixelSize: 14
        }
        Text {
            y: 207
            width: parent.width
            elide: Text.ElideMiddle
            textFormat: Text.PlainText
            text: panel.transfer.destination || (panel.transfer.pending ?
                  "请核实文件名和来源，已有同名文件时不会覆盖。" :
                  session.state === Session.Sharing && session.controlAllowed ?
                  "远程点击本窗口可收起面板。选择文件或文件夹时暂停远程控制。" :
                  "发送方选择文件，接收方确认后选择保存位置。")
            color: "#5f718d"
            font.pixelSize: 13
        }
        Row {
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            spacing: 12
            RemoteButton {
                objectName: "cancelFile"
                visible: panel.transfer.busy
                kind: "cancel"
                text: panel.transfer.pending ? "拒绝接收" : "取消传输"
                height: 42
                font.pixelSize: 15
                onClicked: panel.transfer.cancel()
            }
            RemoteButton {
                objectName: "acceptFile"
                visible: panel.transfer.pending
                text: "选择文件夹并接收"
                height: 42
                font.pixelSize: 15
                onClicked: panel.openPicker(chooseFolder)
            }
            RemoteButton {
                objectName: "offerFile"
                visible: !panel.transfer.busy
                text: "选择文件发送"
                height: 42
                font.pixelSize: 15
                onClicked: panel.openPicker(chooseFile)
            }
        }
    }
}
