import QtQuick
import QtQml
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 1080
    height: 740
    minimumWidth: 760
    minimumHeight: 540
    visible: true
    title: "Qtnostr"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    // 0: feed and selected note, 1: the selected note full screen.
    property int mode: 0
    readonly property bool anyDialog: composeDialog.opened || identityDialog.opened
                                      || relaysDialog.opened || discardDialog.opened
                                      || identityConfirmDialog.opened || quitDialog.opened
    readonly property bool singleKeys: !anyDialog && !help.opened
    readonly property var selected: backend.selectedNote
    readonly property bool composeDirty: composeField.text.trim().length > 0

    onClosing: function(close) {
        if (backend.publishing) {
            close.accepted = false
            quitDialog.open()
        } else if (win.composeDirty) {
            close.accepted = false
            if (!discardDialog.opened)
                composeDialog.reject()
        }
    }

    function formatTime(seconds, language) {
        var locale = Qt.locale(language)
        var then = new Date(seconds * 1000)
        var now = new Date()
        var diff = Math.floor((now.getTime() - then.getTime()) / 1000)
        if (diff < 60)
            return qsTr("just now")
        if (diff < 3600)
            return qsTr("%Ln min ago", "", Math.floor(diff / 60))
        if (diff < 86400)
            return qsTr("%Ln h ago", "", Math.floor(diff / 3600))
        if (diff < 86400 * 7)
            return qsTr("%Ln d ago", "", Math.floor(diff / 86400))
        return then.toLocaleDateString(locale, Locale.ShortFormat)
    }

    function openCompose() {
        if (!backend.canPublish) {
            openIdentity()
            return
        }
        composeDialog.open()
    }

    function openIdentity() {
        backend.clearError()
        identityDialog.open()
    }

    function openRelays() {
        backend.clearError()
        relaysDialog.open()
    }

    function requestQuit() {
        if (backend.publishing)
            quitDialog.open()
        else
            Qt.quit()
    }

    Shortcut { sequence: "?"; enabled: !win.anyDialog; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: win.singleKeys; onActivated: win.requestQuit() }
    Shortcut { sequence: "Space"; enabled: win.singleKeys; onActivated: win.openCompose() }
    Shortcut { sequence: "N"; enabled: win.singleKeys; onActivated: win.openCompose() }
    Shortcut { sequence: "Up"; enabled: win.singleKeys; onActivated: backend.selectRelative(-1) }
    Shortcut { sequence: "Down"; enabled: win.singleKeys; onActivated: backend.selectRelative(1) }
    Shortcut { sequence: "K"; enabled: win.singleKeys; onActivated: backend.selectRelative(-1) }
    Shortcut { sequence: "J"; enabled: win.singleKeys; onActivated: backend.selectRelative(1) }
    Shortcut { sequence: "Home"; enabled: win.singleKeys; onActivated: backend.selectIndex(0) }
    Shortcut { sequence: "End"; enabled: win.singleKeys; onActivated: backend.selectIndex(backend.noteCount - 1) }
    Shortcut { sequence: "Return"; enabled: win.singleKeys && backend.noteCount > 0; onActivated: win.mode = win.mode === 0 ? 1 : 0 }
    Shortcut { sequence: "Escape"; enabled: !win.anyDialog && !help.opened && win.mode === 1; onActivated: win.mode = 0 }
    Shortcut { sequence: "Escape"; enabled: win.singleKeys && win.mode === 0 && backend.error !== ""; onActivated: backend.clearError() }
    Shortcut { sequence: "F"; enabled: win.singleKeys && backend.noteCount > 0; onActivated: backend.toggleFollow() }
    Shortcut { sequence: "T"; enabled: win.singleKeys && backend.hasIdentity; onActivated: backend.publicMode ? backend.leavePublic() : backend.browsePublic() }
    Shortcut { sequence: "R"; enabled: win.singleKeys; onActivated: win.openRelays() }
    Shortcut { sequence: "I"; enabled: win.singleKeys; onActivated: win.openIdentity() }
    Shortcut { sequence: "C"; enabled: win.singleKeys && backend.noteCount > 0; onActivated: backend.copyText(win.selected.content || "") }
    Shortcut { sequence: "Ctrl+Return"; enabled: composeDialog.opened; onActivated: composeDialog.tryPublish() }

    Connections {
        target: backend
        function onSelectionChanged() {
            detailFlick.contentY = 0
            readingFlick.contentY = 0
            if (backend.selectedIndex >= 0)
                noteList.positionViewAtIndex(backend.selectedIndex, ListView.Contain)
        }
        function onPublishFinished(ok, error) {
            if (ok && composeDialog.opened) {
                composeField.text = ""
                composeDialog.close()
            }
        }
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Header: mode, relays, identity.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 52
                color: theme.colors.lighter_background || theme.background

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 20
                    spacing: 14

                    Label {
                        text: "Qtnostr"
                        font.pixelSize: 18
                        font.bold: true
                        color: theme.accent
                    }

                    Rectangle {
                        Layout.preferredHeight: 24
                        Layout.preferredWidth: modeLabel.implicitWidth + 16
                        radius: Math.min(4, theme.radius)
                        color: theme.colors.selection || theme.colors.muted

                        Label {
                            id: modeLabel
                            anchors.centerIn: parent
                            font.pixelSize: 12
                            text: backend.publicMode || !backend.hasIdentity ? qsTr("Public timeline") : qsTr("Following")
                            color: theme.foreground
                        }
                    }

                    Item { Layout.fillWidth: true }

                    Item {
                        visible: !demo
                        Layout.preferredWidth: relayChip.implicitWidth
                        Layout.preferredHeight: 24

                        RowLayout {
                            id: relayChip
                            anchors.centerIn: parent
                            spacing: 8

                            Rectangle {
                                Layout.preferredWidth: 8
                                Layout.preferredHeight: 8
                                radius: 4
                                color: backend.connectedRelays > 0 ? theme.colors.green : theme.colors.muted
                            }
                            Label {
                                font.pixelSize: 12
                                color: theme.colors.muted || theme.foreground
                                text: qsTr("%1/%2 relays").arg(backend.connectedRelays).arg(backend.relayCount)
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: win.openRelays()
                        }
                    }

                    Label {
                        font.pixelSize: 13
                        color: backend.hasIdentity ? theme.foreground : (theme.colors.muted || theme.foreground)
                        text: backend.hasIdentity ? qsTr("You: %1").arg(backend.displayName) : qsTr("No identity")

                        MouseArea {
                            anchors.fill: parent
                            onClicked: win.openIdentity()
                        }
                    }
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: theme.colors.selection || theme.colors.muted
                }
            }

            // An error stays in the window until dismissed or replaced.
            Rectangle {
                visible: backend.error !== "" && !win.anyDialog
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? 36 : 0
                color: theme.background
                border.color: theme.colors.red
                border.width: 1

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 12
                    spacing: 10

                    Label {
                        objectName: "errorText"
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        text: backend.error
                        color: theme.colors.red
                        font.pixelSize: 13
                    }
                    ToolButton {
                        objectName: "dismissError"
                        text: "×"
                        font.pixelSize: 16
                        Material.roundedScale: theme.radius
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.clearError()
                    }
                }
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: win.mode

                // Feed on the left, the selected note on the right.
                Item {
                    RowLayout {
                        anchors.fill: parent
                        spacing: 0

                        Rectangle {
                            Layout.preferredWidth: 340
                            Layout.fillHeight: true
                            color: theme.colors.lighter_background || theme.background

                            ListView {
                                id: noteList
                                objectName: "noteList"
                                anchors.fill: parent
                                anchors.margins: 8
                                clip: true
                                model: backend.notes
                                currentIndex: backend.selectedIndex
                                spacing: 2

                                delegate: Rectangle {
                                    id: noteDelegate
                                    required property int index
                                    required property var modelData
                                    width: ListView.view.width
                                    height: 92
                                    radius: Math.min(4, theme.radius)
                                    color: index === backend.selectedIndex ? (theme.colors.selection || theme.colors.muted) : "transparent"

                                    ColumnLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 12
                                        anchors.rightMargin: 12
                                        anchors.topMargin: 10
                                        anchors.bottomMargin: 10
                                        spacing: 4

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 8

                                            Label {
                                                Layout.fillWidth: true
                                                elide: Text.ElideRight
                                                text: modelData.author
                                                font.bold: true
                                                font.pixelSize: 13
                                            }
                                            Label {
                                                text: win.formatTime(modelData.createdAt, translator.language)
                                                color: theme.colors.muted || theme.foreground
                                                font.pixelSize: 11
                                            }
                                        }

                                        Label {
                                            Layout.fillWidth: true
                                            text: modelData.content
                                            wrapMode: Text.WordWrap
                                            maximumLineCount: 2
                                            elide: Text.ElideRight
                                            font.pixelSize: 13
                                            color: theme.foreground
                                        }
                                    }

                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: backend.selectIndex(index)
                                        onDoubleClicked: {
                                            backend.selectIndex(index)
                                            win.mode = 1
                                        }
                                    }
                                }
                            }

                            ColumnLayout {
                                anchors.centerIn: parent
                                width: parent.width - 48
                                spacing: 6
                                visible: backend.noteCount === 0

                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    text: backend.loading ? qsTr("Loading notes…") : qsTr("No notes yet")
                                    color: theme.colors.muted || theme.foreground
                                    font.pixelSize: 15
                                }
                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.WordWrap
                                    visible: !backend.loading
                                    text: qsTr("Press Space to write a note, or browse the public timeline.")
                                    color: theme.colors.muted || theme.foreground
                                    font.pixelSize: 12
                                }
                            }

                            Rectangle {
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.bottom: parent.bottom
                                width: 1
                                color: theme.colors.selection || theme.colors.muted
                            }
                        }

                        // The selected note.
                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true

                            Flickable {
                                id: detailFlick
                                visible: backend.noteCount > 0
                                anchors.fill: parent
                                contentWidth: width
                                contentHeight: detailColumn.implicitHeight + 64
                                clip: true

                                ColumnLayout {
                                    id: detailColumn
                                    x: 32
                                    y: 28
                                    width: detailFlick.width - 64
                                    spacing: 14

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 14

                                        Rectangle {
                                            Layout.preferredWidth: 48
                                            Layout.preferredHeight: 48
                                            radius: 24
                                            color: win.selected.own ? theme.accent : (theme.colors.selection || theme.colors.muted)

                                            Label {
                                                anchors.centerIn: parent
                                                text: win.selected.initial || "?"
                                                font.pixelSize: 20
                                                font.bold: true
                                                color: win.selected.own ? theme.accentForeground : theme.foreground
                                            }
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2

                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 10

                                                Label {
                                                    Layout.fillWidth: true
                                                    elide: Text.ElideRight
                                                    text: win.selected.author || ""
                                                    font.pixelSize: 18
                                                    font.bold: true
                                                }
                                                Label {
                                                    text: win.selected.createdAt ? win.formatTime(win.selected.createdAt, translator.language) : ""
                                                    color: theme.colors.muted || theme.foreground
                                                    font.pixelSize: 12
                                                }
                                            }

                                            Label {
                                                text: backend.shortKey(backend.npubFor(win.selected.pubkey || ""))
                                                color: theme.colors.muted || theme.foreground
                                                font.pixelSize: 12

                                                MouseArea {
                                                    anchors.fill: parent
                                                    onClicked: backend.copyText(backend.npubFor(win.selected.pubkey || ""))
                                                }
                                            }
                                        }

                                        Button {
                                            id: followButton
                                            objectName: "followButton"
                                            visible: !win.selected.own
                                            text: win.selected.followed ? qsTr("Following") : qsTr("Follow")
                                            highlighted: !win.selected.followed
                                            Material.roundedScale: theme.radius
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.toggleFollow()
                                            contentItem: Label {
                                                text: followButton.text
                                                font: followButton.font
                                                color: followButton.highlighted ? theme.accentForeground : theme.foreground
                                                horizontalAlignment: Text.AlignHCenter
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                        }
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        text: win.selected.content || ""
                                        wrapMode: Text.Wrap
                                        textFormat: Text.PlainText
                                        font.pixelSize: 17
                                        lineHeight: 1.3
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        visible: win.selected.replyTo !== undefined && win.selected.replyTo.length > 0
                                        text: win.selected.replyTo !== undefined && win.selected.replyTo.length > 0
                                              ? qsTr("Reply to %1").arg(backend.shortKey(backend.noteFor(win.selected.replyTo[0])))
                                              : ""
                                        color: theme.colors.muted || theme.foreground
                                        font.pixelSize: 12
                                    }

                                    Rectangle {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: 1
                                        color: theme.colors.selection || theme.colors.muted
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 12

                                        Label {
                                            Layout.fillWidth: true
                                            elide: Text.ElideRight
                                            text: qsTr("Note ID: %1").arg(backend.shortKey(backend.noteFor(win.selected.id || "")))
                                            color: theme.colors.muted || theme.foreground
                                            font.pixelSize: 12
                                        }
                                        Button {
                                            id: copyButton
                                            objectName: "copyButton"
                                            text: qsTr("Copy")
                                            Material.roundedScale: theme.radius
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.copyText(win.selected.content || "")
                                            contentItem: Label {
                                                text: copyButton.text
                                                font: copyButton.font
                                                color: theme.foreground
                                                horizontalAlignment: Text.AlignHCenter
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                        }
                                    }

                                    Item { Layout.fillHeight: true }
                                }
                            }

                            // Welcome and empty state.
                            ColumnLayout {
                                anchors.centerIn: parent
                                width: Math.min(520, parent.width - 64)
                                spacing: 14
                                visible: backend.noteCount === 0

                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.Wrap
                                    text: backend.loading ? qsTr("Loading notes…")
                                          : backend.hasIdentity ? qsTr("Your feed is quiet") : qsTr("Welcome to Qtnostr")
                                    font.pixelSize: 26
                                    font.bold: true
                                }

                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.Wrap
                                    text: backend.loading
                                          ? qsTr("Fetching notes from relays…")
                                          : backend.hasIdentity
                                            ? qsTr("Follow people you want to hear from, or browse the public timeline.")
                                            : qsTr("Read and write on Nostr from the keyboard. Create an identity, or browse the public timeline first.")
                                    color: theme.colors.muted || theme.foreground
                                    font.pixelSize: 14
                                    lineHeight: 1.3
                                }

                                RowLayout {
                                    Layout.alignment: Qt.AlignHCenter
                                    spacing: 10

                                    Button {
                                        id: createButton
                                        objectName: "createIdentityButton"
                                        visible: !backend.hasIdentity
                                        text: qsTr("Create identity")
                                        highlighted: true
                                        Material.roundedScale: theme.radius
                                        focusPolicy: Qt.NoFocus
                                        onClicked: {
                                            if (backend.generateIdentity())
                                                win.openIdentity()
                                        }
                                        contentItem: Label {
                                            text: createButton.text
                                            font: createButton.font
                                            color: theme.accentForeground
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }
                                    Button {
                                        id: importButton
                                        objectName: "importKeyButton"
                                        visible: !backend.hasIdentity
                                        text: qsTr("Import key")
                                        Material.roundedScale: theme.radius
                                        focusPolicy: Qt.NoFocus
                                        onClicked: win.openIdentity()
                                        contentItem: Label {
                                            text: importButton.text
                                            font: importButton.font
                                            color: theme.foreground
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }
                                    Button {
                                        id: publicButton
                                        objectName: "browsePublicButton"
                                        visible: !backend.publicMode
                                        text: qsTr("Browse public")
                                        Material.roundedScale: theme.radius
                                        focusPolicy: Qt.NoFocus
                                        onClicked: backend.browsePublic()
                                        contentItem: Label {
                                            text: publicButton.text
                                            font: publicButton.font
                                            color: theme.foreground
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Full-screen reading.
                Item {
                    Flickable {
                        id: readingFlick
                        anchors.fill: parent
                        contentWidth: width
                        contentHeight: readingColumn.implicitHeight + 96
                        clip: true

                        ColumnLayout {
                            id: readingColumn
                            x: (readingFlick.width - width) / 2
                            y: 48
                            width: Math.min(760, readingFlick.width - 96)
                            spacing: 18

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 12

                                Label {
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    text: win.selected.author || ""
                                    font.pixelSize: 20
                                    font.bold: true
                                }
                                Label {
                                    text: win.selected.createdAt ? win.formatTime(win.selected.createdAt, translator.language) : ""
                                    color: theme.colors.muted || theme.foreground
                                    font.pixelSize: 13
                                }
                                Label {
                                    text: qsTr("Esc")
                                    color: theme.colors.muted || theme.foreground
                                    font.pixelSize: 12
                                }
                            }

                            Label {
                                Layout.fillWidth: true
                                visible: backend.noteCount > 0
                                text: win.selected.content || ""
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                                font.pixelSize: 24
                                lineHeight: 1.35
                            }

                            Label {
                                Layout.fillWidth: true
                                visible: backend.noteCount === 0
                                horizontalAlignment: Text.AlignHCenter
                                text: qsTr("Nothing to read yet")
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 18
                            }
                        }
                    }
                }
            }

            // Footer: status, note count, relays.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 30
                color: theme.colors.lighter_background || theme.background

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 1
                    color: theme.colors.selection || theme.colors.muted
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 20
                    spacing: 10

                    Label {
                        objectName: "statusText"
                        font.pixelSize: 12
                        color: (backend.publishing || backend.loading || backend.statusText !== "") ? theme.accent
                                                                                                      : (theme.colors.muted || theme.foreground)
                        text: backend.publishing ? qsTr("Publishing…")
                              : backend.loading ? qsTr("Loading…")
                              : backend.statusText
                    }

                    Item { Layout.fillWidth: true }

                    Label {
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("%Ln notes", "", backend.noteCount)
                    }
                    Label {
                        visible: !demo
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: "·"
                    }
                    Label {
                        visible: !demo
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("%1/%2 relays").arg(backend.connectedRelays).arg(backend.relayCount)
                    }
                }
            }
        }
    }

    // Compose a note. The draft lives in the field until it is published or
    // explicitly discarded.
    Dialog {
        id: composeDialog
        objectName: "composeDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        closePolicy: backend.publishing ? Popup.NoAutoClose : Popup.CloseOnEscape
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.colors.muted
            radius: theme.radius
        }
        onOpened: {
            backend.clearError()
            composeField.forceActiveFocus()
        }
        onRejected: {
            if (win.composeDirty)
                discardDialog.open()
        }

        function tryPublish() {
            if (backend.publishing || !win.composeDirty)
                return
            backend.publishNote(composeField.text)
        }

        ColumnLayout {
            implicitWidth: 560
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("New note")
                font.pixelSize: 18
                font.bold: true
            }

            TextArea {
                id: composeField
                objectName: "composeField"
                Layout.fillWidth: true
                implicitHeight: 180
                placeholderText: qsTr("What's on your mind?")
                placeholderTextColor: theme.colors.muted || theme.foreground
                color: theme.foreground
                font.pixelSize: 15
                wrapMode: TextEdit.Wrap
                selectByMouse: true
                readOnly: backend.publishing
                background: Rectangle {
                    color: theme.background
                    border.color: composeField.activeFocus ? theme.accent : (theme.colors.selection || theme.colors.muted)
                    radius: Math.min(4, theme.radius)
                }
                onTextChanged: {
                    if (backend.error !== "")
                        backend.clearError()
                }
            }

            Label {
                Layout.fillWidth: true
                visible: backend.publishing
                text: qsTr("Publishing…")
                color: theme.accent
                font.pixelSize: 12
            }

            Label {
                Layout.fillWidth: true
                visible: backend.error !== "" && !backend.publishing
                text: backend.error
                color: theme.colors.red
                wrapMode: Text.Wrap
                font.pixelSize: 12
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: cancelComposeButton
                    objectName: "cancelComposeButton"
                    text: qsTr("Cancel")
                    enabled: !backend.publishing
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: composeDialog.reject()
                    contentItem: Label {
                        text: cancelComposeButton.text
                        font: cancelComposeButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
                Button {
                    id: publishButton
                    objectName: "publishButton"
                    text: backend.publishing ? qsTr("Publishing…") : qsTr("Publish")
                    highlighted: true
                    enabled: !backend.publishing && win.composeDirty
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: composeDialog.tryPublish()
                    contentItem: Label {
                        text: publishButton.text
                        font: publishButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    Dialog {
        id: discardDialog
        objectName: "discardDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        closePolicy: Popup.CloseOnEscape
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.colors.muted
            radius: theme.radius
        }
        onOpened: keepWritingButton.forceActiveFocus()
        onRejected: {
            // Dismissing keeps the draft: re-open the editor with it.
            Qt.callLater(function() {
                composeDialog.open()
            })
        }

        ColumnLayout {
            implicitWidth: 380
            spacing: 14
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("Discard this note?")
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Your note hasn't been published. Discard it?")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 13
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: keepWritingButton
                    objectName: "keepWritingButton"
                    text: qsTr("Keep writing")
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.TabFocus
                    onClicked: discardDialog.reject()
                    contentItem: Label {
                        text: keepWritingButton.text
                        font: keepWritingButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
                Button {
                    id: discardButton
                    objectName: "discardButton"
                    text: qsTr("Discard")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.TabFocus
                    onClicked: {
                        composeField.text = ""
                        discardDialog.accept()
                    }
                    contentItem: Label {
                        text: discardButton.text
                        font: discardButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    Dialog {
        id: identityDialog
        objectName: "identityDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        closePolicy: Popup.CloseOnEscape
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.colors.muted
            radius: theme.radius
        }
        property bool revealSecret: false
        onOpened: {
            backend.clearError()
            revealSecret = false
            importField.forceActiveFocus()
        }

        ColumnLayout {
            implicitWidth: 600
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("Identity")
                font.pixelSize: 18
                font.bold: true
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: backend.hasIdentity

                Label {
                    Layout.fillWidth: true
                    text: backend.displayName
                    font.pixelSize: 16
                    font.bold: true
                }

                Label {
                    text: qsTr("Public key (npub)")
                    color: theme.colors.muted || theme.foreground
                    font.pixelSize: 12
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    TextField {
                        objectName: "npubField"
                        Layout.fillWidth: true
                        readOnly: true
                        selectByMouse: true
                        text: backend.npub
                        font.pixelSize: 11
                        Material.roundedScale: theme.radius
                    }
                    Button {
                        id: copyNpubButton
                        objectName: "copyNpubButton"
                        text: qsTr("Copy")
                        Material.roundedScale: theme.radius
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.copyText(backend.npub)
                        contentItem: Label {
                            text: copyNpubButton.text
                            font: copyNpubButton.font
                            color: theme.foreground
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    visible: backend.canPublish

                    Label {
                        text: qsTr("Secret key (nsec)")
                        color: theme.colors.muted || theme.foreground
                        font.pixelSize: 12
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        TextField {
                            objectName: "nsecField"
                            Layout.fillWidth: true
                            readOnly: true
                            selectByMouse: true
                            text: identityDialog.revealSecret ? backend.nsec : "••••••••••••••••••••••••••••••"
                            font.pixelSize: 11
                            Material.roundedScale: theme.radius
                        }
                        Button {
                            id: revealButton
                            text: identityDialog.revealSecret ? qsTr("Hide") : qsTr("Show")
                            Material.roundedScale: theme.radius
                            focusPolicy: Qt.NoFocus
                            onClicked: identityDialog.revealSecret = !identityDialog.revealSecret
                            contentItem: Label {
                                text: revealButton.text
                                font: revealButton.font
                                color: theme.foreground
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                        Button {
                            id: copyNsecButton
                            objectName: "copyNsecButton"
                            text: qsTr("Copy")
                            Material.roundedScale: theme.radius
                            focusPolicy: Qt.NoFocus
                            onClicked: backend.copyText(backend.nsec)
                            contentItem: Label {
                                text: copyNsecButton.text
                                font: copyNsecButton.font
                                color: theme.foreground
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                    }
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: backend.readOnly
                    text: qsTr("This is a public key only. Import your nsec key to publish notes and follow people.")
                    color: theme.accent
                    font.pixelSize: 12
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Your secret key is stored only on this computer. Back it up somewhere safe.")
                    color: theme.colors.muted || theme.foreground
                    font.pixelSize: 12
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: !backend.hasIdentity
                text: qsTr("No identity yet. Create one to write notes, or import a key you already have.")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 13
            }

            Label {
                text: qsTr("Import a key")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 12
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                TextField {
                    id: importField
                    objectName: "importField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("nsec1… or npub1…")
                    font.pixelSize: 12
                    Material.roundedScale: theme.radius
                    onAccepted: identityDialog.tryImport()
                }
                Button {
                    id: importKeyButton
                    objectName: "importButton"
                    text: qsTr("Import")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: identityDialog.tryImport()
                    contentItem: Label {
                        text: importKeyButton.text
                        font: importKeyButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: backend.error !== ""
                text: backend.error
                color: theme.colors.red
                wrapMode: Text.Wrap
                font.pixelSize: 12
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Button {
                    id: newIdentityButton
                    objectName: "newIdentityButton"
                    visible: backend.hasIdentity
                    text: qsTr("New identity")
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: identityConfirmDialog.ask("new")
                    contentItem: Label {
                        text: newIdentityButton.text
                        font: newIdentityButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
                Button {
                    id: logoutButton
                    objectName: "logoutButton"
                    visible: backend.hasIdentity
                    text: qsTr("Log out")
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: identityConfirmDialog.ask("logout")
                    contentItem: Label {
                        text: logoutButton.text
                        font: logoutButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
                Item { Layout.fillWidth: true }
                Button {
                    id: closeIdentityButton
                    objectName: "closeIdentityButton"
                    text: qsTr("Close")
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: identityDialog.close()
                    contentItem: Label {
                        text: closeIdentityButton.text
                        font: closeIdentityButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }

        function tryImport() {
            if (backend.importIdentity(importField.text)) {
                importField.text = ""
                identityDialog.close()
            }
        }
    }

    Dialog {
        id: identityConfirmDialog
        objectName: "identityConfirmDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        closePolicy: Popup.CloseOnEscape
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.colors.muted
            radius: theme.radius
        }
        property string action: "new"
        function ask(what) {
            action = what
            open()
        }
        onOpened: cancelIdentityButton.forceActiveFocus()

        ColumnLayout {
            implicitWidth: 420
            spacing: 14
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: identityConfirmDialog.action === "new" ? qsTr("Replace your identity?") : qsTr("Log out?")
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: identityConfirmDialog.action === "new"
                      ? qsTr("This computer only holds your current secret key. If you haven't backed up its nsec key, it will be lost.")
                      : qsTr("Make sure you have copied your nsec key first. Logging out removes the identity from this computer.")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 13
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: cancelIdentityButton
                    objectName: "cancelIdentityButton"
                    text: qsTr("Cancel")
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.TabFocus
                    onClicked: identityConfirmDialog.reject()
                    contentItem: Label {
                        text: cancelIdentityButton.text
                        font: cancelIdentityButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
                Button {
                    id: confirmIdentityButton
                    objectName: "confirmIdentityButton"
                    text: identityConfirmDialog.action === "new" ? qsTr("Replace") : qsTr("Log out")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.TabFocus
                    onClicked: {
                        if (identityConfirmDialog.action === "new") {
                            if (backend.generateIdentity())
                                identityDialog.close()
                        } else if (identityConfirmDialog.action === "logout") {
                            backend.logout()
                            identityDialog.close()
                        }
                        identityConfirmDialog.accept()
                    }
                    contentItem: Label {
                        text: confirmIdentityButton.text
                        font: confirmIdentityButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    Dialog {
        id: relaysDialog
        objectName: "relaysDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        closePolicy: Popup.CloseOnEscape
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.colors.muted
            radius: theme.radius
        }
        onOpened: {
            backend.clearError()
            relayField.forceActiveFocus()
        }

        function tryAdd() {
            if (backend.addRelay(relayField.text))
                relayField.text = ""
        }

        ColumnLayout {
            implicitWidth: 520
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("Relays")
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Notes are read from and published to these relays.")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 13
            }

            ListView {
                id: relayList
                objectName: "relayList"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(240, Math.max(44, backend.relays.length * 40))
                clip: true
                model: backend.relays
                spacing: 2

                delegate: Rectangle {
                    required property var modelData
                    width: ListView.view.width
                    height: 40
                    radius: Math.min(4, theme.radius)
                    color: "transparent"

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 4
                        anchors.rightMargin: 4
                        spacing: 10

                        Rectangle {
                            Layout.preferredWidth: 8
                            Layout.preferredHeight: 8
                            radius: 4
                            color: modelData.connected ? theme.colors.green : theme.colors.muted
                        }
                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            text: modelData.url
                            font.pixelSize: 13
                        }
                        Label {
                            text: modelData.connected ? qsTr("connected") : qsTr("offline")
                            color: theme.colors.muted || theme.foreground
                            font.pixelSize: 12
                        }
                        ToolButton {
                            text: "×"
                            font.pixelSize: 16
                            Material.roundedScale: theme.radius
                            focusPolicy: Qt.NoFocus
                            onClicked: backend.removeRelay(modelData.url)
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                TextField {
                    id: relayField
                    objectName: "relayField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("wss://relay.example.com")
                    font.pixelSize: 12
                    Material.roundedScale: theme.radius
                    onAccepted: relaysDialog.tryAdd()
                }
                Button {
                    id: addRelayButton
                    objectName: "addRelayButton"
                    text: qsTr("Add")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: relaysDialog.tryAdd()
                    contentItem: Label {
                        text: addRelayButton.text
                        font: addRelayButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: backend.error !== ""
                text: backend.error
                color: theme.colors.red
                wrapMode: Text.Wrap
                font.pixelSize: 12
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: closeRelaysButton
                    objectName: "closeRelaysButton"
                    text: qsTr("Close")
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.NoFocus
                    onClicked: relaysDialog.close()
                    contentItem: Label {
                        text: closeRelaysButton.text
                        font: closeRelaysButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    Dialog {
        id: quitDialog
        objectName: "quitDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        closePolicy: Popup.CloseOnEscape
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.colors.muted
            radius: theme.radius
        }
        onOpened: cancelQuitButton.forceActiveFocus()

        ColumnLayout {
            implicitWidth: 420
            spacing: 14
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("Quit while publishing?")
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("A note is still being sent to the relays. If you quit now it may not arrive.")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 13
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }

                Button {
                    id: cancelQuitButton
                    objectName: "cancelQuitButton"
                    text: qsTr("Wait")
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.TabFocus
                    onClicked: quitDialog.reject()
                    contentItem: Label {
                        text: cancelQuitButton.text
                        font: cancelQuitButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
                Button {
                    id: confirmQuitButton
                    objectName: "confirmQuitButton"
                    text: qsTr("Quit anyway")
                    highlighted: true
                    Material.roundedScale: theme.radius
                    focusPolicy: Qt.TabFocus
                    onClicked: Qt.quit()
                    contentItem: Label {
                        text: confirmQuitButton.text
                        font: confirmQuitButton.font
                        color: theme.accentForeground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.colors.muted
            radius: theme.radius
        }

        ColumnLayout {
            implicitWidth: 520
            spacing: 10
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.fillWidth: true
                text: qsTr("Keyboard shortcuts")
                font.pixelSize: 18
                font.bold: true
            }

            Repeater {
                model: [
                    { keys: "Space / N", action: qsTr("Write a new note") },
                    { keys: "Up / Down / K / J", action: qsTr("Move through the notes") },
                    { keys: "Home / End", action: qsTr("Jump to the first or last note") },
                    { keys: "Return", action: qsTr("Read the selected note full screen") },
                    { keys: "F", action: qsTr("Follow or unfollow the author") },
                    { keys: "T", action: qsTr("Switch between your feed and the public timeline") },
                    { keys: "C", action: qsTr("Copy the selected note's text") },
                    { keys: "R", action: qsTr("Manage relays") },
                    { keys: "I", action: qsTr("Identity and keys") },
                    { keys: "Ctrl+Return", action: qsTr("Publish the note from the editor") },
                    { keys: "Esc", action: qsTr("Close a dialog, dismiss an error, or leave full-screen reading") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 20

                    Label {
                        Layout.preferredWidth: 132
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                        font.pixelSize: 13
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: modelData.action
                        font.pixelSize: 13
                    }
                }
            }
        }
    }
}
