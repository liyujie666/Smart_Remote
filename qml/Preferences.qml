pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Popup {
    id: dialog
    objectName: "preferences"
    property string section: "常规设置"
    property Updater updater: null
    signal adminRequested()
    signal trustRequested()
    function show(title) { section = title; open() }
    anchors.centerIn: parent
    width: 494; height: content.implicitHeight + 64
    modal: true; focus: true; padding: 32
    background: Rectangle { color: "white"; radius: 20 }
    Overlay.modal: Rectangle { color: "#66101f3e" }
    component Hint: Text {
        width: parent.width; wrapMode: Text.Wrap
        font.pixelSize: 14; color: "#526582"; lineHeight: 1.4
    }
    Column {
        id: content; width: parent.width; spacing: 18
        Row {
            spacing: 12
            Image { source: "mark.svg"; width: 34; height: width }
            Text {
                text: dialog.section; font.pixelSize: 22; font.weight: Font.DemiBold
                color: "#172541"; anchors.verticalCenter: parent.verticalCenter
            }
            Text {
                objectName: "adminBadge"
                visible: session.elevated && dialog.section === "常规设置"
                text: "管理员模式"; font.pixelSize: 14; color: "#965615"
                anchors.verticalCenter: parent.verticalCenter
            }
        }
        Column {
            visible: dialog.section === "常规设置"
            width: parent.width; spacing: 14
            CheckBox {
                objectName: "adminOnStart"
                text: "启动时申请管理员权限"
                checked: session.adminOnStart
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: session.adminOnStart = checked
            }
            Hint {
                text: "下次启动时生效。Windows 权限请求需在本机确认，取消后以普通模式运行。"
            }
            CheckBox {
                objectName: "showStreamStats"
                text: "全屏时显示性能信息"
                checked: session.showStreamStats
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: session.showStreamStats = checked
            }
            CheckBox {
                visible: !!dialog.updater
                text: "自动检查客户端更新"
                checked: !!dialog.updater && dialog.updater.automatic
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: dialog.updater.automatic = checked
            }
            CheckBox {
                objectName: "allowPeerUpdates"
                visible: !!dialog.updater && dialog.updater.installed
                text: "允许已获控制权限的对方发起官方更新并重连"
                checked: !!dialog.updater && dialog.updater.allowPeerUpdates
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: dialog.updater.allowPeerUpdates = checked
            }
            RemoteButton {
                objectName: "adminButton"
                visible: !session.elevated
                kind: "outline"; text: "立即以管理员身份重启"; height: 42; font.pixelSize: 14
                onClicked: { dialog.close(); dialog.adminRequested() }
            }
        }
        Column {
            visible: dialog.section === "安全设置"
            width: parent.width; spacing: 15
            CheckBox {
                objectName: "allowSameAccountControl"
                text: "允许同账号设备免确认控制本机"
                checked: session.account.allowSameAccountControl
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: session.account.allowSameAccountControl = checked
            }
            Hint {
                text: "仅限普通模式。开启后，新登录同一账号的设备首次连接也能直接操作本机。关闭后，仅单独信任的设备可免确认。"
            }
            Hint {
                color: session.elevated ? "#934608" : "#526582"
                text: (session.elevated ? "本机正在以管理员身份运行。" : "") +
                      "管理员控制需单独授权。通过设备 ID 发起的协助每次都要确认。"
            }
            RemoteButton {
                objectName: "manageTrust"; kind: "outline"; height: 42; font.pixelSize: 14
                text: "管理单独授权  ·  " + session.account.trustedDevices.length
                onClicked: { dialog.close(); dialog.trustRequested() }
            }
        }
        Column {
            visible: dialog.section === "关于 Smart Remote"
            width: parent.width; spacing: 15
            Hint { text: "Smart Remote   v" + Qt.application.version + "   ·   Windows x64" }
            Hint { text: "主屏幕共享、键鼠控制、系统声音和文件传输。连接方式和实时性能可在会话中查看。" }
            Hint { text: "项目仓库  github.com/liyujie666/Smart_Remote" }
        }
        RemoteButton {
            objectName: "closePreferences"; anchors.right: parent.right
            text: "完成"; height: 40; width: 90; font.pixelSize: 15
            onClicked: dialog.close()
        }
    }
}
