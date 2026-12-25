pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Item {
    id: panel
    anchors.fill: parent
    z: 30
    required property bool viewing
    readonly property var job: session.peerUpdate
    readonly property bool updating: job.busy || job.restoring
    property bool compact: false
    signal restoreFocus()
    onViewingChanged: if (!viewing) compact = false
    visible: updating || (viewing && job.offered && !session.transfer.inputBlocked)

    Rectangle {
        id: offer
        objectName: "peerUpdateOffer"
        visible: !panel.updating && !panel.compact
        anchors.top: parent.top
        anchors.topMargin: 74
        anchors.right: parent.right
        anchors.rightMargin: 18
        radius: 14; width: 354; height: offerContent.implicitHeight + 36
        color: "#f518243c"
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onWheel: event => event.accepted = true }
        Column {
            id: offerContent
            anchors.centerIn: parent; width: parent.width - 36; spacing: 10
            Text {
                font.pixelSize: 16; font.weight: Font.DemiBold; color: "white"
                objectName: "peerUpdateOfferTitle"
                text: panel.job.rolledBack ? "更新未完成" :
                      "被控端可更新   v" + panel.job.version + "  →  v" + panel.job.localVersion
            }
            Text {
                width: parent.width; color: "#c3d2ed"; wrapMode: Text.Wrap; lineHeight: 1.3
                font.pixelSize: 14; text: panel.job.detail
            }
            Row {
                anchors.right: parent.right; spacing: 8
                RemoteButton {
                    objectName: "deferPeerUpdate"
                    text: "稍后"; kind: "light"; font.pixelSize: 14; height: 36
                    onClicked: { panel.compact = true; panel.restoreFocus() }
                }
                RemoteButton {
                    objectName: "updatePeer"
                    visible: panel.job.available
                    text: "更新被控端"; font.pixelSize: 14; height: 36
                    onClicked: panel.job.request()
                }
            }
        }
    }
    RemoteButton {
        objectName: "showPeerUpdate"
        anchors.top: parent.top; anchors.topMargin: 74
        anchors.right: parent.right; anchors.rightMargin: 18
        visible: !panel.updating && panel.compact
        text: panel.job.rolledBack ? "更新未完成" : "版本差异"; kind: "light"; height: 32; font.pixelSize: 13
        onClicked: { panel.compact = false; panel.restoreFocus() }
    }
    Rectangle {
        objectName: "peerUpdateOverlay"
        visible: panel.updating
        anchors.fill: parent; color: "#ce0e172b"
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onWheel: event => event.accepted = true }
        Rectangle {
            anchors.centerIn: parent; width: 422; height: content.implicitHeight + 54
            color: "#f9fbff"; radius: 20
            Column {
                id: content
                anchors.centerIn: parent; spacing: 16; width: parent.width - 60
                Image { source: "mark.svg"; width: 48; height: 48; anchors.horizontalCenter: parent.horizontalCenter }
                Text {
                    objectName: "peerUpdateTitle"
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: panel.viewing ? "被控端版本更新中" : panel.job.restoring ? "正在恢复远程连接" : "本机版本更新中"
                    font.pixelSize: 22; font.weight: Font.DemiBold; color: "#172541"
                }
                ProgressBar {
                    width: parent.width; indeterminate: visible && panel.job.progress < 0
                    palette.dark: "#305fee"; palette.mid: "#dbe5fa"
                    value: Math.max(0, panel.job.progress) / 100
                }
                Text {
                    objectName: "peerUpdateDetail"
                    width: parent.width; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter
                    text: panel.job.restoring ? "正在等待原主控端重连，仅本次授权有效。" : panel.job.detail
                    font.pixelSize: 14; color: "#465b7e"; lineHeight: 1.35
                }
                Text {
                    objectName: "peerUpdateCountdown"
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: panel.job.secondsLeft >= 0
                    text: "最多再等待 " + Math.max(0, panel.job.secondsLeft) + " 秒"
                    font.pixelSize: 13; color: "#465b7e"
                }
                RemoteButton {
                    objectName: "stopPeerUpdate"
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: panel.viewing ? "断开连接" : panel.job.restoring ? "取消重连" : "取消更新"
                    kind: "outline"; font.pixelSize: 14; height: 38
                    onClicked: panel.viewing ? session.stop() : panel.job.cancel()
                }
            }
        }
    }
}
