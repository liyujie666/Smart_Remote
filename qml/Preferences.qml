pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Popup {
    id: dialog
    objectName: "preferences"
    property string section: "常规设置"
    property Updater updater: null
    property string consoleStatus: ""
    signal adminRequested()
    signal trustRequested()
    function show(title) { section = title; open() }
    onAboutToShow: {
        if (section === "常规设置") {
            startup.errorText = ""
            startup.checked = session.startWithWindows()
        }
    }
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
            width: parent.width; spacing: 4
            CheckBox {
                id: startup
                objectName: "startWithWindows"
                property string errorText: ""
                text: "开机自动启动"
                enabled: session.state === Session.Idle
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: {
                    errorText = session.setStartWithWindows(checked)
                    checked = session.startWithWindows()
                }
            }
            Hint {
                text: startup.errorText || "当前用户登录 Windows 后，以普通权限自动打开 Smart Remote。"
                color: startup.errorText ? "#ab3925" : "#526582"
            }
            CheckBox {
                objectName: "adminOnStart"
                text: "手动启动时申请管理员权限"
                checked: session.adminOnStart
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: session.adminOnStart = checked
            }
            Hint {
                text: "下次手动打开时在本机确认，取消后以普通权限运行。"
            }
            CheckBox {
                objectName: "clipboardEnabled"
                text: "单人控制时双向同步剪贴板（文本和图片）"
                checked: session.clipboardEnabled
                font.pixelSize: 15; palette.highlight: "#305fee"
                onToggled: session.clipboardEnabled = checked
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
                objectName: "sameAccountScope"
                text: "开启后，普通模式下同账号设备首次连接即可控制。管理员模式下，同账号 Android 主控设备首次连接也能直接操作高权限窗口。"
            }
            Hint {
                objectName: "mobileAdminWarning"
                color: "#934608"
                text: "平台由设备自行上报，请勿共享账号。关闭开关将结束当前自动授予的管理员控制，已单独信任的设备仍按原授权连接。验证码协助每次都需确认。"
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
            Hint {
                visible: dialog.consoleStatus.length > 0
                text: "控制台状态服务 · " + dialog.consoleStatus + "。此组件只核验锁屏状态，不提供远程解锁。"
            }
            Hint { text: "项目仓库  github.com/liyujie666/Smart_Remote" }
        }
        RemoteButton {
            objectName: "closePreferences"; anchors.right: parent.right
            text: "完成"; height: 40; width: 90; font.pixelSize: 15
            onClicked: dialog.close()
        }
    }
}
