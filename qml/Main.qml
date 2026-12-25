import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

ApplicationWindow {
    id: root
    visible: true
    width: 1060
    height: 700
    minimumWidth: viewing ? 740 : 858
    minimumHeight: viewing ? 430 : 540
    title: viewing ? session.peer + "  ·  " + session.routeLabel + "  ·  Smart Remote" :
           session.state === Session.Sharing ? (session.controlAllowed ? "远程控制中" : "屏幕共享中") +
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
    property bool paused: false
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
        function onStateChanged() {
            help.close()
            if (session.state !== Session.Idle) updatePanel.close()
            controls.close()
            displayMenu.close()
            if (session.state === Session.Authorizing ||
                (session.state === Session.Sharing && session.accountSession && session.trustedPeer)) {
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
        function onNoticeChanged() {
            if (session.notice.length) toastTimer.restart()
        }
    }
    Home {
        anchors.fill: parent
        visible: !root.viewing
        hotkeyActive: root.hotkeyActive
        captureBackend: root.captureBackend
        updater: root.updater
        trayAvailable: root.trayAvailable
        onTrayRequested: root.hideToTray()
        onUpdateRequested: updatePanel.open()
        onHelpRequested: help.open()
        onFilesRequested: files.open()
    }
    UpdatePanel {
        id: updatePanel
        updater: root.updater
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
                    text: (session.accountSession ? session.routeLabel + "    " : "") +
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
                    text: "分辨率"
                    kind: "light"; height: 36; font.pixelSize: 14
                    onClicked: {
                        controls.close()
                        displayMenu.open()
                    }
                }
                RemoteButton {
                    objectName: "viewerFiles"
                    text: session.transfer.pending ? "收文件" : session.transfer.busy ? "传输中" : "文件"
                    kind: "light"; height: 36; font.pixelSize: 14
                    onClicked: {
                        controls.close()
                        files.open()
                    }
                }
                RemoteButton {
                    objectName: "mute"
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
                    text: !session.controlAllowed ? "仅查看" : root.paused ? "恢复控制" : "暂停控制"
                    symbol: !session.controlAllowed || root.paused ? "eye" : "pointer"
                    kind: "light"
                    height: 36
                    font.pixelSize: 14
                    enabled: session.controlAllowed
                    onClicked: {
                        root.paused = !root.paused
                        controls.close()
                        root.focusDesktop()
                    }
                }
                RemoteButton {
                    objectName: "toggleFullscreen"
                    Accessible.name: root.full ? "退出全屏" : "全屏"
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
            id: desktop
            objectName: "desktopView"
            anchors.top: viewerBar.bottom
            anchors.bottom: parent.bottom
            width: parent.width
            interactive: root.viewing && session.controlAllowed && !root.paused && !session.peerUpdate.busy
                         && !session.transfer.inputBlocked && !controls.visible && !displayMenu.visible
            Text {
                visible: desktop.frameSize.width < 1 && !session.peerUpdate.busy
                anchors.centerIn: parent
                text: "正在等待第一帧画面…"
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
                text: (session.accountSession ? session.routeLabel + "\n" : "") +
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
            spacing: 12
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
                objectName: "liveStreamStats"
                text: "全屏时显示性能信息"
                checked: session.showStreamStats
                font.pixelSize: 14; palette.highlight: "#305fee"
                onToggled: session.showStreamStats = checked
            }
            Text {
                width: parent.width
                wrapMode: Text.Wrap
                text: !session.controlAllowed ? "仅查看时不能修改对方的系统分辨率。" :
                      !session.canSwitchDisplay ? "请将被控端升级至 v0.6.2 或更高版本。" :
                      "断开后自动恢复原分辨率。仅使用对方支持的显示模式。\n视频画质仍受共享上限和网络限制，画面始终等比显示。"
                color: "#536886"; font.pixelSize: 13
            }
        }
    }
    FileTransferPanel {
        id: files
        onOpenedChanged: if (!opened) Qt.callLater(root.focusDesktop)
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
        id: help
        objectName: "help"
        anchors.centerIn: parent
        width: 550
        height: 486
        modal: true
        padding: 32
        focus: true
        background: Rectangle { color: "white"; radius: 20 }
        Overlay.modal: Rectangle { color: "#66101f3e" }
        Column {
            width: parent.width
            spacing: 17
            Text { text: "远程连接指南"; font.pixelSize: 23; font.weight: Font.DemiBold; color: "#172541" }
            Repeater {
                model: [
                    "在「我的设备」登录账号，选择在线设备。连接会依次尝试局域网、P2P 和服务器中继。",
                    "同账号首次连接可勾选信任。管理员免确认需单独授权，随时可在「受信任设备」撤销。",
                    "双方登录后，在「远程协助」开启接收，分享设备 ID 与临时验证码。伙伴连接时每次都需本机确认。",
                    "没有账号服务器时，从「设置 → 高级连接」手动选择局域网或公网中继，使用 24 位连接码。也可在这里切换服务器。",
                    "共享方可在主窗口结束共享，快捷键可用时按 Ctrl + Alt + F8 断开。控制方全屏时点击悬浮按钮展开菜单。"
                ]
                delegate: Row {
                    required property string modelData
                    required property int index
                    spacing: 13
                    Rectangle {
                        width: 25; height: 25; radius: 13; color: "#e8efff"
                        Text { anchors.centerIn: parent; text: index + 1; color: "#2e5ee9"; font.bold: true }
                    }
                    Text {
                        width: 442
                        wrapMode: Text.Wrap
                        text: modelData
                        lineHeight: 1.3
                        color: "#415374"
                        font.pixelSize: 14
                    }
                }
            }
        }
        RemoteButton {
            anchors.bottom: parent.bottom
            anchors.right: parent.right
            height: 40; width: 100
            font.pixelSize: 14
            text: "知道了"
            onClicked: help.close()
        }
    }
}
