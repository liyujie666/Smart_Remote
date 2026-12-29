import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

ApplicationWindow {
    id: root
    visible: true
    width: 1060
    height: 580
    minimumWidth: viewing ? 740 : 858
    minimumHeight: viewing ? 430 : 540
    title: viewing ? (session.remoteLocked ? "共享已暂停  ·  " : "") + session.peer + "  ·  " + session.routeLabel + "  ·  Smart Remote" :
           session.state === Session.Sharing && session.desktopLocked ? "已暂停共享  ·  Smart Remote" :
           session.state === Session.Sharing ? (session.controlAllowed ? session.controllerCount + " 台设备远程控制中" : "屏幕共享中") +
               (session.audioAllowed ? " · 声音共享中" : "") + "  ·  Smart Remote" :
           "Smart Remote  ·  远程协助"
    color: "#f5f7fc"
    font.family: "Microsoft YaHei UI"
    font.pixelSize: 14
    property bool hotkeyActive: false
    property bool trayAvailable: false
    property bool quitting: false
    property int trayVisibility: Window.Windowed
    onTrayAvailableChanged: if (!trayAvailable && !visible && !quitting) showFromTray()
    function showFromTray() {
        if (!visible) {
            if (trayVisibility === Window.Maximized) showMaximized()
            else if (trayVisibility === Window.FullScreen && viewing) showFullScreen()
            else showNormal()
        } else if (visibility === Window.Minimized) showNormal()
        raise()
        requestActivate()
    }
    function hideToTray() {
        if (!trayAvailable || !visible || session.transfer.pickerOpen()) return
        session.cancelExit()
        trayVisibility = visibility
        if (viewing) desktop.resetInput()
        hide()
    }
    property Updater updater: null
    property string captureBackend: ""
    property string consoleStatus: ""
    property bool paused: false
    onPausedChanged: if (session.state === Session.Viewing) session.setClipboardPaused(paused)
    function showUpdates() { updatePanel.open() }
    property bool wasMaximized: false
    readonly property bool viewing: session.state === Session.Viewing || session.peerUpdate.reconnecting
    readonly property bool full: visibility === Window.FullScreen
    readonly property size screenPixels: viewing && root.screen ? desktop.physicalScreenSize(root.screen.name, Qt.size(
        Math.round(desktop.Screen.width * desktop.Screen.devicePixelRatio),
        Math.round(desktop.Screen.height * desktop.Screen.devicePixelRatio))) : Qt.size(0, 0)
    readonly property size displayRequest: viewing && session.canSwitchDisplay && session.followDisplay ?
                                           screenPixels : Qt.size(0, 0)
    onDisplayRequestChanged: Qt.callLater(syncDisplay)
    function syncDisplay() {
        if (viewing && session.canSwitchDisplay) session.requestDesktopMode(displayRequest)
    }
    readonly property string frameLabel: desktop.frameSize.width > 0 ?
        desktop.frameSize.width + " × " + desktop.frameSize.height : "等待画面"
    readonly property string fpsLabel: session.fps + " fps"
    readonly property string latencyLabel: session.latency >= 0 ? session.latency + " ms" : "— ms"
    readonly property string rateLabel: fpsLabel + "    " + latencyLabel
    readonly property string bitrateLabel: (session.throughput / 1000).toFixed(1) + " Mbps"
    onFullChanged: if (!full) controls.close()
    function leaveFullScreen() {
        if (wasMaximized) showMaximized()
        else showNormal()
    }
    function focusDesktop() {
        if (root.viewing && !session.peerUpdate.busy && !controls.visible && !displayMenu.visible && !session.transfer.inputBlocked)
            desktop.forceActiveFocus()
    }
    function requestAppExit() {
        if (quitting) return true
        if (!session.requestExit()) {
            root.showFromTray()
            root.alert(15000)
            return false
        }
        quitting = true
        session.stop()
        hide()
        Qt.quit()
        return true
    }
    onClosing: function(close) {
        if (root.quitting) return
        // A window close keeps the session alive. If the shell could not
        // register an icon, never leave the user with an unreachable client.
        if (root.trayAvailable) {
            close.accepted = false
            root.hideToTray()
        } else {
            close.accepted = root.requestAppExit()
        }
    }
    Connections {
        target: session
        function onControllerAttention() {
            if (!session.desktopLocked) {
                root.showFromTray()
                root.alert(session.pendingController ? 30000 : 5000)
            }
        }
        function onStateChanged() {
            help.close()
            if (session.state !== Session.Idle) updatePanel.close()
            controls.close()
            displayMenu.close()
            if (session.state === Session.Authorizing ||
                (session.state === Session.Sharing && (session.autoGranted || session.trustedPeer))) {
                root.showFromTray()
                root.alert(session.state === Session.Authorizing ? 30000 : 5000)
            }
            if (session.state === Session.Viewing) {
                if (!root.visible) root.showFromTray()
                if (!session.peerUpdate.reconnecting) root.paused = false
                if (session.followDisplay && !session.canSwitchDisplay)
                    session.inform(session.controlAllowed ? "切换系统分辨率需要被控端升级至 v0.6.2。" :
                                   "仅查看时保留被控端的系统分辨率。")
                Qt.callLater(root.focusDesktop)
            } else if (root.full && !root.viewing) {
                root.leaveFullScreen()
            }
        }
        function onRemoteLockChanged() {
            if (session.remoteLocked) {
                files.close()
                controls.close()
                displayMenu.close()
            } else if (root.viewing) {
                Qt.callLater(root.focusDesktop)
            }
        }
        function onNoticeChanged() {
            if (session.notice.length) toastTimer.restart()
        }
    }
    Home {
        id: homePage
        anchors.fill: parent
        visible: !root.viewing
        hotkeyActive: root.hotkeyActive
        captureBackend: root.captureBackend
        consoleStatus: root.consoleStatus
        updater: root.updater
        trayAvailable: root.trayAvailable
        onTrayRequested: root.hideToTray()
        onUpdateRequested: updatePanel.open()
        onHelpRequested: help.open()
        onFilesRequested: files.open()
    }
    PopupLoader {
        id: updatePanel
        sourceComponent: UpdatePanel { updater: root.updater }
    }
    Rectangle {
        anchors.fill: parent
        color: "#101421"
        visible: root.viewing
        Rectangle {
            id: viewerBar
            objectName: "viewerBar"
            visible: !root.full
            width: parent.width
            height: root.full ? 0 : 58
            color: "#182033"
            Row {
                id: peerStats
                anchors.left: parent.left
                anchors.leftMargin: 20
                width: Math.max(0, viewerBar.width - viewerActions.width - 46)
                anchors.verticalCenter: parent.verticalCenter
                spacing: 12
                Rectangle {
                    width: 8; height: 8; radius: 4; color: "#35dbb2"
                    anchors.verticalCenter: parent.verticalCenter
                }
                Text {
                    text: session.peer
                    textFormat: Text.PlainText
                    width: Math.min(implicitWidth, Math.max(0, peerStats.width - summary.implicitWidth - 32))
                    elide: Text.ElideMiddle
                    color: "white"
                    font.family: session.accountSession ? "Microsoft YaHei UI" : "Consolas"
                    font.pixelSize: 17
                    anchors.verticalCenter: parent.verticalCenter
                }
                Text {
                    id: summary
                    width: Math.min(implicitWidth, Math.max(0, peerStats.width - 32))
                    elide: Text.ElideRight
                    color: "#afbed8"
                    font.family: "Segoe UI"
                    font.pixelSize: 13
                    anchors.verticalCenter: parent.verticalCenter
                    text: (session.account.peerControllers > 1 ? session.account.peerControllers + " 台控制中    " : "") +
                          (session.accountSession ? session.routeLabel + "    " : "") +
                          (peerStats.width > 600 ? root.frameLabel + "    " : "") + root.rateLabel +
                          (peerStats.width > 600 ? "    " + session.backend + "    " + root.bitrateLabel : "")
                }
            }
            Row {
                id: viewerActions
                parent: root.full ? controls.contentItem : viewerBar
                spacing: 8
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                anchors.rightMargin: root.full ? 0 : 14
                RemoteButton {
                    objectName: "viewerResolution"
                    enabled: !session.remoteLocked
                    text: "分辨率"
                    kind: "light"; height: 36; font.pixelSize: 14
                    onClicked: {
                        controls.close()
                        displayMenu.open()
                    }
                }
                RemoteButton {
                    objectName: "viewerFiles"
                    enabled: !session.remoteLocked && session.account.peerControllers < 2
                    text: session.transfer.pending ? "收文件" : session.transfer.busy ? "传输中" : "文件"
                    kind: "light"; height: 36; font.pixelSize: 14
                    onClicked: {
                        controls.close()
                        files.open()
                    }
                }
                RemoteButton {
                    objectName: "mute"
                    enabled: !session.remoteLocked
                    visible: session.audioAllowed
                    text: session.muted ? "打开声音" : "静音"
                    kind: "light"; height: 36; font.pixelSize: 14
                    onClicked: {
                        session.muted = !session.muted
                        controls.close()
                        root.focusDesktop()
                    }
                }
                RemoteButton {
                    objectName: "pauseControl"
                    text: session.remoteLocked ? "已暂停" :
                          !session.controlAllowed ? "仅查看" : root.paused ? "恢复控制" : "暂停控制"
                    symbol: !session.controlAllowed || root.paused ? "eye" : "pointer"
                    kind: "light"
                    height: 36
                    font.pixelSize: 14
                    enabled: session.controlAllowed && !session.remoteLocked
                    onClicked: {
                        root.paused = !root.paused
                        controls.close()
                        root.focusDesktop()
                    }
                }
                RemoteButton {
                    objectName: "toggleFullscreen"
                    Accessible.name: root.full ? "退出全屏" : "全屏"
                    ToolTip.visible: hovered
                    ToolTip.text: "全屏时快捷键发往被控端，按 Ctrl + Alt + Home 退出全屏"
                    text: root.full ? "退出全屏" : ""
                    width: root.full ? implicitWidth : 38
                    height: 36
                    font.pixelSize: 14
                    kind: "light"
                    symbol: root.full ? "shrink" : "expand"
                    onClicked: {
                        controls.close()
                        if (root.full) root.leaveFullScreen()
                        else {
                            root.wasMaximized = root.visibility === Window.Maximized
                            root.showFullScreen()
                        }
                        Qt.callLater(root.focusDesktop)
                    }
                }
                RemoteButton {
                    objectName: "disconnect"
                    text: "断开"
                    kind: "danger"
                    height: 36
                    font.pixelSize: 14
                    onClicked: session.stop()
                }
            }
        }
        DesktopView {
            onLeaveFullScreenRequested: root.leaveFullScreen()
            onShortcutCaptureFailed: session.inform("未能接管全屏快捷键，系统快捷键仍可能在本机生效。")
            id: desktop
            objectName: "desktopView"
            anchors.top: viewerBar.bottom
            anchors.bottom: parent.bottom
            width: parent.width
            interactive: root.viewing && session.controlAllowed && !session.remoteLocked && !root.paused && !session.peerUpdate.busy
                         && !session.transfer.inputBlocked && !controls.visible && !displayMenu.visible
            Text {
                visible: desktop.frameSize.width < 1 && !session.peerUpdate.busy
                anchors.centerIn: parent
                text: session.remoteLocked ? "等待电脑恢复共享" : "正在等待第一帧画面…"
                color: "#c6d6ed"
                font.pixelSize: 16
            }
        }
        Rectangle {
            objectName: "streamStats"
            visible: root.viewing && root.full && session.showStreamStats && !session.peerUpdate.busy
            enabled: false
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: 16
            anchors.bottomMargin: Math.max(84, Math.round(parent.height * 0.09))
            width: Math.max(100, stats.implicitWidth + 24)
            height: stats.implicitHeight + 16
            radius: 8
            color: "#88091426"
            border.width: 0
            Text {
                id: stats
                objectName: "streamStatsText"
                anchors.centerIn: parent
                horizontalAlignment: Text.AlignHCenter
                lineHeight: 1.16
                color: "white"
                font.family: "Segoe UI"
                font.pixelSize: 13
                text: (session.account.peerControllers > 1 ? session.account.peerControllers + " 台控制中\n" : "") +
                      (session.accountSession ? session.routeLabel + "\n" : "") +
                      [root.frameLabel, root.fpsLabel, root.latencyLabel, root.bitrateLabel].join("\n")
            }
        }
        Button {
            id: handle
            objectName: "controlHandle"
            visible: root.full
            width: 44
            height: 44
            x: (parent.width - width) / 2
            y: 14
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            Accessible.name: "远程控制菜单"
            onClicked: controls.open()
            background: Rectangle {
                radius: width / 2
                color: handle.hovered || controls.visible ? "#dc12203a" : "#96091426"
                border.color: "#50ffffff"
            }
            contentItem: Item {
                Glyph {
                    anchors.centerIn: parent
                    name: "menu"
                    width: 23
                    ink: "white"
                }
            }
            Rectangle {
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: 2
                width: 10; height: 10; radius: 5
                color: root.paused ? "#ffbf58" : session.controlAllowed ? "#35dbb2" : "#94beff"
                border.color: "#16223b"
            }
            DragHandler {
                id: drag
                xAxis.minimum: 6
                xAxis.maximum: desktop.width - handle.width - 6
                yAxis.minimum: 6
                yAxis.maximum: desktop.height - handle.height - 6
                cursorShape: Qt.ClosedHandCursor
            }
            HoverHandler { cursorShape: Qt.OpenHandCursor }
            Connections {
                target: desktop
                function onWidthChanged() {
                    if (handle.visible) handle.x = (desktop.width - handle.width) / 2
                }
                function onHeightChanged() {
                    if (handle.visible) handle.y = 14
                }
            }
        }
        Popup {
            id: controls
            objectName: "fullscreenMenu"
            x: Math.max(8, Math.min(parent.width - width - 8, handle.x + (handle.width - width) / 2))
            y: handle.y + handle.height + height + 16 <= parent.height ?
                handle.y + handle.height + 8 : handle.y - height - 8
            width: viewerActions.implicitWidth + 20
            height: 56
            padding: 10
            modal: true
            dim: false
            focus: true
            closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
            onClosed: Qt.callLater(root.focusDesktop)
            background: Rectangle {
                color: "#d910192c"
                radius: 15
                border.color: "#40ffffff"
            }
        }
    }
    Popup {
        id: displayMenu
        objectName: "displayMenu"
        anchors.centerIn: parent
        width: 408
        height: displayOptions.implicitHeight + 44
        padding: 22
        modal: true
        focus: true
        onClosed: Qt.callLater(root.focusDesktop)
        background: Rectangle { color: "#ffffff"; radius: 16 }
        Overlay.modal: Rectangle { color: "#66101f3e" }
        Column {
            id: displayOptions
            width: parent.width
            spacing: 8
            Row {
                width: parent.width
                Text {
                    text: "显示分辨率"
                    width: parent.width - dismiss.width
                    anchors.verticalCenter: parent.verticalCenter
                    font.pixelSize: 20; font.weight: Font.DemiBold; color: "#172541"
                }
                RemoteButton {
                    id: dismiss
                    text: "关闭"; kind: "quiet"; height: 32
                    onClicked: displayMenu.close()
                }
            }
            Text {
                text: (session.desktopPixels.width > 0 ? "被控端系统  " + session.desktopPixels.width +
                       " × " + session.desktopPixels.height + "     " : "") + "视频  " + root.frameLabel
                font.pixelSize: 14; color: "#536886"
            }
            component DisplayOption: Button {
                id: option
                required property bool local
                required property string detail
                readonly property bool selected: (session.canSwitchDisplay && session.followDisplay) === local
                enabled: !local || session.canSwitchDisplay
                opacity: enabled ? 1 : 0.55
                width: displayOptions.width
                height: 70
                padding: 14
                hoverEnabled: true
                Accessible.name: text + "，" + detail
                Accessible.checked: selected
                onClicked: {
                    session.followDisplay = local
                    displayMenu.close()
                }
                background: Rectangle {
                    radius: 10
                    color: option.selected ? "#edf3ff" : option.hovered ? "#f7f9ff" : "#ffffff"
                    border.color: option.selected || option.visualFocus ? "#305fee" : "#d7dff0"
                }
                contentItem: Column {
                    spacing: 4
                    Text {
                        text: option.text
                        color: option.selected ? "#2457d8" : "#243954"
                        font.pixelSize: 15; font.weight: Font.DemiBold
                    }
                    Text { text: option.detail; color: "#536886"; font.pixelSize: 13 }
                }
            }
            DisplayOption {
                objectName: "followLocal"
                local: true
                text: "跟随当前显示屏   " + root.screenPixels.width + " × " + root.screenPixels.height
                detail: "临时调整对方主屏的系统分辨率，换屏时自动更新。"
            }
            DisplayOption {
                objectName: "followHost"
                local: false
                text: "跟随被控端"
                detail: "恢复并保留对方原来的系统分辨率。"
            }
            CheckBox {
                objectName: "liveClipboard"
                visible: session.controlAllowed
                text: "双向同步剪贴板" + (session.clipboardActive ? "  ·  已连接" : "  ·  未同步")
                checked: session.clipboardEnabled
                font.pixelSize: 14; palette.highlight: "#305fee"
                onToggled: session.clipboardEnabled = checked
            }
            CheckBox {
                objectName: "liveStreamStats"
                text: "全屏时显示性能信息"
                checked: session.showStreamStats
                font.pixelSize: 14; palette.highlight: "#305fee"
                onToggled: session.showStreamStats = checked
            }
            Text {
                width: parent.width
                wrapMode: Text.Wrap
                text: session.account.peerControllers > 1 ? "多人控制时暂停剪贴板、文件传输和分辨率切换。松开按键并短暂停顿即可交接键鼠。" :
                      !session.controlAllowed ? "仅查看时不能修改对方的系统分辨率。" :
                      !session.canSwitchDisplay ? "请将被控端升级至 v0.6.2 或更高版本。" :
                      "断开后自动恢复原分辨率。仅使用对方支持的显示模式。\n视频画质仍受共享上限和网络限制，画面始终等比显示。"
                color: "#536886"; font.pixelSize: 13
            }
        }
    }
    Loader {
        id: files
        anchors.fill: parent
        z: 20
        active: session.transfer.active
        function open() { if (item) item.open() }
        function close() { if (item) item.close() }
        sourceComponent: FileTransferPanel {
            onOpenedChanged: if (!opened) Qt.callLater(root.focusDesktop)
        }
    }
    PeerUpdatePanel {
        viewing: root.viewing
        onRestoreFocus: Qt.callLater(root.focusDesktop)
        onUpdatingChanged: {
            if (updating) {
                displayMenu.close()
                controls.close()
                if (!root.viewing) root.showFromTray()
            } else Qt.callLater(root.focusDesktop)
        }
    }
    ExitConfirmation {
        trayAvailable: root.trayAvailable
        onHideRequested: root.hideToTray()
        onExitConfirmed: root.requestAppExit()
    }
    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16
        width: Math.min(parent.width - 32, toastText.implicitWidth + 40)
        height: Math.max(44, toastText.implicitHeight + 20)
        radius: 12
        color: "#f2202c46"
        opacity: session.notice.length ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 125 } }
        Text {
            id: toastText
            anchors.centerIn: parent
            width: parent.width - 40
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            text: session.notice
            textFormat: Text.PlainText
            color: "white"
            font.pixelSize: 14
        }
        Timer { id: toastTimer; interval: 4200; onTriggered: session.clearNotice() }
    }

    Popup {
        id: help; objectName: "help"
        x: root.width - width - 86; y: root.height < 610 ? 52 : 68
        width: 356; height: questions.implicitHeight + 30
        modal: true; dim: false; focus: true; padding: 15
        background: Rectangle { color: "white"; radius: 15; border.color: "#dce3ef" }
        property int selected: 0
        onOpened: selected = 0
        Column {
            id: questions
            width: parent.width; spacing: 3
            Text {
                text: "使用帮助"; font.pixelSize: 17; font.weight: Font.DemiBold
                color: "#172541"; leftPadding: 8; bottomPadding: 9
            }
            Rectangle { width: parent.width; height: 1; color: "#e1e8f4" }
            Repeater {
                model: !help.visible ? [] : session.state === Session.Idle && homePage.advanced ? [
                    ["怎么在局域网连接？", "共享方选择「局域网直连」，点「开启共享」。另一台电脑输入共享方的地址和连接码。"],
                    ["怎么用自建中继？", "共享方选择「公网中继」，填写中继地址和接入密钥。只把中继地址和连接码发给对方。"],
                    ["怎么更换账号服务器？", "先退出登录，在「自定义服务器」中填写地址和管理员提供的证书指纹。"]
                ] : session.state === Session.Idle ? [
                    ["怎么连接自己的电脑？", "登录同一账号，点设备卡片上的「连接」。开启同账号免确认后，普通模式可直接控制。管理员模式下，Android 主控设备首次连接也可直接控制。"],
                    ["怎么请别人帮忙？", "双方登录后，在「远程协助」点「开启接收」。只把 ID 和验证码发给信任的人，核对后再允许。"],
                    ["怎么帮别人？", "在「远程协助」输入对方的设备 ID 和验证码，点「发起协助」，等对方确认。"],
                    ["怎么收回控制权限？", "在「设置 → 安全设置」关闭同账号免确认。已单独信任的设备可在「管理单独授权」中撤销。"]
                ] : [
                    ["怎么结束共享？", "点「管理设备」断开指定设备，或点「结束共享」全部断开。快捷键可用时，也可以按 Ctrl + Alt + F8。"],
                    ["只想让对方看屏幕？", "收到请求时选「仅允许查看」。不认识的请求请直接拒绝。"]
                ]
                delegate: Column {
                    id: faq
                    required property var modelData
                    required property int index
                    width: questions.width
                    readonly property bool expanded: help.selected === index
                    Button {
                        id: question
                        width: parent.width; height: 42
                        objectName: "helpQuestion" + faq.index
                        text: faq.modelData[0]
                        onClicked: help.selected = faq.expanded ? -1 : faq.index
                        background: Rectangle { radius: 8; color: question.hovered || question.visualFocus ? "#edf3ff" : "transparent" }
                        contentItem: Item {
                            Text {
                                anchors.verticalCenter: parent.verticalCenter; x: 3
                                font.pixelSize: 14; font.weight: faq.expanded ? Font.DemiBold : Font.Normal
                                text: question.text; color: faq.expanded ? "#305fee" : "#344664"
                            }
                            Glyph {
                                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                                name: faq.expanded ? "down" : "right"; width: 15
                            }
                        }
                    }
                    Text {
                        visible: faq.expanded; text: faq.modelData[1]
                        width: parent.width; padding: 8; topPadding: 0
                        wrapMode: Text.Wrap; font.pixelSize: 14; lineHeight: 1.4; color: "#5e6c85"
                    }
                }
            }
        }
    }
}
