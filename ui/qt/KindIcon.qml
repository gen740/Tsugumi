import QtQuick
import QtQuick.Shapes

Item {
    id: icon
    required property string kind
    property color ink: palette.windowText
    property int size: 16
    implicitWidth: size
    implicitHeight: size
    Shape {
        width: 18
        height: 18
        anchors.centerIn: parent
        scale: icon.size / 18
        ShapePath {
            strokeWidth: 1.4
            strokeColor: icon.ink
            fillColor: icon.kind === "play" || icon.kind === "stop" ? icon.ink : "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg {
                path: {
                    switch (icon.kind) {
                    case "sidebar": return "M3 2 H15 Q17 2 17 4 V14 Q17 16 15 16 H3 Q1 16 1 14 V4 Q1 2 3 2 M7 2 V16 M3.5 5 H4.5 M3.5 8 H4.5"
                    case "trigger": return "M9 1 A8 8 0 1 0 9.01 1 M7 5.5 L12 9 L7 12.5 Z"
                    case "play": return "M5 2 L15 9 L5 16 Z"
                    case "stop": return "M4 4 H14 V14 H4 Z"
                    case "subgraph": return "M1 6 L9 2 L17 6 L9 10 Z M1 9 L9 13 L17 9 M1 12 L9 16 L17 12"
                    case "link": return "M7 7 L11 3 A3 3 0 1 1 15 7 L12 10 M11 11 L7 15 A3 3 0 1 1 3 11 L6 8 M6 12 L12 6"
                    case "merge": return "M3 2 V5 Q3 8 9 10 Q15 8 15 5 V2 M9 10 V16 M6 13 L9 16 L12 13"
                    case "collect": return "M1 4 H17 M4 9 H14 M7 14 H11"
                    case "draft": case "new": return "M2 16 L3 12 L13 2 L16 5 L6 15 Z M10 5 L13 8"
                    case "checkpoint": return "M4 16 V2 L15 4 L12 7 L4 8"
                    case "parameters": return "M1 5 H5 M9 5 H17 M1 13 H10 M14 13 H17 M7 3 A2 2 0 1 0 7.01 3 M12 11 A2 2 0 1 0 12.01 11"
                    case "add": return "M3 2 H15 Q16 2 16 3 V15 Q16 16 15 16 H3 Q2 16 2 15 V3 Q2 2 3 2 M5 9 H13 M9 5 V13"
                    case "folder": return "M1 4 Q1 3 2 3 H6 L8 5 H16 Q17 5 17 6 V14 Q17 15 16 15 H2 Q1 15 1 14 Z M1 7 H17"
                    case "book": return "M3 15 V4 Q3 2 5 2 H15 V16 H5 A1.5 1.5 0 0 1 5 13 H15 M6 5 H12"
                    case "clock": return "M9 1 A8 8 0 1 0 9.01 1 M9 4 V9 L12 11"
                    case "sparkles": return "M11 3 Q11 10 16 10 Q11 10 11 17 Q11 10 5 10 Q11 10 11 3 M4 1 V7 M1 4 H7"
                    case "box": return "M1.5 5 L9 1 L16.5 5 V13 L9 17 L1.5 13 Z M1.5 5 L9 9 L16.5 5 M9 9 V17 M5 3 L13 7"
                    case "grid": return "M2 2 H8 V8 H2 Z M11 2 H17 V8 H11 Z M2 11 H8 V17 H2 Z M11 11 H17 V17 H11 Z"
                    case "chat": return "M7 12 L3 15 V12 Q1 12 1 9 V5 Q1 3 4 3 H11 Q13 3 13 5 V9 Q13 12 10 12 Z M15 7 Q17 7 17 10 V13 H15 V16 L11 14 H8"
                    case "workflow": return "M1 7 H5 V11 H1 Z M12 2 H16 V6 H12 Z M12 12 H16 V16 H12 Z M5 9 H9 M12 4 H9 V14 H12"
                    case "flask": return "M6 2 H12 M7 2 V7 L2 15 Q2 16 4 16 H14 Q16 16 16 15 L11 7 V2 M6 10 H12"
                    case "log": return "M2 3 H16 M2 7 H13 M2 11 H16 M2 15 H10"
                    case "timeline": return "M1 1 V16 H17 M4 13 V8 H5 V13 Z M9 13 V3 H10 V13 Z M14 13 V6 H15 V13 Z"
                    case "terminal": return "M1 3 H17 V15 H1 Z M4 6 L7 9 L4 12 M9 12 H13"
                    case "revision": return "M4 2 A2 2 0 1 0 4.01 2 M14 2 A2 2 0 1 0 14.01 2 M9 12 A2 2 0 1 0 9.01 12 M4 6 Q4 10 9 10 V12 M14 6 Q14 10 9 10"
                    case "check": return "M2 9 L7 14 L16 3"
                    case "verified": return "M4 3 L7 3 L9 1 L12 3 L15 3 L15 6 L17 9 L15 12 L15 15 L12 15 L9 17 L6 15 L3 15 L3 12 L1 9 L3 6 L3 3 Z M5 9 L8 12 L13 6"
                    case "settings": return "M9 2 A7 7 0 1 0 9.01 2 M9 6 A3 3 0 1 0 9.01 6 M9 0 V3 M9 15 V18 M0 9 H3 M15 9 H18 M2 2 L5 5 M13 13 L16 16 M16 2 L13 5 M5 13 L2 16"
                    case "more": return "M9 1 A8 8 0 1 0 9.01 1 M5 9 H5.3 M9 9 H9.3 M13 9 H13.3"
                    case "search": return "M7 1 A6 6 0 1 0 7.01 1 M11 11 L17 17"
                    case "import": return "M9 1 V11 M5 7 L9 11 L13 7 M6 4 H2 V14 H16 V4 H12 M4 17 H14"
                    case "arrow": return "M9 16 V3 M3 9 L9 3 L15 9"
                    case "left": return "M11 3 L5 9 L11 15"
                    case "right": return "M7 3 L13 9 L7 15"
                    case "down": return "M3 6 L9 12 L15 6"
                    case "close": return "M3 3 L15 15 M3 15 L15 3"
                    default: return "M5 5 L1 9 L5 13 M13 5 L17 9 L13 13 M11 2 L7 16"
                    }
                }
            }
        }
    }
}
