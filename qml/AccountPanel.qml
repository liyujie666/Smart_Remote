pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Item {
    id: panel
    readonly property var account: session.account
    readonly property bool online: account.online
    readonly property int deviceCount: grid.count
    property alias listMode: grid.listMode
    property bool loginVisible: false
    property bool creating: false
    signal serverRequested()
    signal accountRequested()
    function openLogin() {
        loginVisible = true
        user.forceActiveFocus()
    }
    function showTrust() { trusted.open() }
    function showSelf() {
        const self = account.devices.find(row => row.id === account.id)
        if (self) details.show(self)
    }
    function closeOverlays() { trusted.close(); details.close() }
    function submit() {
        if (!visible || online || account.busy || !loginVisible) return
        account.login(account.server, account.pin, user.text.trim(), password.text, device.text.trim(), creating,
                      rememberLogin.checked)
        password.clear()
        password.revealed = false
    }
    Component.onCompleted: {
        user.text = account.user
        device.text = account.name || session.machine
    }
    Connections {
        target: panel.account
        function onLoginRequired() {
            panel.creating = false
            panel.loginVisible = true
            password.clear()
            password.forceActiveFocus()
        }
    }
    onOnlineChanged: {
        closeOverlays()
        creating = false
        if (!online && account.error) loginVisible = !account.canResume
        if (online) {
            loginVisible = false
            user.text = account.user
        }
        device.text = account.name || session.machine
    }
    onVisibleChanged: {
        if (!visible) {
            closeOverlays()
            password.clear()
            password.revealed = false
        }
    }

    component Label: Text {
        color: "#5e6c85"; font.pixelSize: 14; textFormat: Text.PlainText
    }
    component Heading: Label {
        color: "#172541"; font.pixelSize: 20; font.weight: Font.DemiBold
    }
    PopupLoader { id: trusted; sourceComponent: TrustedDevices {} }
    PopupLoader { id: details; sourceComponent: DeviceDetails {} }
    Column {
        anchors.centerIn: parent
        visible: !panel.online && !panel.loginVisible
        spacing: 20
        BusyIndicator {
            anchors.horizontalCenter: parent.horizontalCenter
            running: panel.account.busy
            visible: running
        }
        Glyph {
            visible: !panel.account.busy
            anchors.horizontalCenter: parent.horizontalCenter
            name: "monitor"; width: 48; weight: 1.35; ink: "#315df4"
        }
        Heading {
            anchors.horizontalCenter: parent.horizontalCenter
            text: panel.account.busy ? "正在自动登录…" : panel.account.canResume ? "账号连接已断开" : "登录后查看你的设备"
            font.pixelSize: 18
        }
        Label {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: !panel.account.busy && panel.account.canResume && !!panel.account.error
            width: 420; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter
            text: panel.account.error
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            visible: panel.account.canResume
            spacing: 12
            RemoteButton {
                objectName: "cancelAutoLogin"
                text: panel.account.busy ? "取消自动登录" : "清除本机登录"
                kind: "outline"; height: 40; font.pixelSize: 15
                onClicked: { panel.account.logout(); panel.openLogin() }
            }
            RemoteButton {
                objectName: "retryAutoLogin"; visible: !panel.account.busy
                text: "重新连接"; height: 40; font.pixelSize: 15
                onClicked: panel.account.autoLogin()
            }
        }
        RemoteButton {
            visible: !panel.account.canResume && !panel.account.busy
            anchors.horizontalCenter: parent.horizontalCenter
            objectName: "openAccount"
            text: "打开账户"; height: 40; width: 112; font.pixelSize: 15
            onClicked: panel.accountRequested()
        }
    }
    Rectangle {
        visible: !panel.online && panel.loginVisible
        anchors.centerIn: parent
        color: "white"; radius: 16; border.color: "#e1e6f0"
        width: 430; height: Math.min(430, panel.height)
        Item {
            anchors.fill: parent; anchors.margins: 26
            enabled: !panel.account.busy
            Heading { text: panel.creating ? "注册账号" : "登录账号" }
            RemoteButton {
                objectName: "accountToggle"
                anchors.right: parent.right
                text: panel.creating ? "去登录" : "注册新账号"; kind: "link"
                onClicked: {
                    panel.creating = !panel.creating
                    password.clear(); password.revealed = false; user.forceActiveFocus()
                }
            }
            Column {
                y: 42; width: parent.width; spacing: 6
                Label { text: "账号" }
                Entry {
                    id: user; objectName: "accountUser"; Accessible.name: "账号"
                    width: parent.width; height: 42; font.pixelSize: 15
                    maximumLength: 32; placeholderText: "3–32 位，支持字母、数字和 _ . -"
                    onAccepted: password.forceActiveFocus()
                }
                Label { text: "密码" }
                Entry {
                    id: password; objectName: "accountPassword"; Accessible.name: "密码"
                    width: parent.width; height: 42; font.pixelSize: 15
                    secret: true; secretLabel: "密码"; maximumLength: 128
                    placeholderText: "10–128 个字符"
                    inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    onAccepted: device.text.trim() ? panel.submit() : device.forceActiveFocus()
                }
                Label { text: "本机名称" }
                Entry {
                    id: device; objectName: "accountName"; Accessible.name: "本机名称"
                    width: parent.width; height: 42; font.pixelSize: 15; font.family: "Microsoft YaHei UI"
                    maximumLength: 48; placeholderText: "例如  实验室电脑"; symbol: "monitor"
                    onAccepted: panel.submit()
                }
                CheckBox {
                    id: rememberLogin; objectName: "rememberLogin"
                    text: "在这台电脑上自动登录（默认 7 天）"
                    checked: true; height: 28; padding: 0; spacing: 8
                    font.pixelSize: 14
                    indicator: Rectangle {
                        y: (parent.height - height) / 2
                        width: 18; height: 18; radius: 5
                        color: rememberLogin.checked ? "#305fee" : "white"
                        border.color: rememberLogin.visualFocus ? "#81aeff" : rememberLogin.checked ? "#305fee" : "#9aaacc"
                        Text { anchors.centerIn: parent; text: "✓"; color: "white"; font.pixelSize: 14 }
                    }
                    contentItem: Label {
                        leftPadding: rememberLogin.indicator.width + rememberLogin.spacing
                        text: rememberLogin.text; verticalAlignment: Text.AlignVCenter
                    }
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: "默认 7 天，期限由服务器决定。共用电脑请取消勾选。"
                }
                Label {
                    text: panel.account.error; width: parent.width; wrapMode: Text.Wrap
                    maximumLineCount: 2; elide: Text.ElideRight
                    color: "#bd3943"; font.pixelSize: 13
                }
            }
            Row {
                width: parent.width; anchors.bottom: parent.bottom; spacing: 12
                RemoteButton {
                    objectName: "serverShortcut"; kind: "quiet"; height: 40; width: 130
                    text: panel.account.server === panel.account.defaultServer &&
                          panel.account.pin === panel.account.defaultPin ? "内置服务器" : "自定义服务器"
                    onClicked: panel.serverRequested()
                }
                RemoteButton {
                    objectName: "accountSubmit"; height: 40; width: 236
                    text: panel.account.busy ? "登录中…" : panel.creating ? "注册并登录" : "登录"
                    onClicked: panel.submit()
                }
            }
        }
    }

    DevicePages {
        id: grid
        objectName: "accountList"
        visible: panel.online && count > 0
        anchors.fill: parent
        anchors.bottomMargin: errorLabel.visible ? errorLabel.height + 8 : 0
        devices: panel.account.devices.filter(row => row.id !== panel.account.id)
        images: panel.account.wallpapers.images
        onCallRequested: id => panel.account.call(id)
        onDetailsRequested: row => details.show(row)
    }
    Column {
        objectName: "noOtherDevices"
        visible: panel.online && !grid.count && !errorLabel.visible
        anchors.centerIn: parent
        spacing: 14
        Glyph {
            anchors.horizontalCenter: parent.horizontalCenter
            name: "monitor"; width: 48; weight: 1.35; ink: "#7588aa"
        }
        Heading {
            anchors.horizontalCenter: parent.horizontalCenter
            text: panel.account.devices.length ? "暂无其他设备" : "正在同步设备…"
            font.pixelSize: 18
        }
        Label {
            visible: panel.account.devices.length > 0
            text: "在另一台电脑上登录同一账号，即可在这里连接。"
        }
    }
    Label {
        id: errorLabel
        visible: panel.online && !!panel.account.error
        anchors.horizontalCenter: parent.horizontalCenter; anchors.bottom: parent.bottom
        width: parent.width; horizontalAlignment: Text.AlignHCenter
        text: panel.account.error; color: "#bd3943"
        elide: Text.ElideRight
    }
}
