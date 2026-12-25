pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Item {
    id: panel
    readonly property var account: session.account
    readonly property bool available: account.online && account.deviceNumber.length === 9
    readonly property bool enabledHere: available && account.assistanceEnabled
    readonly property bool ready: enabledHere && account.verificationCode.length === 6
    readonly property bool compact: height < 452
    readonly property int pad: compact ? 24 : 32
    readonly property string partner: partnerId.text.replace(/[ -]/g, "")
    readonly property bool validId: /^[1-9][0-9]{8}$/.test(partner) && partner !== account.deviceNumber
    property bool revealed: false
    signal loginRequested()
    function formatId(number) {
        return number.slice(0, 3) + " " + number.slice(3, 6) + " " + number.slice(6)
    }
    function verify() {
        if (!validId || !available) return
        verification.open()
    }
    function submit() {
        if (!/^\d{6}$/.test(code.text)) return
        let input = code.text
        verification.close()
        account.assist(partner, input)
    }
    onVisibleChanged: {
        revealed = false
        if (!visible) verification.close()
    }
    onAvailableChanged: {
        if (!available) {
            verification.close()
            partnerId.clear()
        }
    }
    Connections {
        target: panel.account
        function onAssistanceChanged() { panel.revealed = false }
    }

    component LabelText: Text {
        textFormat: Text.PlainText
        font.pixelSize: 14
        color: "#5b6e8f"
    }
    component SectionTitle: LabelText {
        font.pixelSize: 22; font.weight: Font.DemiBold; color: "#162746"
    }
    component Digits: LabelText {
        color: "#192f58"
        font.family: "Consolas"
        font.weight: Font.DemiBold
        font.pixelSize: panel.width < 860 ? 32 : 38
        font.letterSpacing: 1
    }

    Rectangle {
        id: local
        anchors.top: parent.top
        anchors.bottom: remote.top
        anchors.bottomMargin: panel.compact ? 14 : 20
        width: parent.width
        radius: 20; border.color: "#d3e1fc"
        gradient: Gradient {
            GradientStop { position: 0; color: "#e6efff" }
            GradientStop { position: 1; color: "#f0f5ff" }
        }
        Item {
            anchors.fill: parent; anchors.margins: panel.pad
            Row {
                id: title
                spacing: 12
                Glyph { name: "monitor"; width: 25; ink: "#315fe7"; anchors.verticalCenter: parent.verticalCenter }
                SectionTitle { text: "本设备" }
                LabelText {
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, local.width - 517)
                    elide: Text.ElideMiddle
                    text: panel.account.name
                }
            }
            Row {
                anchors.right: parent.right
                anchors.verticalCenter: title.verticalCenter
                spacing: 10
                LabelText {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "允许他人远程协助"; color: "#344c74"
                }
                Switch {
                    id: toggle
                    objectName: "assistToggle"
                    Accessible.name: "允许他人远程协助"
                    checked: panel.enabledHere
                    enabled: panel.available
                    onClicked: panel.account.setAssistance(checked)
                    padding: 0; implicitWidth: 46; implicitHeight: 26
                    indicator: Rectangle {
                        width: 46; height: 26; radius: 13
                        color: toggle.checked ? "#305fee" : "#a8bad7"
                        Rectangle {
                            x: toggle.checked ? 23 : 3; y: 3; width: 20; height: 20; radius: 10; color: "white"
                            Behavior on x { NumberAnimation { duration: 110 } }
                        }
                    }
                }
            }
            Item {
                id: credentials
                width: parent.width
                anchors.top: title.bottom; anchors.bottom: actions.top
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: panel.compact ? 3 : 8
                    LabelText { text: "本设备 ID" }
                    Digits {
                        objectName: "deviceNumber"
                        text: panel.available ? panel.formatId(panel.account.deviceNumber) : "— — —"
                    }
                }
                Rectangle {
                    x: parent.width * 0.44; height: 56; width: 1; color: "#ccdaf2"
                    anchors.verticalCenter: parent.verticalCenter
                }
                Column {
                    x: parent.width * 0.51
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: panel.compact ? 3 : 8
                    Row {
                        spacing: 12
                        LabelText { text: "临时验证码" }
                        LabelText {
                            visible: panel.ready || panel.account.coolingDown
                            text: (panel.account.coolingDown ? "暂停 " : "有效期 ") +
                                  Math.floor(panel.account.codeRemaining / 60) + ":" +
                                  ("0" + panel.account.codeRemaining % 60).slice(-2)
                            color: panel.account.coolingDown ? "#a84f16" : "#285ae3"
                        }
                    }
                    Row {
                        spacing: 6
                        Digits {
                            objectName: "assistCode"
                            width: panel.width < 860 ? 146 : 173
                            text: !panel.ready ? "— — —" : panel.revealed ? panel.account.verificationCode : "••••••"
                            font.letterSpacing: 4
                        }
                        RemoteButton {
                            objectName: "showAssistCode"; kind: "quiet"
                            anchors.verticalCenter: parent.verticalCenter
                            symbol: panel.revealed ? "hide" : "eye"
                            Accessible.name: panel.revealed ? "隐藏临时验证码" : "显示临时验证码"
                            enabled: panel.ready
                            onClicked: panel.revealed = !panel.revealed
                        }
                        RemoteButton {
                            objectName: "refreshAssistCode"; kind: "quiet"; symbol: "refresh"
                            anchors.verticalCenter: parent.verticalCenter
                            Accessible.name: "刷新临时验证码"
                            enabled: panel.ready
                            onClicked: panel.account.refreshCode()
                        }
                    }
                }
            }
            Item {
                id: actions
                anchors.bottom: parent.bottom; width: parent.width; height: panel.compact ? 39 : 44
                LabelText {
                    width: parent.width - 180
                    anchors.verticalCenter: parent.verticalCenter
                    wrapMode: Text.Wrap
                    text: !panel.account.online ? "双方登录各自的账号后，即可通过设备 ID 发起协助。" :
                          !panel.available ? "当前服务器不支持设备 ID，请升级服务端至 v0.7.0。" :
                          panel.account.coolingDown ? "连续验证失败，暂停接收。倒计时结束后自动换码。" :
                          !panel.enabledHere ? "开启后才能接收协助请求。你仍可主动连接伙伴。" :
                          "只分享给可信任的人。验证码使用一次即失效，每次连接都需你确认。"
                }
                RemoteButton {
                    objectName: "copyAssist"
                    anchors.right: parent.right
                    width: 154; height: parent.height
                    kind: "outline"; font.pixelSize: 15
                    enabled: !panel.account.online || panel.ready
                    symbol: panel.account.online ? "copy" : "arrow"
                    text: panel.account.online ? "复制并分享" : "前往登录"
                    onClicked: panel.account.online ? panel.account.copyInvitation() : panel.loginRequested()
                }
            }
        }
    }
    Rectangle {
        id: remote
        anchors.bottom: parent.bottom
        width: parent.width; height: Math.round(panel.height * 0.395)
        color: "white"; border.color: "#dee5f0"; radius: 20
        Item {
            anchors.fill: parent; anchors.margins: panel.pad
            Row {
                spacing: 12
                Glyph { name: "partner"; ink: "#315fe7"; width: 25; anchors.verticalCenter: parent.verticalCenter }
                SectionTitle { text: "远控伙伴设备" }
            }
            Row {
                spacing: 14; width: parent.width
                anchors.bottom: hint.top; anchors.bottomMargin: panel.compact ? 7 : 12
                height: panel.compact ? 44 : 50
                Entry {
                    id: partnerId
                    objectName: "partnerId"
                    Accessible.name: "伙伴的设备 ID"
                    height: parent.height; width: parent.width - connectButton.width - parent.spacing
                    placeholderText: "请输入伙伴的 9 位设备 ID"
                    symbol: "monitor"; maximumLength: 13
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: RegularExpressionValidator { regularExpression: /[0-9 -]{0,13}/ }
                    onAccepted: panel.verify()
                }
                RemoteButton {
                    id: connectButton
                    objectName: "connectPartner"
                    enabled: panel.available && panel.validId
                    text: "连接"; symbol: "arrow"; trailing: true
                    height: parent.height; width: 154
                    onClicked: panel.verify()
                }
            }
            LabelText {
                id: hint
                anchors.bottom: parent.bottom
                width: parent.width
                font.pixelSize: 13; elide: Text.ElideRight
                color: panel.account.error || (panel.partner && panel.partner === panel.account.deviceNumber) ? "#b93143" : "#62779a"
                text: panel.partner && panel.partner === panel.account.deviceNumber ? "请输入其他设备的 ID。" :
                      panel.account.error || "点击连接后输入对方的临时验证码，等待对方授权。"
            }
        }
    }
    Popup {
        id: verification
        objectName: "verificationDialog"
        anchors.centerIn: parent
        modal: true; focus: true
        padding: 28; width: 422; height: 256
        background: Rectangle { color: "white"; radius: 20 }
        Overlay.modal: Rectangle { color: "#66101f3e" }
        onOpened: code.forceActiveFocus()
        onClosed: { code.clear(); code.revealed = false }
        Column {
            width: parent.width; spacing: 14
            SectionTitle { text: "输入临时验证码" }
            LabelText { text: "正在连接  " + panel.formatId(panel.partner) }
            Entry {
                id: code; objectName: "partnerCode"
                Accessible.name: "伙伴的临时验证码"
                width: parent.width; height: 48
                placeholderText: "请输入 6 位数字"; maximumLength: 6
                secret: true; secretLabel: "临时验证码"; symbol: "key"
                validator: RegularExpressionValidator { regularExpression: /[0-9]{0,6}/ }
                inputMethodHints: Qt.ImhDigitsOnly | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                onAccepted: panel.submit()
            }
        }
        Row {
            anchors.bottom: parent.bottom; anchors.right: parent.right; spacing: 10
            RemoteButton { text: "取消"; height: 42; kind: "quiet"; onClicked: verification.close() }
            RemoteButton {
                objectName: "submitAssist"; text: "发起协助"; height: 42
                enabled: code.text.length === 6
                onClicked: panel.submit()
            }
        }
    }
}
