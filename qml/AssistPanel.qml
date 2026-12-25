pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Item {
    id: panel
    readonly property var account: session.account
    readonly property bool available: account.online && account.deviceNumber.length === 9
    readonly property bool enabledHere: available && account.assistanceEnabled
    readonly property bool ready: enabledHere && account.verificationCode.length === 6
    readonly property int pad: width < 880 ? 24 : 30
    readonly property string partner: partnerId.text.replace(/[ -]/g, "")
    readonly property bool validId: /^[1-9][0-9]{8}$/.test(partner) && partner !== account.deviceNumber
    property bool revealed: false
    signal loginRequested()
    function formatId(number) {
        return number.slice(0, 3) + " " + number.slice(3, 6) + " " + number.slice(6)
    }
    function clearSecret() {
        code.clear()
        code.revealed = false
        revealed = false
    }
    function submit() {
        if (!validId || !available || !/^[0-9]{6}$/.test(code.text)) return
        const input = code.text
        clearSecret()
        account.assist(partner, input)
    }
    onVisibleChanged: if (!visible) clearSecret()
    onAvailableChanged: if (!available) { clearSecret(); partnerId.clear() }
    Connections {
        target: panel.account
        function onAssistanceChanged() { panel.revealed = false }
    }

    component LabelText: Text {
        textFormat: Text.PlainText
        font.pixelSize: 14
        color: "#5b6e8f"
    }
    component Task: Rectangle {
        property string icon
        property string title
        width: Math.round((panel.width - 22) / 2); height: Math.min(panel.height, 378)
        color: "white"; border.color: "#dce3ef"; radius: 16
        Row {
            x: panel.pad; y: panel.pad; spacing: 10
            Glyph { name: parent.parent.icon; ink: "#315df4"; width: 23; anchors.verticalCenter: parent.verticalCenter }
            LabelText { text: parent.parent.title; font.pixelSize: 19; font.weight: Font.DemiBold; color: "#162746" }
        }
    }
    component Digits: LabelText {
        color: "#192f58"; font.family: "Consolas"; font.weight: Font.DemiBold
        font.pixelSize: 26; font.letterSpacing: 1
    }
    Task {
        icon: "laptop"; title: "请人帮我"
        Column {
            x: panel.pad; y: panel.pad + 54; width: parent.width - x * 2; spacing: 14
            LabelText {
                visible: !panel.enabledHere
                width: parent.width; wrapMode: Text.Wrap; lineHeight: 1.4
                text: !panel.account.online ? "双方登录各自的账号后，即可开始协助。" :
                      !panel.available ? "请升级账号服务以使用设备 ID。" :
                      "开启接收后，把设备 ID 和临时验证码发给你信任的人。"
            }
            Column {
                width: parent.width; spacing: 4
                visible: panel.available
                LabelText { text: "本机 ID" }
                Digits { objectName: "deviceNumber"; text: panel.formatId(panel.account.deviceNumber) }
            }
            Column {
                visible: panel.enabledHere; spacing: 4
                Row {
                    spacing: 15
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
                    spacing: 8
                    Digits {
                        objectName: "assistCode"; width: 142
                        text: !panel.ready ? "— — —" : panel.revealed ? panel.account.verificationCode : "••••••"
                        font.letterSpacing: 4
                    }
                    RemoteButton {
                        objectName: "showAssistCode"; kind: "quiet"
                        symbol: panel.revealed ? "hide" : "eye"
                        Accessible.name: panel.revealed ? "隐藏临时验证码" : "显示临时验证码"
                        enabled: panel.ready
                        onClicked: panel.revealed = !panel.revealed
                    }
                    RemoteButton {
                        objectName: "refreshAssistCode"; kind: "quiet"; symbol: "refresh"
                        Accessible.name: "刷新临时验证码"; enabled: panel.ready
                        onClicked: panel.account.refreshCode()
                    }
                }
            }
            LabelText {
                visible: panel.enabledHere
                width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 13
                text: panel.account.coolingDown ? "多次验证失败，稍后自动换码。" : "验证码仅可用一次。收到请求后，请核对身份。"
            }
        }
        Row {
            anchors.bottom: parent.bottom; anchors.margins: panel.pad
            anchors.left: parent.left; anchors.right: parent.right; spacing: 9
            RemoteButton {
                objectName: "assistToggle"; visible: panel.account.online
                enabled: panel.available; height: 42; font.pixelSize: 15
                width: parent.width - (copy.visible ? copy.width + parent.spacing : 0)
                text: panel.enabledHere ? "停止接收" : "开启接收"
                kind: panel.enabledHere ? "cancel" : "outline"
                onClicked: panel.account.setAssistance(!panel.enabledHere)
            }
            RemoteButton {
                id: copy; objectName: "copyAssist"
                visible: !panel.account.online || panel.enabledHere
                enabled: !panel.account.online || panel.ready
                width: panel.account.online ? (parent.width - parent.spacing) / 2 : parent.width
                height: 42; font.pixelSize: 15; kind: "outline"
                symbol: panel.account.online ? "copy" : ""
                text: panel.account.online ? "复制并分享" : "前往登录"
                onClicked: panel.account.online ? panel.account.copyInvitation() : panel.loginRequested()
            }
        }
    }
    Task {
        anchors.right: parent.right
        icon: "partner"; title: "我帮别人"
        Column {
            x: panel.pad; y: panel.pad + 54; width: parent.width - x * 2; spacing: 9
            LabelText { text: "对方的设备 ID" }
            Entry {
                id: partnerId; objectName: "partnerId"
                Accessible.name: "对方的设备 ID"; placeholderText: "9 位设备 ID"
                enabled: panel.available; width: parent.width; height: 44
                maximumLength: 13; inputMethodHints: Qt.ImhDigitsOnly
                validator: RegularExpressionValidator { regularExpression: /[0-9 -]{0,13}/ }
                onAccepted: if (panel.validId) code.forceActiveFocus()
                onTextEdited: panel.clearSecret()
            }
            LabelText { text: "临时验证码" }
            Entry {
                id: code; objectName: "partnerCode"
                Accessible.name: "对方的临时验证码"
                enabled: panel.available; width: parent.width; height: 44
                placeholderText: "6 位验证码"; maximumLength: 6
                secret: true; secretLabel: "临时验证码"; symbol: "key"
                validator: RegularExpressionValidator { regularExpression: /[0-9]{0,6}/ }
                inputMethodHints: Qt.ImhDigitsOnly | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                onAccepted: panel.submit()
            }
            LabelText {
                width: parent.width; font.pixelSize: 13; color: "#b93143"; wrapMode: Text.Wrap
                text: panel.partner && panel.partner === panel.account.deviceNumber ?
                      "请输入其他设备的 ID。" : panel.account.error
            }
        }
        RemoteButton {
            objectName: "submitAssist"
            anchors.bottom: parent.bottom; anchors.margins: panel.pad
            anchors.left: parent.left; anchors.right: parent.right
            text: "发起协助"; height: 42; font.pixelSize: 15
            enabled: panel.available && panel.validId && code.text.length === 6
            onClicked: panel.submit()
        }
    }
}
