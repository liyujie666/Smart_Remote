import QtQuick
import QtQuick.Controls.Basic
import SmartRemote 1.0

Popup {
    id: panel
    objectName: "updatePanel"
    property Updater updater: null
    readonly property int phase: updater ? updater.phase : Updater.Idle
    readonly property bool offer: phase === Updater.Available || phase === Updater.Downloading || phase === Updater.Ready
    readonly property bool busy: phase === Updater.Checking || phase === Updater.Downloading
    readonly property string updateSource: updater && updater.usingBackup ? "GitHub 备用源" : "阿里云主源"
    function fileSize(bytes) {
        return bytes < 1048576 ? Math.ceil(bytes / 1024) + " KB" : (bytes / 1048576).toFixed(1) + " MB"
    }
    anchors.centerIn: parent
    width: 526
    height: content.height + 136
    modal: true
    focus: true
    padding: 28
    closePolicy: Popup.CloseOnEscape
    background: Rectangle { color: "white"; radius: 20 }
    Overlay.modal: Rectangle { color: "#66101f3e" }
    onAboutToShow: {
        if (updater && !offer && !busy) updater.check()
    }
    onClosed: if (updater) updater.cancel()

    Column {
        id: content
        width: parent.width
        spacing: 14
        Row {
            spacing: 14
            Image { source: "mark.svg"; width: 44; height: 44; anchors.verticalCenter: parent.verticalCenter }
            Column {
                spacing: 4
                Text {
                    font.pixelSize: 22; font.weight: Font.DemiBold; color: "#172541"
                    text: panel.phase === Updater.Ready ? "更新已就绪" :
                          panel.phase === Updater.Downloading ? "正在下载更新" :
                          panel.offer ? "发现新版本  v" + panel.updater.version :
                          panel.phase === Updater.Current ? "已是最新版本" :
                          panel.phase === Updater.Failed ? "暂时无法更新" : "正在检查更新…"
                }
                Text {
                    color: "#5f718d"; font.pixelSize: 13
                    text: "Smart Remote  v" + Qt.application.version +
                          (panel.offer ? "    →    v" + panel.updater.version : "") + "     ·     Windows x64"
                }
            }
        }
        Rectangle {
            visible: panel.offer
            width: parent.width
            height: Math.min(150, changes.implicitHeight + 62)
            radius: 12; color: "#f3f6fc"
            Text {
                x: 16; y: 12; font.pixelSize: 14; color: "#285ae3"; font.weight: Font.DemiBold
                text: panel.offer ? (panel.updater.patch ? "客户端更新包" : "完整安装包") +
                                    "  ·  " + panel.fileSize(panel.updater.size) : ""
            }
            Flickable {
                x: 16; y: 40; width: parent.width - 28; height: parent.height - 52
                clip: true
                contentHeight: changes.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                Text {
                    id: changes
                    width: parent.width - 16; wrapMode: Text.Wrap; textFormat: Text.PlainText
                    color: "#344664"; font.pixelSize: 14; lineHeight: 1.3
                    text: panel.offer ? panel.updater.notes : ""
                }
            }
        }
        ProgressBar {
            visible: panel.busy
            width: parent.width
            palette.highlight: "#305fee"
            indeterminate: panel.phase === Updater.Checking
            value: panel.offer ? panel.updater.received / panel.updater.size : 0
        }
        Text {
            width: parent.width
            wrapMode: Text.Wrap; textFormat: Text.PlainText; lineHeight: 1.25
            color: panel.phase === Updater.Failed ? "#b93143" : "#5f718d"; font.pixelSize: 14
            text: panel.phase === Updater.Failed ? panel.updater.error :
                  panel.phase === Updater.Downloading ? panel.updateSource + "    " + panel.fileSize(panel.updater.received) + " / " +
                        panel.fileSize(panel.updater.size) + "    下载完成后将校验文件。" :
                  panel.offer && session.elevated ? (panel.updater.hasStandardLauncher ?
                      "更新需要普通权限。切换时将退出当前登录，在普通模式下重新检查并验证更新。" :
                      "请在常规设置关闭「手动启动时申请管理员权限」，退出并以普通模式打开后更新。") :
                  panel.phase === Updater.Ready ? "文件校验通过。确认后将退出当前客户端并打开安装向导。" :
                  panel.offer && !panel.updater.installed ? "当前为便携版。新版将安装到本机，保留原便携目录。" :
                  panel.offer ? "下载完成后需要再次确认，才会退出客户端并开始安装。" :
                  panel.phase === Updater.Current ? "已通过" + panel.updateSource + "检查正式版更新。" :
                  "正在通过" + panel.updateSource + "检查正式版更新…"
        }
        CheckBox {
            objectName: "automaticUpdates"
            text: "启动时及运行期间自动检查更新"
            font.pixelSize: 14; palette.highlight: "#305fee"
            checked: !!panel.updater && panel.updater.automatic
            onToggled: panel.updater.automatic = checked
        }
    }
    Row {
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        spacing: 10
        RemoteButton {
            objectName: "closeUpdate"
            text: panel.phase === Updater.Downloading ? "取消下载" :
                  panel.phase === Updater.Checking ? "取消" : panel.offer ? "稍后再说" : "关闭"
            kind: "quiet"; height: 42
            onClicked: panel.close()
        }
        RemoteButton {
            objectName: "updateAction"
            height: 42; font.pixelSize: 15
            visible: !panel.busy && (panel.offer || panel.phase === Updater.Failed)
            enabled: !panel.offer || !session.elevated || (panel.updater.hasStandardLauncher && !session.account.busy)
            text: panel.offer && session.elevated ? "切换到普通模式" :
                  panel.phase === Updater.Ready ? "退出并安装" : panel.offer ? "下载更新" : "重新检查"
            onClicked: {
                if (panel.offer && session.elevated) panel.updater.returnForUpdate()
                else if (panel.phase === Updater.Ready) panel.updater.install()
                else if (panel.phase === Updater.Available) panel.updater.download()
                else panel.updater.check()
            }
        }
    }
}
