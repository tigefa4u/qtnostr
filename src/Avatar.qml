import QtQuick
import Qt5Compat.GraphicalEffects

// A circular profile picture with an initial as its fallback.
Item {
    id: root

    property string source: ""
    property string initial: "?"
    property real size: 48
    property bool own: false
    property color panelColor: "#222222"
    property color lineColor: "#444444"
    property color textColor: "#ffffff"
    property color accentColor: "#88c0d0"
    property bool imageFailed: false

    readonly property bool imageLoaded: root.source !== "" && !root.imageFailed
                                         && avatarImage.status === Image.Ready

    implicitWidth: size
    implicitHeight: size

    Rectangle {
        anchors.fill: parent
        visible: !root.imageLoaded
        radius: width / 2
        color: root.own
               ? Qt.tint(root.panelColor, Qt.rgba(root.accentColor.r, root.accentColor.g, root.accentColor.b, 0.18))
               : root.panelColor
        border.color: root.lineColor
        border.width: 1

        PlainLabel {
            anchors.centerIn: parent
            text: root.initial || "?"
            font.pixelSize: Math.max(10, Math.round(root.size * 0.42))
            font.bold: true
            color: root.own ? root.accentColor : root.textColor
        }
    }

    Image {
        id: avatarImage
        width: root.size
        height: root.size
        visible: false
        source: root.source
        asynchronous: true
        cache: true
        smooth: true
        sourceSize.width: Math.ceil(root.size * 2)
        sourceSize.height: Math.ceil(root.size * 2)
        fillMode: Image.PreserveAspectCrop
        onSourceChanged: root.imageFailed = false
        onStatusChanged: {
            if (status === Image.Error)
                root.imageFailed = true
        }
    }

    Rectangle {
        id: avatarMask
        width: root.size
        height: root.size
        radius: width / 2
        color: "black"
        visible: false
    }

    OpacityMask {
        anchors.fill: parent
        visible: root.imageLoaded
        source: avatarImage
        maskSource: avatarMask
    }

    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: "transparent"
        border.color: root.lineColor
        border.width: 1
    }
}
