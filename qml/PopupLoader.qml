import QtQuick

// Keep the popup's controls and bindings alive only while it is in use.
// Wait for the action that closed it to finish (e.g. address-book selection).
Loader {
    id: loader
    anchors.fill: parent
    active: false
    function open() {
        active = true
        item.open()
    }
    function show(value) {
        active = true
        item.show(value)
    }
    function close() {
        if (item) item.close()
    }
    function unload() {
        if (item && !item.visible) active = false
    }
    Connections {
        target: loader.item
        function onClosed() { Qt.callLater(loader.unload) }
    }
}
