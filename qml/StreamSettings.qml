import QtQuick
import QtQuick.Controls.Basic

Popup {
    id: dialog
    objectName: "streamSettings"
    anchors.centerIn: parent
    width: 536
    height: 510
    modal: true
    focus: true
    padding: 28
    background: Rectangle { color: "white"; radius: 20 }
    Overlay.modal: Rectangle { color: "#66101f3e" }
    property var heights: [720, 1080, 1440]
    property var rates: [15, 30, 60, 90, 120, 144, 165, 180, 240]
    onAboutToShow: {
        displayMode.currentIndex = session.followDisplay ? 1 : 0
        resolution.currentIndex = heights.indexOf(session.targetHeight)
        fps.currentIndex = rates.indexOf(session.targetFps)
        bitrate.value = session.targetMbps
        codec.currentIndex = session.codecMode
        adaptive.checked = session.adaptive
    }
    component LabelText: Text {
        color: "#344664"
        font.pixelSize: 14
    }
    Column {
        width: parent.width
        spacing: 12
        Text { text: "画面设置"; font.pixelSize: 23; font.weight: Font.DemiBold; color: "#172541" }
        Row {
            spacing: 16
            LabelText { anchors.verticalCenter: parent.verticalCenter; text: "远控时系统分辨率" }
            ChoiceBox {
                id: displayMode
                objectName: "displayMode"
                width: 350; height: 42
                model: ["跟随被控端", "跟随当前显示屏"]
            }
        }
        Rectangle { width: parent.width; height: 1; color: "#e0e7f3" }
        Row {
            spacing: 16
            Column {
                spacing: 7
                LabelText { text: "共享时的视频分辨率上限" }
                ChoiceBox {
                    id: resolution
                    objectName: "resolution"
                    width: 266; height: 42
                    model: ["1280 × 720", "1920 × 1080", "2560 × 1440  (2K)"]
                }
            }
            Column {
                spacing: 7
                LabelText { text: "目标帧率" }
                ChoiceBox {
                    id: fps
                    objectName: "fpsLimit"
                    width: 196; height: 42
                    model: dialog.rates.map(function(f) { return f + " fps" })
                }
            }
        }
        Row {
            spacing: 12
            LabelText { anchors.verticalCenter: parent.verticalCenter; text: "目标码率" }
            Slider {
                id: bitrate
                width: 306
                from: 1; to: 100; stepSize: 1
                snapMode: Slider.SnapAlways
                palette.highlight: "#305fee"
                Accessible.name: "目标码率"
            }
            LabelText { anchors.verticalCenter: parent.verticalCenter; text: bitrate.value.toFixed(0) + " Mbps" }
        }
        Column {
            width: parent.width
            spacing: 7
            LabelText { text: "本机编解码" }
            ChoiceBox {
                id: codec
                width: parent.width; height: 42
                objectName: "videoCodec"
                model: ["自动选择硬件 H.265，不支持时回退 H.264", "软件 H.264，允许回退 JPEG", "共享时使用 JPEG，接收时使用软件解码", "优先硬件 H.264，禁用 H.265"]
            }
        }
        CheckBox {
            id: adaptive
            palette.highlight: "#305fee"
            text: "弱网时自动降低码率、帧率和分辨率"
            font.pixelSize: 14
        }
        LabelText {
            text: displayMode.currentIndex === 1 ? "获准控制后将临时调整被控端主屏的系统分辨率，断开时恢复。" :
                "保留对方的系统分辨率。连接后可在工具栏切换。"
            color: "#62779a"; font.pixelSize: 13
        }
    }
    Row {
        spacing: 12
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        RemoteButton {
            text: "取消"; kind: "quiet"; height: 42
            onClicked: dialog.close()
        }
        RemoteButton {
            objectName: "applyVideo"
            text: "应用"; width: 110; height: 42; font.pixelSize: 15
            onClicked: {
                session.followDisplay = displayMode.currentIndex === 1
                session.configureVideo(dialog.heights[resolution.currentIndex], dialog.rates[fps.currentIndex],
                                       bitrate.value, codec.currentIndex, adaptive.checked)
                dialog.close()
            }
        }
    }
}
