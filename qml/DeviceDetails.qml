pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Popup {
    id: dialog
    objectName: "deviceDialog"
    readonly property var account: session.account
    property string identity: ""
    property bool saving: false
    property bool removing: false
    property string error: ""
    readonly property var device: account.devices.find(row => row.id === identity) || null
    DeviceInfo { id: info; device: dialog.device }
    readonly property bool self: identity === account.id
    readonly property bool offline: !!device && !device.online
    readonly property bool editable: account.deviceCards && !!device && !device.busy && !saving
    function show(row) {
        identity = row.id
        field.text = row.name
        error = ""
        removing = false
        saving = false
        open()
    }
    function save() {
        if (!saveName.enabled) return
        saving = true
        error = ""
        account.renameDevice(identity, field.text)
    }
    onDeviceChanged: if (opened && !device) close()
    onOfflineChanged: removing = false
    Connections {
        target: dialog.account
        function onRenameFinished(id, reason) {
            if (!dialog.opened || dialog.identity !== id) return
            dialog.saving = false
            dialog.error = reason
            if (!reason) {
                dialog.close()
                session.inform("设备名称已更新")
            }
        }
    }
    anchors.centerIn: parent
    modal: true; focus: true; width: 448; height: body.implicitHeight + 40; padding: 20
    background: Rectangle { color: "white"; radius: 17 }
    Overlay.modal: Rectangle { color: "#4410203b" }
    component Note: Text {
        color: "#5e6c85"; font.pixelSize: 14; textFormat: Text.PlainText
    }
    component Detail: Item {
        required property string title
        required property string value
        width: parent.width; height: 20
        Note { id: label; text: parent.title }
        Note {
            anchors.left: label.right; anchors.leftMargin: 16; anchors.right: parent.right
            horizontalAlignment: Text.AlignRight; elide: Text.ElideRight
            text: parent.value; color: "#192a47"
            ToolTip.visible: detailHover.hovered && truncated
            ToolTip.text: text
            HoverHandler { id: detailHover }
        }
    }
    Column {
        id: body; width: parent.width; spacing: 8
        Note {
            text: dialog.self ? "设备详情  ·  本机" : "设备详情"
            font.pixelSize: 19; color: "#172541"; font.weight: Font.DemiBold
        }
        Detail {
            title: "设备状态"
            value: !dialog.device ? "" : dialog.device.busy ? "忙碌" : dialog.offline ? "离线" :
                   dialog.device.canHost === false ? "在线 · 仅支持发起远控" : "在线"
        }
        Detail { objectName: "deviceNumberDetail"; title: "设备 ID"; value: info.displayNumber || "未提供" }
        Detail { objectName: "deviceTypeDetail"; title: "设备类型"; value: info.label || "未提供" }
        Detail { title: "品牌"; value: info.brand || "未提供" }
        Detail { title: "型号"; value: info.model || "未提供" }
        Detail { objectName: "deviceSystemDetail"; title: "操作系统"; value: info.system || "未提供" }
        Detail { title: "认证身份尾号"; value: dialog.identity.slice(-12) }
        CheckBox {
            objectName: "pinDevice"
            visible: !dialog.self
            enabled: !!dialog.device && !dialog.saving
            text: "在相同状态的设备中置顶（仅本机）"
            font.pixelSize: 14; palette.highlight: "#305fee"
            checked: !!dialog.device && dialog.device.pinned
            onClicked: dialog.account.setDevicePinned(dialog.identity, checked)
        }
        Detail {
            visible: !!dialog.device && !!dialog.device.trusted
            title: "本机授予的权限"
            value: dialog.device && dialog.device.administrator ? "管理员控制" : "普通控制"
        }
        Column {
            width: parent.width; spacing: 8
            Note { text: "设备名称" }
            Entry {
                id: field; objectName: "deviceNameEditor"
                width: parent.width; height: 44; maximumLength: 48
                font.pixelSize: 15; font.family: "Microsoft YaHei UI"
                readOnly: !dialog.editable
                Accessible.name: "设备名称"
                onAccepted: dialog.save()
                onTextEdited: { dialog.error = ""; dialog.removing = false }
            }
            Note {
                width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 13
                text: dialog.error || (!dialog.account.deviceCards ? "同步壁纸和改名需要 v0.9.0 或更新的账号服务器。" :
                      dialog.device && dialog.device.busy ? "设备正忙，请空闲后再改名。" :
                      dialog.removing ? "移除设备会同时撤销它对本机的授权。" : "同账号设备将同步新名称。")
                color: dialog.error || dialog.removing ? "#c73546" : "#62728b"
            }
        }
        Item {
            width: parent.width; height: 38
            RemoteButton {
                objectName: "accountRemove_" + dialog.identity
                visible: !dialog.self && dialog.offline
                enabled: !dialog.saving
                text: dialog.removing ? "确认移除" : "移除设备"
                kind: "cancel"; height: 38; font.pixelSize: 14
                onClicked: {
                    if (dialog.removing) {
                        dialog.account.remove(dialog.identity)
                        dialog.close()
                    } else dialog.removing = true
                }
            }
            Row {
                spacing: 8; anchors.right: parent.right
                RemoteButton {
                    objectName: "closeDeviceDetails"; kind: "quiet"; height: 38
                    text: "关闭"; onClicked: dialog.close()
                }
                RemoteButton {
                    id: saveName; objectName: "saveDeviceName"
                    text: dialog.saving ? "保存中…" : "保存"
                    visible: dialog.account.deviceCards
                    enabled: dialog.editable && !!field.text.trim() && field.text.trim() !== dialog.device.name
                    height: 38; width: 84; font.pixelSize: 14
                    onClicked: dialog.save()
                }
            }
        }
    }
}
