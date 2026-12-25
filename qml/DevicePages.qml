pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic

Item {
    id: pages
    required property var devices
    required property var images
    property bool listMode: false
    signal callRequested(string id)
    signal detailsRequested(var device)

    readonly property int count: devices.length
    readonly property int gap: listMode ? 8 : count <= 2 ? 22 : 16
    readonly property int contentWidth: Math.min(width, listMode || count <= 4 ? 1050 : count <= 6 ? 1250 : 1640)
    readonly property int columns: listMode ? 1 : count <= 2 || count === 4 ? 2 :
                                   count <= 6 ? 3 : Math.max(3, Math.floor((contentWidth + gap) / 366))
    readonly property int cardWidth: Math.floor((contentWidth - (columns - 1) * gap - 4) / columns)
    // Determine capacity before reserving the pager. Both rows shrink together
    // when the last device spills onto another page.
    readonly property int pagerHeight: 44
    readonly property int maxRows: listMode ? Math.max(1, Math.floor((height + gap - 6) / (48 + gap))) :
                                   count <= 3 ? 1 : count <= 6 ? 2 : Math.max(2, Math.floor((height + gap) / 268))
    readonly property bool paged: count > columns * maxRows
    readonly property int rows: listMode && paged ? Math.max(1, Math.floor((height - pagerHeight + gap - 6) / (48 + gap))) :
                                Math.min(maxRows, Math.max(1, Math.ceil(count / columns)))
    readonly property int capacity: columns * rows
    readonly property int pageCount: Math.ceil(count / capacity)
    // Keep the first device of the selected page in view across resizes.
    property int anchorIndex: 0
    readonly property int currentPage: Math.floor(anchorIndex / capacity)
    readonly property int first: currentPage * capacity
    onCountChanged: anchorIndex = Math.max(0, Math.min(anchorIndex, count - 1))

    function turnTo(index) {
        if (index < 0 || index >= pageCount || index === currentPage) return
        slide.from = index > currentPage ? 48 : -48
        anchorIndex = index * capacity
        transition.restart()
    }

    WheelHandler {
        id: wheelHandler
        enabled: pages.paged
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        property real distance: 0
        onActiveChanged: distance = 0
        onWheel: event => {
            const delta = event.pixelDelta.y ? event.pixelDelta.y * 2 : event.angleDelta.y
            if (distance * delta < 0) distance = 0
            distance += delta
            if (Math.abs(distance) < 120 || transition.running) return
            pages.turnTo(pages.currentPage + (distance < 0 ? 1 : -1))
            distance = 0
        }
    }

    Item {
        id: viewport
        width: pages.width; height: pages.height - (pages.paged ? pages.pagerHeight : 0)
        clip: true
        Item {
            id: sheet
            enabled: !transition.running
            readonly property int cardHeight: Math.min(pages.listMode ? 58 : Math.round(pages.cardWidth * 9 / 16) + 86,
                Math.floor((viewport.height - 6 - (pages.rows - 1) * pages.gap) / pages.rows))
            width: pages.count === 1 ? pages.cardWidth : pages.columns * (pages.cardWidth + pages.gap) - pages.gap
            height: pages.rows * (cardHeight + pages.gap) - pages.gap
            anchors.horizontalCenter: parent.horizontalCenter
            y: pages.listMode ? 2 : Math.floor((viewport.height - height) / 2)
            transform: Translate { id: offset }
            ParallelAnimation {
                id: transition
                NumberAnimation { id: slide; target: offset; property: "x"; to: 0; duration: 165; easing.type: Easing.OutCubic }
                NumberAnimation { target: sheet; property: "opacity"; from: 0.4; to: 1; duration: 150 }
            }
            Repeater {
                model: pages.devices.slice(pages.first, pages.first + pages.capacity)
                delegate: DeviceCard {
                    required property int index
                    required property var modelData
                    x: (index % pages.columns) * (width + pages.gap)
                    y: Math.floor(index / pages.columns) * (height + pages.gap)
                    width: pages.cardWidth; height: sheet.cardHeight
                    device: modelData
                    image: pages.images[modelData.id] || null
                    listMode: pages.listMode
                    onCallRequested: pages.callRequested(modelData.id)
                    onDetailsRequested: pages.detailsRequested(modelData)
                }
            }
        }
    }

    Row {
        objectName: "devicePager"
        visible: pages.paged
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        spacing: 4
        RemoteButton {
            objectName: "previousDevicePage"
            symbol: "left"; kind: "quiet"; Accessible.name: "上一页"
            enabled: pages.currentPage > 0
            onClicked: pages.turnTo(pages.currentPage - 1)
        }
        Repeater {
            model: pages.paged ? pages.pageCount : 0
            delegate: Button {
                id: dot
                required property int index
                objectName: "devicePage_" + index
                width: 24; height: 34
                Accessible.name: "第 " + (index + 1) + " 页，共 " + pages.pageCount + " 页"
                checked: index === pages.currentPage
                hoverEnabled: true
                background: Item {
                    Rectangle {
                        anchors.centerIn: parent
                        width: dot.checked ? 20 : 8; height: 8; radius: 4
                        color: dot.checked ? "#305fee" : dot.hovered || dot.visualFocus ? "#81aeff" : "#bfcbdf"
                    }
                }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
                onClicked: pages.turnTo(index)
            }
        }
        RemoteButton {
            objectName: "nextDevicePage"
            symbol: "right"; kind: "quiet"; Accessible.name: "下一页"
            enabled: pages.currentPage + 1 < pages.pageCount
            onClicked: pages.turnTo(pages.currentPage + 1)
        }
    }
}
