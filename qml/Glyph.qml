import QtQuick
import QtQuick.Shapes

Item {
    id: root
    property string name: ""
    property color ink: "#61728e"
    property real weight: 1.75
    implicitWidth: 20
    implicitHeight: width
    readonly property var paths: ({
        person: "M8 7.5 A4 4 0 1 0 16 7.5 A4 4 0 1 0 8 7.5 M4 20.5 C4 12 20 12 20 20.5",
        laptop: "M4 16 V6 Q4 4 6 4 H18 Q20 4 20 6 V16 M4 16 H20 L22.5 19 Q23 20 22 20 H2 Q1 20 1.5 19 Z",
        phone: "M8 2 H16 Q18.5 2 18.5 4.5 V19.5 Q18.5 22 16 22 H8 Q5.5 22 5.5 19.5 V4.5 Q5.5 2 8 2 Z M10 5 H14 M11 19 H13",
        tablet: "M5 2 H19 Q21 2 21 4 V20 Q21 22 19 22 H5 Q3 22 3 20 V4 Q3 2 5 2 Z M10 19 H14",
        devices: "M11 17 H4 Q2 17 2 15 V6 Q2 4 4 4 H18 Q20 4 20 6 V7 M8 17 V20 M5 20 H11 M16 10 H20 Q22 10 22 12 V20 Q22 22 20 22 H16 Q14 22 14 20 V12 Q14 10 16 10 Z M18 19 V19.1",
        more: "M5 12 v.1 M12 12 v.1 M19 12 v.1",
        plus: "M4 12 H20 M12 4 V20",
        logout: "M10 4 H5 Q3 4 3 6 V18 Q3 20 5 20 H10 M9 12 H21 M17 8 L21 12 L17 16",
        right: "M9 5 L16 12 L9 19",
        left: "M15 5 L8 12 L15 19",
        grid: "M4 4 H10 V10 H4 Z M14 4 H20 V10 H14 Z M4 14 H10 V20 H4 Z M14 14 H20 V20 H14 Z",
        list: "M4 6 H5 M9 6 H20 M4 12 H5 M9 12 H20 M4 18 H5 M9 18 H20",
        partner: "M16 21 V19 A5 5 0 0 0 11 14 H7 A5 5 0 0 0 2 19 V21 M5 7 A4 4 0 1 0 13 7 A4 4 0 1 0 5 7 M17 4 Q23 7 17 11 M18 14 Q22 15 22 19 V21",
        gear: "M10 2 H14 L15 5 L17 6 L20 5 L22 9 L20 11 V13 L22 15 L20 19 L17 18 L15 19 L14 22 H10 L9 19 L7 18 L4 19 L2 15 L4 13 V11 L2 9 L4 5 L7 6 L9 5 Z M8.5 12 A3.5 3.5 0 1 0 15.5 12 A3.5 3.5 0 1 0 8.5 12",
        back: "M20 12 H4 M11 5 L4 12 L11 19",
        menu: "M4 6 H20 M4 12 H20 M4 18 H20",
        monitor: "M4 4 H20 Q22 4 22 6 V15 Q22 17 20 17 H4 Q2 17 2 15 V6 Q2 4 4 4 Z M12 17 V21 M8 21 H16",
        copy: "M9 8 H19 Q21 8 21 10 V20 Q21 22 19 22 H9 Q7 22 7 20 V10 Q7 8 9 8 Z M3 16 V5 Q3 2 6 2 H15 Q17 2 17 4",
        help: "M22 12 A10 10 0 1 1 2 12 A10 10 0 1 1 22 12 M9 9 A3 3 0 1 1 13 12 Q12 12.5 12 14 M12 17 V17.3",
        shield: "M12 2 C15 4 18 5 21 5 V11 Q21 18 12 22 Q3 18 3 11 V5 C6 5 9 4 12 2 Z M8.2 11.7 L11 14.5 L16.3 9",
        down: "M6 9 L12 15 L18 9",
        arrow: "M4 12 H20 M13 5 L20 12 L13 19",
        refresh: "M20.5 10 A8.6 8.6 0 0 0 5 7.2 L3 10 M3 4 V10 H9 M3.5 14 A8.6 8.6 0 0 0 19 16.8 L21 14 M21 20 V14 H15",
        key: "M14 3 A7 7 0 1 1 11 16 L9 18 H6 V21 H2 V16 L8 10 A7 7 0 0 1 14 3 Z M16 8 A1 1 0 1 1 18 8 A1 1 0 1 1 16 8",
        network: "M3 7 Q12 -1 21 7 M6 11 Q12 5 18 11 M9 15 Q12 12 15 15 M11.5 19 A.5 .5 0 1 0 12.5 19 A.5 .5 0 1 0 11.5 19",
        share: "M8 12 L12 8 L16 12 M12 8 V17 M7 17 H4 Q2 17 2 15 V5 Q2 3 4 3 H20 Q22 3 22 5 V15 Q22 17 20 17 H17 M8 21 H16",
        close: "M6 6 L18 18 M18 6 L6 18",
        expand: "M3 9 V3 H9 M15 3 H21 V9 M21 15 V21 H15 M9 21 H3 V15",
        shrink: "M9 3 V9 H3 M15 3 V9 H21 M3 15 H9 V21 M21 15 H15 V21",
        clock: "M22 12 A10 10 0 1 1 2 12 A10 10 0 1 1 22 12 M12 6 V12 L16 14",
        eye: "M2 12 Q12 -3 22 12 Q12 27 2 12 Z M9 12 A3 3 0 1 0 15 12 A3 3 0 1 0 9 12",
        hide: "M3 3 L21 21 M3 10 L2 12 Q8 21 15 18 M7 6 Q15 2 22 12 L19 15",
        pointer: "M5 3 L21 10 L14 12 L18 20 L15 21 L11 14 L6 19 Z",
        lock: "M5 10 H19 Q20 10 20 11 V20 Q20 21 19 21 H5 Q4 21 4 20 V11 Q4 10 5 10 Z M7 10 V7 A5 5 0 0 1 17 7 V10 M12 14 V17",
        stop: "M6 5 H18 Q19 5 19 6 V18 Q19 19 18 19 H6 Q5 19 5 18 V6 Q5 5 6 5 Z"
    })
    Shape {
        width: 24; height: 24
        scale: root.width / 24
        transformOrigin: Item.TopLeft
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: root.ink
            fillColor: root.name === "stop" ? root.ink : "transparent"
            strokeWidth: root.weight
            joinStyle: ShapePath.RoundJoin
            capStyle: ShapePath.RoundCap
            // The idle tray releases the scene graph. Reapply the path when the
            // window returns so the curve renderer rebuilds its geometry.
            PathSvg { path: root.Window.visibility === Window.Hidden ? "" : root.paths[root.name] || "" }
        }
    }
}
