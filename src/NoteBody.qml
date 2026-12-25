import QtQuick
import QtQuick.Layouts
import QtMultimedia

// A note's safe rich text and media previews. The HTML comes from the backend
// with every character escaped before links are added, so note content can
// never become markup. Video players are created only when the user asks.
ColumnLayout {
    id: root
    objectName: "noteBody"

    property var note: null
    property real bodyPixelSize: 17
    property real bodyLineHeight: 1.3
    property real scaleFactor: 1
    property color textColor: palette.text
    property color accentColor: palette.highlight
    property color mutedColor: palette.placeholderText
    property color panelColor: palette.button
    property color lineColor: palette.mid

    readonly property var mediaItems: note && note.media !== undefined ? note.media : []
    readonly property var referenceItems: note && note.references !== undefined ? note.references : []
    readonly property var linkPreviewItems: note && note.linkPreviews !== undefined ? note.linkPreviews : []
    readonly property var highlightSource: note && note.highlightSource !== undefined ? note.highlightSource : ({})
    readonly property var bridgedFrom: note && note.bridgedFrom !== undefined ? note.bridgedFrom : ({})
    readonly property var fileInfo: note && note.file !== undefined ? note.file : ({})
    readonly property string highlightAuthor: highlightSource.author ? highlightSource.author : qsTr("a note")
    readonly property string htmlText: note && note.richContent !== undefined ? note.richContent : ""
    property string subjectText: note && note.subject !== undefined && note.subject !== ""
                                ? note.subject : (note && note.title !== undefined ? note.title : "")
    property string warningText: note && note.contentWarning !== undefined ? note.contentWarning : ""
    property bool warningRevealed: false

    onNoteChanged: warningRevealed = false

    spacing: Math.round(12 * scaleFactor)

    PlainLabel {
        objectName: "noteSubject"
        Layout.fillWidth: true
        visible: root.subjectText !== ""
        wrapMode: Text.WordWrap
        text: root.subjectText
        color: root.accentColor
        font.bold: true
        font.pixelSize: Math.max(12, Math.round(14 * scaleFactor))
    }

    Rectangle {
        objectName: "contentWarning"
        Layout.fillWidth: true
        visible: root.warningText !== "" && !root.warningRevealed
        implicitHeight: warningColumn.implicitHeight + 20
        color: root.panelColor
        border.color: root.lineColor
        border.width: 1

        ColumnLayout {
            id: warningColumn
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 8

            PlainLabel {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Content warning: %1").arg(root.warningText)
                color: root.mutedColor
                font.pixelSize: Math.max(11, Math.round(12 * scaleFactor))
            }
            PanelButton {
                objectName: "revealWarningButton"
                text: qsTr("Show content")
                focusPolicy: Qt.NoFocus
                onClicked: root.warningRevealed = true
            }
        }
    }

    Text {
        id: bodyText
        objectName: "noteBodyText"
        Layout.fillWidth: true
        visible: root.warningText === "" || root.warningRevealed
        text: root.htmlText
        textFormat: Text.StyledText
        wrapMode: Text.Wrap
        color: root.note && root.note.locked ? root.mutedColor : root.textColor
        font.pixelSize: root.bodyPixelSize
        lineHeight: root.bodyLineHeight
        linkColor: root.accentColor
        onLinkActivated: function(link) {
            if (link.toLowerCase().startsWith("nostr:"))
                backend.openNostrUri(link)
            else if (link.toLowerCase().startsWith("hashtag:"))
                backend.openHashtag(link.substring(8))
            else
                backend.openUrl(link)
        }

        HoverHandler {
            cursorShape: bodyText.hoveredLink !== "" ? Qt.PointingHandCursor : Qt.ArrowCursor
        }
    }

    Rectangle {
        objectName: "highlightSourceCard"
        Layout.fillWidth: true
        visible: (root.highlightSource.type || "") !== "" || (root.highlightSource.context || "") !== ""
        implicitHeight: highlightColumn.implicitHeight + 20
        color: root.panelColor
        border.color: root.lineColor
        border.width: 1

        ColumnLayout {
            id: highlightColumn
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 4

            PlainLabel {
                Layout.fillWidth: true
                elide: Text.ElideRight
                text: qsTr("Highlighted from %1").arg(root.highlightAuthor)
                color: root.accentColor
                font.bold: true
                font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
            }
            PlainLabel {
                Layout.fillWidth: true
                visible: (root.highlightSource.context || "") !== ""
                wrapMode: Text.WordWrap
                maximumLineCount: 4
                elide: Text.ElideRight
                text: root.highlightSource.context || ""
                color: root.textColor
                font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
                lineHeight: 1.2
            }
            PlainLabel {
                Layout.fillWidth: true
                visible: (root.highlightSource.url || root.highlightSource.uri || "") !== ""
                elide: Text.ElideMiddle
                text: root.highlightSource.url || root.highlightSource.uri || ""
                color: root.mutedColor
                font.pixelSize: Math.max(9, Math.round(10 * root.scaleFactor))
            }
        }

        MouseArea {
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            enabled: (root.highlightSource.uri || root.highlightSource.url || "") !== ""
            onClicked: {
                if ((root.highlightSource.uri || "") !== "")
                    backend.openNostrUri(root.highlightSource.uri)
                else
                    backend.openUrl(root.highlightSource.url || "")
            }
        }
    }

    PlainLabel {
        objectName: "bridgedFrom"
        Layout.fillWidth: true
        visible: (root.bridgedFrom.protocol || "") !== ""
        wrapMode: Text.WordWrap
        text: visible ? qsTr("Bridged from %1").arg(root.bridgedFrom.protocol) : ""
        color: root.mutedColor
        font.pixelSize: Math.max(10, Math.round(11 * root.scaleFactor))
    }

    Repeater {
        model: root.referenceItems
        delegate: Rectangle {
            id: referenceCard
            objectName: "referenceCard"

            property var reference: modelData

            Layout.fillWidth: true
            Layout.preferredHeight: referenceColumn.implicitHeight + 20
            color: root.panelColor
            border.color: root.lineColor
            border.width: 1

            ColumnLayout {
                id: referenceColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                anchors.topMargin: 10
                spacing: 4

                PlainLabel {
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    text: referenceCard.reference.author || qsTr("Referenced note")
                    color: root.accentColor
                    font.bold: true
                    font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
                }
                PlainLabel {
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    maximumLineCount: 4
                    elide: Text.ElideRight
                    text: referenceCard.reference.content || ""
                    color: root.textColor
                    font.pixelSize: Math.max(12, Math.round(14 * root.scaleFactor))
                    lineHeight: 1.2
                }
            }

            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: backend.openNostrUri(referenceCard.reference.uri || "")
            }
        }
    }

    Repeater {
        model: root.linkPreviewItems
        delegate: Rectangle {
            id: linkPreviewCard
            objectName: "linkPreviewCard"

            property var preview: modelData
            property bool imageFailed: false

            Layout.fillWidth: true
            Layout.preferredHeight: previewColumn.implicitHeight + 20
            color: root.panelColor
            border.color: root.lineColor
            border.width: 1

            ColumnLayout {
                id: previewColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                anchors.topMargin: 10
                spacing: 6

                Rectangle {
                    visible: linkPreviewCard.preview.image !== "" && !linkPreviewCard.imageFailed
                    Layout.fillWidth: true
                    Layout.preferredHeight: visible ? Math.round(220 * root.scaleFactor) : 0
                    color: root.panelColor
                    border.color: root.lineColor
                    border.width: 1
                    clip: true

                    Image {
                        id: linkPreviewImage
                        objectName: "linkPreviewImage"
                        anchors.fill: parent
                        anchors.margins: 1
                        source: linkPreviewCard.preview.image || ""
                        asynchronous: true
                        cache: true
                        fillMode: Image.PreserveAspectFit
                        sourceSize.width: Math.max(320, Math.round(800 * root.scaleFactor))
                        onStatusChanged: {
                            if (status === Image.Error)
                                linkPreviewCard.imageFailed = true
                        }
                    }
                }

                PlainLabel {
                    visible: (linkPreviewCard.preview.siteName || "") !== ""
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    text: linkPreviewCard.preview.siteName || ""
                    color: root.accentColor
                    font.bold: true
                    font.letterSpacing: 0.5
                    font.pixelSize: Math.max(10, Math.round(11 * root.scaleFactor))
                }
                PlainLabel {
                    objectName: "linkPreviewTitle"
                    visible: (linkPreviewCard.preview.title || "") !== ""
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    text: linkPreviewCard.preview.title || ""
                    color: root.textColor
                    font.bold: true
                    font.pixelSize: Math.max(13, Math.round(15 * root.scaleFactor))
                    lineHeight: 1.15
                }
                PlainLabel {
                    objectName: "linkPreviewDescription"
                    visible: (linkPreviewCard.preview.description || "") !== ""
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    maximumLineCount: 3
                    elide: Text.ElideRight
                    text: linkPreviewCard.preview.description || ""
                    color: root.mutedColor
                    font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
                    lineHeight: 1.2
                }
                PlainLabel {
                    Layout.fillWidth: true
                    elide: Text.ElideMiddle
                    text: linkPreviewCard.preview.url || ""
                    color: root.mutedColor
                    font.pixelSize: Math.max(9, Math.round(10 * root.scaleFactor))
                }
            }

            MouseArea {
                anchors.fill: parent
                preventStealing: true
                cursorShape: Qt.PointingHandCursor
                onClicked: backend.openUrl(linkPreviewCard.preview.url || "")
            }
        }
    }

    Rectangle {
        objectName: "fileCard"
        Layout.fillWidth: true
        visible: (root.fileInfo.url || "") !== ""
        implicitHeight: fileColumn.implicitHeight + 20
        color: root.panelColor
        border.color: root.lineColor
        border.width: 1

        ColumnLayout {
            id: fileColumn
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 10
            spacing: 4

            Image {
                Layout.fillWidth: true
                visible: (root.fileInfo.image || "") !== ""
                Layout.preferredHeight: visible ? Math.round(180 * root.scaleFactor) : 0
                source: visible ? root.fileInfo.image : ""
                asynchronous: true
                cache: true
                fillMode: Image.PreserveAspectFit
                sourceSize.height: Math.max(360, Math.round(360 * root.scaleFactor))
            }
            PlainLabel {
                Layout.fillWidth: true
                elide: Text.ElideRight
                text: root.fileInfo.summary || root.fileInfo.alt || qsTr("File")
                color: root.accentColor
                font.bold: true
                font.pixelSize: Math.max(12, Math.round(13 * root.scaleFactor))
            }
            PlainLabel {
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                text: root.fileInfo.url || ""
                color: root.textColor
                font.pixelSize: Math.max(10, Math.round(11 * root.scaleFactor))
            }
            PlainLabel {
                Layout.fillWidth: true
                elide: Text.ElideRight
                visible: (root.fileInfo.mime || "") !== "" || (root.fileInfo.size || "") !== ""
                         || (root.fileInfo.hash || "") !== ""
                text: [root.fileInfo.mime || "", root.fileInfo.size || "",
                       root.fileInfo.hash || ""].filter(function(part) { return part !== "" }).join(" · ")
                color: root.mutedColor
                font.pixelSize: Math.max(9, Math.round(10 * root.scaleFactor))
            }
        }

        MouseArea {
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            onClicked: backend.openUrl(root.fileInfo.url || "")
        }
    }

    Repeater {
        model: root.mediaItems
        delegate: ColumnLayout {
            id: mediaDelegate

            property bool failed: false
            property bool videoStarted: false
            property bool videoError: false
            property string mediaUrl: modelData.url || ""
            property string mediaKind: modelData.kind || ""
            property string mediaAlt: modelData.alt || ""

            Layout.fillWidth: true
            spacing: Math.round(6 * root.scaleFactor)

            Rectangle {
                visible: mediaDelegate.mediaKind === "image" && !mediaDelegate.failed
                Layout.fillWidth: true
                Layout.preferredHeight: Math.round(260 * root.scaleFactor)
                color: root.panelColor
                border.color: root.lineColor
                border.width: 1

                Image {
                    id: mediaImage
                    anchors.fill: parent
                    anchors.margins: 1
                    source: mediaDelegate.mediaUrl
                    asynchronous: true
                    cache: true
                    fillMode: Image.PreserveAspectFit
                    sourceSize.width: Math.max(320, Math.round(720 * root.scaleFactor))
                    onStatusChanged: {
                        if (status === Image.Error)
                            mediaDelegate.failed = true
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: backend.openUrl(mediaDelegate.mediaUrl)
                }
                PlainLabel {
                    anchors.centerIn: parent
                    visible: mediaImage.status === Image.Loading
                    text: qsTr("Loading image…")
                    color: root.mutedColor
                    font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
                }
            }

            PlainLabel {
                visible: mediaDelegate.mediaKind === "image" && mediaDelegate.failed
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Couldn't load image")
                color: root.mutedColor
                font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
            }

            Rectangle {
                visible: mediaDelegate.mediaKind === "image" && mediaDelegate.failed
                Layout.fillWidth: true
                implicitHeight: failedLink.implicitHeight + 16
                color: root.panelColor
                border.color: root.lineColor
                border.width: 1

                PlainLabel {
                    id: failedLink
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    wrapMode: Text.WrapAnywhere
                    text: mediaDelegate.mediaUrl
                    color: root.accentColor
                    font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: backend.openUrl(mediaDelegate.mediaUrl)
                    }
                }
            }

            PlainLabel {
                visible: mediaDelegate.mediaAlt !== "" && mediaDelegate.mediaKind === "image"
                         && !mediaDelegate.failed
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: mediaDelegate.mediaAlt
                color: root.mutedColor
                font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
            }

            Rectangle {
                visible: mediaDelegate.mediaKind === "video"
                Layout.fillWidth: true
                Layout.preferredHeight: mediaDelegate.videoStarted
                                        ? Math.round(340 * root.scaleFactor)
                                        : Math.round(76 * root.scaleFactor)
                color: root.panelColor
                border.color: root.lineColor
                border.width: 1

                ColumnLayout {
                    visible: !mediaDelegate.videoStarted
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        PlainLabel {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            text: mediaDelegate.mediaAlt !== "" ? mediaDelegate.mediaAlt : qsTr("Video")
                            font.pixelSize: Math.max(12, Math.round(13 * root.scaleFactor))
                            font.bold: true
                        }
                        PanelButton {
                            objectName: "playVideoButton"
                            text: qsTr("Play video")
                            focusPolicy: Qt.NoFocus
                            onClicked: {
                                mediaDelegate.videoStarted = true
                                mediaDelegate.videoError = false
                            }
                        }
                        PanelButton {
                            text: qsTr("Open")
                            focusPolicy: Qt.NoFocus
                            onClicked: backend.openUrl(mediaDelegate.mediaUrl)
                        }
                    }
                    PlainLabel {
                        Layout.fillWidth: true
                        elide: Text.ElideMiddle
                        text: mediaDelegate.mediaUrl
                        color: root.mutedColor
                        font.pixelSize: Math.max(10, Math.round(11 * root.scaleFactor))
                    }
                }

                Loader {
                    id: videoLoader
                    objectName: "videoLoader"
                    anchors.fill: parent
                    active: mediaDelegate.videoStarted
                    visible: active && !mediaDelegate.videoError
                    sourceComponent: videoComponent
                }
                Component {
                    id: videoComponent
                    Item {
                        anchors.fill: parent

                        MediaPlayer {
                            id: player
                            source: mediaDelegate.mediaUrl
                            autoPlay: true
                            videoOutput: videoOut
                            audioOutput: audioOut
                            onErrorOccurred: function(error, errorString) {
                                mediaDelegate.videoError = true
                            }
                        }
                        VideoOutput {
                            id: videoOut
                            anchors.fill: parent
                            fillMode: VideoOutput.PreserveAspectFit
                        }
                        AudioOutput {
                            id: audioOut
                            volume: 0.8
                        }
                        RowLayout {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 8
                            spacing: 8

                            PanelButton {
                                text: player.playbackState === MediaPlayer.PlayingState ? qsTr("Pause") : qsTr("Play")
                                focusPolicy: Qt.NoFocus
                                onClicked: {
                                    if (player.playbackState === MediaPlayer.PlayingState)
                                        player.pause()
                                    else
                                        player.play()
                                }
                            }
                            Item { Layout.fillWidth: true }
                        }
                    }
                }
                PlainLabel {
                    anchors.centerIn: parent
                    visible: mediaDelegate.videoError
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    width: Math.min(parent.width - 24, 360)
                    text: qsTr("Couldn't play video")
                    color: root.mutedColor
                    font.pixelSize: Math.max(11, Math.round(12 * root.scaleFactor))
                }
            }
        }
    }
}
