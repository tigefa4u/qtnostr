import QtQuick
import QtQml
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "Theme.js" as Theme

ApplicationWindow {
    id: win
    width: 1080
    height: 740
    minimumWidth: 760
    minimumHeight: 540
    visible: true
    title: "Qtnostr"
    flags: Qt.Window | Qt.FramelessWindowHint
    color: bg

    // Monochrome palette and type scale from omarchy-task-manager: every
    // surface derives from the theme's background, foreground, and accent.
    readonly property color bg: theme.background
    readonly property color fg: theme.foreground
    readonly property color accentColor: theme.accent
    readonly property color panel: Qt.tint(bg, Qt.rgba(fg.r, fg.g, fg.b, 0.045))
    readonly property color line: Qt.tint(bg, Qt.rgba(fg.r, fg.g, fg.b, 0.14))
    readonly property color muted: Qt.tint(bg, Qt.rgba(fg.r, fg.g, fg.b, 0.65))
    readonly property color selectedBg: Qt.tint(bg, Qt.rgba(accentColor.r, accentColor.g, accentColor.b, 0.15))
    property var tokens: theme.tokens ? theme.tokens : ({})
    property real baseSize: Theme.number(tokens, "font.base-size", 12, 8, 32)
    property real layoutScale: Math.max(1, fontSize("body", 12) / 12)
    readonly property real feedWidth: Math.min(Math.round(340 * layoutScale), Math.round(width * 0.45))
    readonly property int scrollGutter: 12
    readonly property int dialogPadding: Math.round(24 * layoutScale)
    readonly property real dialogMaxWidth: Math.max(240, width - 2 * dialogPadding - 40)
    readonly property real dialogMaxHeight: Math.max(160, height - 2 * dialogPadding - 40)
    function fontSize(name, fallback) {
        return Theme.number(tokens, "font." + name, fallback * baseSize / 12, 8, 48)
    }

    onActiveFocusItemChanged: Qt.callLater(win.ensureFocusVisible)

    // Dialogs live in height-bounded Flickables; keep keyboard focus visible.
    function scrollIntoView(item) {
        if (!item)
            return
        var flick = item.parent
        while (flick && !(flick.contentHeight !== undefined && flick.contentY !== undefined
                          && flick.contentItem !== undefined && flick.height > 0))
            flick = flick.parent
        if (!flick)
            return
        var y = item.mapToItem(flick.contentItem, 0, 0).y
        var margin = Math.round(12 * win.layoutScale)
        var maxY = Math.max(0, flick.contentHeight - flick.height)
        if (item.height + margin * 2 >= flick.height) {
            // Taller than the viewport: keep its top and the caret's first line visible.
            flick.contentY = Math.max(0, Math.min(maxY, y - margin))
        } else if (y - margin < flick.contentY) {
            flick.contentY = Math.max(0, Math.min(maxY, y - margin))
        } else if (y + item.height + margin > flick.contentY + flick.height) {
            flick.contentY = Math.max(0, Math.min(maxY, y + item.height + margin - flick.height))
        }
    }
    function scrollFlickable(flick, delta) {
        if (!flick)
            return
        var maxY = Math.max(0, flick.contentHeight - flick.height)
        flick.contentY = Math.max(0, Math.min(maxY, flick.contentY + delta))
    }
    function handleScrollKeys(flick, event, arrows) {
        var step = Math.round(44 * win.layoutScale)
        var page = Math.max(step * 2, flick.height - step)
        if (event.key === Qt.Key_PageUp)
            scrollFlickable(flick, -page)
        else if (event.key === Qt.Key_PageDown)
            scrollFlickable(flick, page)
        else if (arrows && event.key === Qt.Key_Up)
            scrollFlickable(flick, -step)
        else if (arrows && event.key === Qt.Key_Down)
            scrollFlickable(flick, step)
        else if (arrows && event.key === Qt.Key_Home)
            scrollFlickable(flick, -flick.contentHeight)
        else if (arrows && event.key === Qt.Key_End)
            scrollFlickable(flick, flick.contentHeight)
        else
            return
        event.accepted = true
    }
    function ensureFocusVisible() {
        scrollIntoView(win.activeFocusItem)
    }
    function ensureDialogVisible() {
        ensureFocusVisible()
        ensureErrorVisible()
    }
    function ensureErrorVisible() {
        if (composeDialog.opened && composeError.visible)
            scrollIntoView(composeError)
        if (identityDialog.opened && identityError.visible)
            scrollIntoView(identityError)
        if (relaysDialog.opened && relaysError.visible)
            scrollIntoView(relaysError)
    }

    palette.window: bg
    palette.windowText: fg
    palette.base: panel
    palette.text: fg
    palette.button: panel
    palette.buttonText: fg
    palette.highlight: accentColor
    palette.highlightedText: bg
    palette.mid: line
    palette.placeholderText: muted
    font.family: "monospace"
    font.pixelSize: fontSize("body", 12)

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    // 0: feed and selected note, 1: the selected note full screen.
    property int mode: 0
    readonly property bool anyDialog: composeDialog.opened || identityDialog.opened
                                      || relaysDialog.opened || discardDialog.opened
                                      || identityConfirmDialog.opened || quitDialog.opened
                                      || profileDialog.opened || searchDialog.opened
                                      || reportDialog.opened
    readonly property bool singleKeys: !anyDialog && !help.opened
    readonly property var selected: backend.selectedNote
    readonly property bool composeDirty: composeField.text.trim().length > 0
                                      || composeSubject.text.trim().length > 0
    property string lastSelectedNoteId: ""
    property var profileData: ({})
    property string composeTarget: ""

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
        win.composeTarget = ""
        composeDialog.open()
    }

    function openDirectMessage(pubkey) {
        if (!backend.canPublish) {
            openIdentity()
            return
        }
        if (!pubkey)
            return
        win.composeTarget = pubkey
        composeDialog.open()
    }

    function reactionText() {
        var list = win.selected.reactions || []
        var parts = []
        for (var i = 0; i < list.length; ++i) {
            var entry = list[i]
            if (entry && entry.emoji)
                parts.push(entry.emoji + " " + entry.count)
        }
        return parts.join("   ")
    }

    function openReply() {
        if (!backend.canPublish) {
            openIdentity()
            return
        }
        if (backend.startReply())
            composeDialog.open()
    }

    function handleFor(nip05) {
        var text = (nip05 || "").trim()
        if (text === "")
            return ""
        var at = text.indexOf("@")
        if (at <= 0)
            return text
        var local = text.substring(0, at)
        return local === "_" ? text.substring(at + 1) : text
    }

    function formatJoined(seconds) {
        if (!seconds || seconds <= 0)
            return ""
        return new Date(seconds * 1000).toLocaleDateString(Qt.locale(translator.language), Locale.LongFormat)
    }

    function openProfile(pubkey) {
        if (!pubkey)
            return
        profileDialog.pubkey = pubkey
        win.profileData = backend.profileFor(pubkey)
        backend.requestProfileDetails(pubkey)
        profileDialog.open()
    }

    function openComment() {
        if (!backend.canPublish) {
            openIdentity()
            return
        }
        if (backend.startComment())
            composeDialog.open()
    }

    function openReport() {
        if (!backend.noteCount || !win.selected.id)
            return
        if (!backend.canPublish) {
            openIdentity()
            return
        }
        reportDialog.reason = "other"
        reportDialog.open()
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
    Shortcut { sequence: "Escape"; enabled: win.singleKeys && win.mode === 0 && (backend.hashtagFilter !== "" || backend.timelinePubkey !== "" || backend.searchQuery !== "" || backend.bookmarkMode || backend.error !== ""); onActivated: { if (backend.hashtagFilter !== "") backend.clearHashtag(); else if (backend.timelinePubkey !== "") backend.clearUserTimeline(); else if (backend.searchQuery !== "") backend.clearSearch(); else if (backend.bookmarkMode) backend.clearBookmarks(); else backend.clearError() } }
    Shortcut { sequence: "F"; enabled: win.singleKeys && backend.noteCount > 0; onActivated: backend.toggleFollow() }
    Shortcut { sequence: "T"; enabled: win.singleKeys && (backend.hasIdentity || backend.timelinePubkey !== ""); onActivated: backend.publicMode ? backend.leavePublic() : backend.browsePublic() }
    Shortcut { sequence: "U"; enabled: win.singleKeys && backend.noteCount > 0 && (win.selected.pubkey || "") !== "" && win.selected.encrypted !== true; onActivated: backend.viewUserTimeline(win.selected.pubkey || "") }
    Shortcut { sequence: "P"; enabled: win.singleKeys && backend.noteCount > 0 && (win.selected.pubkey || "") !== ""; onActivated: win.openProfile(win.selected.pubkey || "") }
    Shortcut { sequence: "Shift+R"; enabled: win.singleKeys && backend.noteCount > 0 && win.selected.encrypted !== true && win.selected.locked !== true; onActivated: win.openReply() }
    Shortcut { sequence: "R"; enabled: win.singleKeys; onActivated: win.openRelays() }
    Shortcut { sequence: "I"; enabled: win.singleKeys; onActivated: win.openIdentity() }
    Shortcut { sequence: "/"; enabled: win.singleKeys; onActivated: searchDialog.open() }
    Shortcut { sequence: "M"; enabled: win.singleKeys && backend.noteCount > 0 && (win.selected.pubkey || "") !== "" && win.selected.encrypted !== true; onActivated: win.openDirectMessage(win.selected.pubkey || "") }
    Shortcut { sequence: "C"; enabled: win.singleKeys && backend.noteCount > 0 && !win.selected.locked; onActivated: backend.copyText(win.selected.content || "") }
    Shortcut { sequence: "B"; enabled: win.singleKeys && backend.noteCount > 0 && win.selected.encrypted !== true && win.selected.locked !== true; onActivated: backend.toggleBookmark() }
    Shortcut { sequence: "Shift+B"; enabled: win.singleKeys && backend.hasIdentity; onActivated: backend.bookmarkMode ? backend.clearBookmarks() : backend.showBookmarks() }
    Shortcut { sequence: "X"; enabled: win.singleKeys && backend.noteCount > 0 && (win.selected.pubkey || "") !== "" && win.selected.pubkey !== backend.pubkey && win.selected.encrypted !== true; onActivated: backend.toggleMute() }
    Shortcut { sequence: "H"; enabled: win.singleKeys && backend.noteCount > 0 && win.selected.encrypted !== true && win.selected.locked !== true; onActivated: { if (backend.canPublish) backend.highlightNote(); else win.openIdentity() } }
    Shortcut { sequence: "E"; enabled: win.singleKeys && backend.noteCount > 0 && (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true; onActivated: win.openReport() }
    Shortcut { sequence: "Shift+C"; enabled: win.singleKeys && backend.noteCount > 0 && win.selected.encrypted !== true && win.selected.locked !== true; onActivated: win.openComment() }
    Shortcut { sequence: "Ctrl+Return"; enabled: composeDialog.opened; onActivated: composeDialog.tryPublish() }

    Connections {
        target: backend
        function onSelectionChanged() {
            var noteId = backend.selectedNote && backend.selectedNote.id ? backend.selectedNote.id : ""
            if (noteId !== win.lastSelectedNoteId) {
                win.lastSelectedNoteId = noteId
                detailFlick.contentY = 0
                readingFlick.contentY = 0
            }
            if (backend.selectedIndex >= 0)
                noteList.positionViewAtIndex(backend.selectedIndex, ListView.Contain)
        }
        function onPublishFinished(ok, error) {
            if (ok && composeDialog.opened) {
                composeField.text = ""
                composeSubject.text = ""
                composeDialog.composeAttachments = []
                composeDialog.sensitive = false
                composeDialog.protectedEvent = false
                win.composeTarget = ""
                composeDialog.close()
            }
        }
        function onUploadFinished(attachment, error) {
            if (error !== "")
                return
            var url = attachment && attachment.url ? attachment.url : ""
            if (url === "")
                return
            composeDialog.composeAttachments =
                composeDialog.composeAttachments.concat([attachment])
            var text = composeField.text
            if (text.length > 0 && !/\s$/.test(text))
                text += "\n"
            composeField.text = text + url
            composeField.cursorPosition = composeField.text.length
        }
        function onProfileUpdated(pubkey) {
            if (profileDialog.opened && profileDialog.pubkey !== ""
                && (pubkey === "" || pubkey === profileDialog.pubkey))
                win.profileData = backend.profileFor(profileDialog.pubkey)
        }
        function onBookmarkModeChanged() {
            if (backend.bookmarkMode)
                win.mode = 0
        }
        function onErrorChanged() {
            if (backend.error !== "")
                Qt.callLater(win.ensureErrorVisible)
        }
        function onHashtagChanged() {
            if (backend.hashtagFilter !== "")
                win.mode = 0
        }
        function onTimelineChanged() {
            if (backend.timelinePubkey !== "")
                win.mode = 0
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

            // Header: brand, mode, relays, identity, close.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.round(44 * win.layoutScale + 12)
                color: win.bg

                MouseArea {
                    anchors.fill: parent
                    onPressed: win.startSystemMove()
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: Math.round(10 * win.layoutScale)
                    anchors.rightMargin: Math.round(48 * win.layoutScale)
                    spacing: Math.round(10 * win.layoutScale)

                    PlainLabel {
                        text: "QTNOSTR"
                        font.pixelSize: win.fontSize("body", 12)
                        font.bold: true
                        font.letterSpacing: 1
                        color: win.accentColor
                    }

                    Rectangle {
                        Layout.preferredHeight: Math.max(22, Math.round(24 * win.layoutScale))
                        Layout.preferredWidth: modeLabel.implicitWidth + 16
                        color: win.selectedBg
                        border.color: win.line
                        border.width: 1

                        PlainLabel {
                            id: modeLabel
                            anchors.centerIn: parent
                            font.pixelSize: win.fontSize("body-small", 11)
                            font.bold: true
                            text: backend.hashtagFilter !== "" ? "#" + backend.hashtagFilter
                                  : backend.timelinePubkey !== "" ? "@" + backend.timelineAuthor
                                  : backend.bookmarkMode ? qsTr("Bookmarks")
                                  : backend.publicMode || !backend.hasIdentity ? qsTr("Public timeline") : qsTr("Following")
                            color: win.fg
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
                                color: backend.connectedRelays > 0 ? win.accentColor : win.muted
                            }
                            PlainLabel {
                                font.pixelSize: win.fontSize("body-small", 11)
                                color: win.muted
                                text: qsTr("%1/%2 relays").arg(backend.connectedRelays).arg(backend.relayCount)
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: win.openRelays()
                        }
                    }

                    RowLayout {
                        spacing: 8
                        visible: backend.hasIdentity

                        Avatar {
                            id: headerAvatar
                            objectName: "headerAvatar"
                            Layout.preferredWidth: Math.round(24 * win.layoutScale)
                            Layout.preferredHeight: Math.round(24 * win.layoutScale)
                            size: Math.round(24 * win.layoutScale)
                            source: backend.identityProfile.avatar || ""
                            initial: backend.identityProfile.initial || "?"
                            own: true
                            panelColor: win.panel
                            lineColor: win.line
                            textColor: win.fg
                            accentColor: win.accentColor

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: win.openProfile(backend.pubkey)
                            }
                        }

                        PlainLabel {
                            font.pixelSize: win.fontSize("subtitle", 13)
                            color: win.fg
                            text: qsTr("You: %1").arg(backend.displayName)

                            MouseArea {
                                anchors.fill: parent
                                onClicked: win.openIdentity()
                            }
                        }
                    }
                    PlainLabel {
                        visible: !backend.hasIdentity
                        font.pixelSize: win.fontSize("subtitle", 13)
                        color: win.muted
                        text: qsTr("No identity")

                        MouseArea {
                            anchors.fill: parent
                            onClicked: win.openIdentity()
                        }
                    }
                }

                ToolButton {
                    id: closeWindowButton
                    objectName: "closeWindowButton"
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: 40
                    text: "×"
                    font.pixelSize: win.fontSize("display", 22)
                    focusPolicy: Qt.NoFocus
                    onClicked: win.close()
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: win.line
                }
            }

            // An error stays in the window until dismissed or replaced.
            Rectangle {
                visible: backend.error !== "" && !win.anyDialog
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? Math.round(36 * win.layoutScale) : 0
                color: win.bg
                border.color: win.accentColor
                border.width: 1

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 12
                    spacing: 10

                    PlainLabel {
                        objectName: "errorText"
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        text: backend.error
                        color: win.accentColor
                        font.pixelSize: win.fontSize("subtitle", 13)
                    }
                    ToolButton {
                        objectName: "dismissError"
                        text: "×"
                        font.pixelSize: win.fontSize("heading", 16)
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
                            Layout.preferredWidth: win.feedWidth
                            Layout.fillHeight: true
                            color: win.panel

                            ListView {
                                id: noteList
                                objectName: "noteList"
                                anchors.fill: parent
                                anchors.margins: Math.round(8 * win.layoutScale)
                                clip: true
                                model: backend.notes
                                currentIndex: backend.selectedIndex
                                spacing: 0

                                delegate: Rectangle {
                                    id: noteDelegate
                                    required property int index
                                    required property var modelData
                                    width: ListView.view.width
                                    height: Math.round(100 * win.layoutScale)
                                    color: index === backend.selectedIndex ? win.selectedBg
                                           : noteMouse.containsMouse ? Qt.rgba(win.fg.r, win.fg.g, win.fg.b, 0.04) : "transparent"

                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: Math.round(12 * win.layoutScale)
                                        anchors.rightMargin: Math.round(12 * win.layoutScale)
                                        anchors.topMargin: Math.round(10 * win.layoutScale)
                                        anchors.bottomMargin: Math.round(10 * win.layoutScale)
                                        spacing: Math.round(10 * win.layoutScale)

                                        Avatar {
                                            id: feedAvatar
                                            objectName: "feedAvatar"
                                            Layout.alignment: Qt.AlignTop
                                            Layout.preferredWidth: Math.round(34 * win.layoutScale)
                                            Layout.preferredHeight: Math.round(34 * win.layoutScale)
                                            size: Math.round(34 * win.layoutScale)
                                            source: modelData.avatar || ""
                                            initial: modelData.initial || "?"
                                            own: modelData.own === true
                                            panelColor: win.panel
                                            lineColor: win.line
                                            textColor: win.fg
                                            accentColor: win.accentColor
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Layout.fillHeight: true
                                            spacing: 2

                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 8

                                                PlainLabel {
                                                    Layout.fillWidth: true
                                                    elide: Text.ElideRight
                                                    text: modelData.author
                                                    font.bold: true
                                                    font.pixelSize: win.fontSize("subtitle", 13)
                                                }
                                                Rectangle {
                                                    visible: modelData.encrypted === true
                                                    Layout.preferredHeight: Math.max(18, Math.round(20 * win.layoutScale))
                                                    Layout.preferredWidth: feedEncryptedLabel.implicitWidth + 10
                                                    color: win.selectedBg
                                                    border.color: win.line
                                                    border.width: 1

                                                    PlainLabel {
                                                        id: feedEncryptedLabel
                                                        anchors.centerIn: parent
                                                        text: qsTr("Encrypted")
                                                        color: win.accentColor
                                                        font.bold: true
                                                        font.pixelSize: win.fontSize("body-small", 10)
                                                    }
                                                }
                                                PlainLabel {
                                                    text: win.formatTime(modelData.createdAt, translator.language)
                                                    color: win.muted
                                                    font.pixelSize: win.fontSize("body-small", 11)
                                                }
                                            }

                                            PlainLabel {
                                                objectName: "feedHandle"
                                                Layout.fillWidth: true
                                                visible: (modelData.nip05 || "") !== ""
                                                elide: Text.ElideRight
                                                text: visible ? win.handleFor(modelData.nip05) : ""
                                                color: win.muted
                                                font.pixelSize: win.fontSize("body-small", 11)
                                            }

                                            PlainLabel {
                                                Layout.fillWidth: true
                                                text: modelData.preview || modelData.content
                                                wrapMode: Text.WordWrap
                                                maximumLineCount: 2
                                                elide: Text.ElideRight
                                                font.pixelSize: win.fontSize("subtitle", 13)
                                                color: win.fg
                                            }
                                        }
                                    }

                                    MouseArea {
                                        id: noteMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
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

                                PlainLabel {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    text: backend.loading ? qsTr("Loading notes…") : qsTr("No notes yet")
                                    color: win.muted
                                    font.pixelSize: win.fontSize("body", 15)
                                }
                                PlainLabel {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.WordWrap
                                    visible: !backend.loading
                                    text: qsTr("Press Space to write a note, or browse the public timeline.")
                                    color: win.muted
                                    font.pixelSize: win.fontSize("body", 12)
                                }
                            }

                            Rectangle {
                                anchors.right: parent.right
                                anchors.top: parent.top
                                anchors.bottom: parent.bottom
                                width: 1
                                color: win.line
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

                                        Avatar {
                                            id: detailAvatar
                                            objectName: "detailAvatar"
                                            Layout.preferredWidth: Math.round(52 * win.layoutScale)
                                            Layout.preferredHeight: Math.round(52 * win.layoutScale)
                                            size: Math.round(52 * win.layoutScale)
                                            source: win.selected.avatar || ""
                                            initial: win.selected.initial || "?"
                                            own: win.selected.own === true
                                            panelColor: win.panel
                                            lineColor: win.line
                                            textColor: win.fg
                                            accentColor: win.accentColor

                                            MouseArea {
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: win.openProfile(win.selected.pubkey || "")
                                            }
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 2

                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 8

                                                PlainLabel {
                                                    Layout.fillWidth: true
                                                    elide: Text.ElideRight
                                                    text: win.selected.author || ""
                                                    font.pixelSize: win.fontSize("heading", 18)
                                                    font.bold: true

                                                    MouseArea {
                                                        anchors.fill: parent
                                                        cursorShape: Qt.PointingHandCursor
                                                        onClicked: win.openProfile(win.selected.pubkey || "")
                                                    }
                                                }
                                                Rectangle {
                                                    objectName: "detailNip05Badge"
                                                    visible: (win.selected.nip05 || "") !== ""
                                                    Layout.preferredWidth: Math.round(16 * win.layoutScale)
                                                    Layout.preferredHeight: Math.round(16 * win.layoutScale)
                                                    radius: width / 2
                                                    color: win.selectedBg
                                                    border.color: win.line
                                                    border.width: 1

                                                    PlainLabel {
                                                        anchors.centerIn: parent
                                                        text: "✓"
                                                        color: win.accentColor
                                                        font.bold: true
                                                        font.pixelSize: Math.max(9, Math.round(10 * win.layoutScale))
                                                    }
                                                }
                                                Rectangle {
                                                    visible: win.selected.encrypted === true
                                                    Layout.preferredHeight: Math.max(20, Math.round(22 * win.layoutScale))
                                                    Layout.preferredWidth: detailEncryptedLabel.implicitWidth + 12
                                                    color: win.selectedBg
                                                    border.color: win.line
                                                    border.width: 1

                                                    PlainLabel {
                                                        id: detailEncryptedLabel
                                                        anchors.centerIn: parent
                                                        text: qsTr("Encrypted")
                                                        color: win.accentColor
                                                        font.bold: true
                                                        font.pixelSize: win.fontSize("body-small", 11)
                                                    }
                                                }
                                                PlainLabel {
                                                    text: win.selected.createdAt ? win.formatTime(win.selected.createdAt, translator.language) : ""
                                                    color: win.muted
                                                    font.pixelSize: win.fontSize("body", 12)
                                                }
                                            }

                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 7

                                                PlainLabel {
                                                    objectName: "detailNip05"
                                                    Layout.fillWidth: true
                                                    visible: (win.selected.nip05 || "") !== ""
                                                    elide: Text.ElideRight
                                                    text: visible ? win.handleFor(win.selected.nip05) : ""
                                                    color: win.muted
                                                    font.pixelSize: win.fontSize("body", 12)
                                                }
                                                PlainLabel {
                                                    visible: (win.selected.nip05 || "") !== ""
                                                    text: "·"
                                                    color: win.muted
                                                    font.pixelSize: win.fontSize("body", 12)
                                                }
                                                PlainLabel {
                                                    Layout.fillWidth: (win.selected.nip05 || "") === ""
                                                    text: backend.shortKey(backend.npubFor(win.selected.pubkey || ""))
                                                    color: win.muted
                                                    font.pixelSize: win.fontSize("body", 12)

                                                    MouseArea {
                                                        anchors.fill: parent
                                                        cursorShape: Qt.PointingHandCursor
                                                        onClicked: backend.copyText(backend.npubFor(win.selected.pubkey || ""))
                                                    }
                                                }
                                            }
                                        }

                                        PanelButton {
                                            id: followButton
                                            objectName: "followButton"
                                            visible: !win.selected.own && (win.selected.pubkey || "") !== ""
                                            text: win.selected.followed ? qsTr("Following") : qsTr("Follow")
                                            highlighted: !win.selected.followed
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.toggleFollow()
                                        }
                                    }

                                    NoteBody {
                                        Layout.fillWidth: true
                                        note: win.selected
                                        bodyPixelSize: win.fontSize("body", 17)
                                        bodyLineHeight: 1.3
                                        scaleFactor: win.layoutScale
                                        textColor: win.fg
                                        accentColor: win.accentColor
                                        mutedColor: win.muted
                                        panelColor: win.panel
                                        lineColor: win.line
                                    }

                                    PlainLabel {
                                        Layout.fillWidth: true
                                        visible: win.selected.replyTo !== undefined && win.selected.replyTo.length > 0
                                        text: win.selected.replyTo !== undefined && win.selected.replyTo.length > 0
                                              ? qsTr("Reply to %1").arg(backend.shortKey(backend.noteFor(win.selected.replyTo[0])))
                                              : ""
                                        color: win.muted
                                        font.pixelSize: win.fontSize("body", 12)
                                    }

                                    Rectangle {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: 1
                                        color: win.line
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 12

                                        PlainLabel {
                                            Layout.fillWidth: true
                                            elide: Text.ElideRight
                                            text: qsTr("Note ID: %1").arg(backend.shortKey(backend.noteFor(win.selected.id || "")))
                                            color: win.muted
                                            font.pixelSize: win.fontSize("body", 12)
                                        }
                                        PanelButton {
                                            id: copyButton
                                            objectName: "copyButton"
                                            text: qsTr("Copy")
                                            enabled: !win.selected.locked
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.copyText(win.selected.content || "")
                                        }
                                        PanelButton {
                                            id: replyButton
                                            objectName: "replyButton"
                                            visible: (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true
                                            text: qsTr("Reply")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: win.openReply()
                                        }
                                        PanelButton {
                                            id: userTimelineButton
                                            objectName: "userTimelineButton"
                                            visible: (win.selected.pubkey || "") !== "" && win.selected.encrypted !== true
                                            text: qsTr("User timeline")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.viewUserTimeline(win.selected.pubkey || "")
                                        }
                                        PanelButton {
                                            id: reactButton
                                            objectName: "reactButton"
                                            visible: (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true
                                            text: qsTr("React")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.react("+")
                                        }
                                        PanelButton {
                                            id: repostButton
                                            objectName: "repostButton"
                                            visible: (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true
                                            text: win.selected.repostedByMe === true ? qsTr("Reposted") : qsTr("Repost")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.repostNote()
                                        }
                                        PanelButton {
                                            id: deleteButton
                                            objectName: "deleteButton"
                                            visible: win.selected.own === true && win.selected.encrypted !== true
                                            text: qsTr("Delete")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.deleteNote()
                                        }
                                    }

                                    Flow {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        PanelButton {
                                            id: bookmarkButton
                                            objectName: "bookmarkButton"
                                            visible: (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true
                                            text: win.selected.bookmarked === true ? qsTr("Bookmarked") : qsTr("Bookmark")
                                            highlighted: win.selected.bookmarked === true
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.toggleBookmark()
                                        }
                                        PanelButton {
                                            id: commentButton
                                            objectName: "commentButton"
                                            visible: (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true
                                            text: qsTr("Comment")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: win.openComment()
                                        }
                                        PanelButton {
                                            id: highlightButton
                                            objectName: "highlightButton"
                                            visible: (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true
                                            text: qsTr("Highlight")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: {
                                                if (backend.canPublish)
                                                    backend.highlightNote()
                                                else
                                                    win.openIdentity()
                                            }
                                        }
                                        PanelButton {
                                            id: muteButton
                                            objectName: "muteButton"
                                            visible: (win.selected.pubkey || "") !== "" && win.selected.pubkey !== backend.pubkey && win.selected.encrypted !== true
                                            text: win.selected.muted === true ? qsTr("Unmute") : qsTr("Mute")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.toggleMute()
                                        }
                                        PanelButton {
                                            id: reportButton
                                            objectName: "reportButton"
                                            visible: (win.selected.id || "") !== "" && win.selected.encrypted !== true && win.selected.locked !== true
                                            text: qsTr("Report")
                                            focusPolicy: Qt.NoFocus
                                            onClicked: win.openReport()
                                        }
                                    }

                                    PlainLabel {
                                        objectName: "reactionSummary"
                                        Layout.fillWidth: true
                                        visible: win.reactionText() !== ""
                                        wrapMode: Text.WordWrap
                                        text: win.reactionText()
                                        color: win.muted
                                        font.pixelSize: win.fontSize("body", 12)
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

                                PlainLabel {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.Wrap
                                    text: backend.loading ? qsTr("Loading notes…")
                                          : backend.hasIdentity ? qsTr("Your feed is quiet") : qsTr("Welcome to Qtnostr")
                                    font.pixelSize: win.fontSize("display", 26)
                                    font.bold: true
                                }

                                PlainLabel {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignHCenter
                                    wrapMode: Text.Wrap
                                    text: backend.loading
                                          ? qsTr("Fetching notes from relays…")
                                          : backend.hasIdentity
                                            ? qsTr("Follow people you want to hear from, or browse the public timeline.")
                                            : qsTr("Read and write on Nostr from the keyboard. Create an identity, or browse the public timeline first.")
                                    color: win.muted
                                    font.pixelSize: win.fontSize("title", 14)
                                    lineHeight: 1.3
                                }

                                RowLayout {
                                    Layout.alignment: Qt.AlignHCenter
                                    spacing: 10

                                    PanelButton {
                                        id: createButton
                                        objectName: "createIdentityButton"
                                        visible: !backend.hasIdentity
                                        text: qsTr("Create identity")
                                        highlighted: true
                                        focusPolicy: Qt.NoFocus
                                        onClicked: {
                                            if (backend.generateIdentity())
                                                win.openIdentity()
                                        }
                                    }
                                    PanelButton {
                                        id: importButton
                                        objectName: "importKeyButton"
                                        visible: !backend.hasIdentity
                                        text: qsTr("Import key")
                                        focusPolicy: Qt.NoFocus
                                        onClicked: win.openIdentity()
                                    }
                                    PanelButton {
                                        id: publicButton
                                        objectName: "browsePublicButton"
                                        visible: !backend.publicMode
                                        text: qsTr("Browse public")
                                        focusPolicy: Qt.NoFocus
                                        onClicked: backend.browsePublic()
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
                                spacing: 14

                                Avatar {
                                    objectName: "readingAvatar"
                                    Layout.preferredWidth: Math.round(56 * win.layoutScale)
                                    Layout.preferredHeight: Math.round(56 * win.layoutScale)
                                    size: Math.round(56 * win.layoutScale)
                                    source: win.selected.avatar || ""
                                    initial: win.selected.initial || "?"
                                    own: win.selected.own === true
                                    panelColor: win.panel
                                    lineColor: win.line
                                    textColor: win.fg
                                    accentColor: win.accentColor

                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: win.openProfile(win.selected.pubkey || "")
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 2

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        PlainLabel {
                                            Layout.fillWidth: true
                                            elide: Text.ElideRight
                                            text: win.selected.author || ""
                                            font.pixelSize: win.fontSize("heading", 20)
                                            font.bold: true

                                            MouseArea {
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: win.openProfile(win.selected.pubkey || "")
                                            }
                                        }
                                        Rectangle {
                                            objectName: "readingNip05Badge"
                                            visible: (win.selected.nip05 || "") !== ""
                                            Layout.preferredWidth: Math.round(17 * win.layoutScale)
                                            Layout.preferredHeight: Math.round(17 * win.layoutScale)
                                            radius: width / 2
                                            color: win.selectedBg
                                            border.color: win.line
                                            border.width: 1

                                            PlainLabel {
                                                anchors.centerIn: parent
                                                text: "✓"
                                                color: win.accentColor
                                                font.bold: true
                                                font.pixelSize: Math.max(9, Math.round(10 * win.layoutScale))
                                            }
                                        }
                                        Rectangle {
                                            visible: win.selected.encrypted === true
                                            Layout.preferredHeight: Math.max(20, Math.round(22 * win.layoutScale))
                                            Layout.preferredWidth: readingEncryptedLabel.implicitWidth + 12
                                            color: win.selectedBg
                                            border.color: win.line
                                            border.width: 1

                                            PlainLabel {
                                                id: readingEncryptedLabel
                                                anchors.centerIn: parent
                                                text: qsTr("Encrypted")
                                                color: win.accentColor
                                                font.bold: true
                                                font.pixelSize: win.fontSize("body-small", 11)
                                            }
                                        }
                                        PlainLabel {
                                            text: win.selected.createdAt ? win.formatTime(win.selected.createdAt, translator.language) : ""
                                            color: win.muted
                                            font.pixelSize: win.fontSize("subtitle", 13)
                                        }
                                        PlainLabel {
                                            text: qsTr("Esc")
                                            color: win.muted
                                            font.pixelSize: win.fontSize("body", 12)
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 7

                                        PlainLabel {
                                            objectName: "readingNip05"
                                            Layout.fillWidth: true
                                            visible: (win.selected.nip05 || "") !== ""
                                            elide: Text.ElideRight
                                            text: visible ? win.handleFor(win.selected.nip05) : ""
                                            color: win.muted
                                            font.pixelSize: win.fontSize("body", 13)
                                        }
                                        PlainLabel {
                                            visible: (win.selected.nip05 || "") !== ""
                                            text: "·"
                                            color: win.muted
                                            font.pixelSize: win.fontSize("body", 13)
                                        }
                                        PlainLabel {
                                            text: backend.shortKey(backend.npubFor(win.selected.pubkey || ""))
                                            color: win.muted
                                            font.pixelSize: win.fontSize("body", 13)
                                        }
                                    }
                                }
                            }

                            NoteBody {
                                Layout.fillWidth: true
                                visible: backend.noteCount > 0
                                note: win.selected
                                bodyPixelSize: win.fontSize("display", 24)
                                bodyLineHeight: 1.35
                                scaleFactor: win.layoutScale
                                textColor: win.fg
                                accentColor: win.accentColor
                                mutedColor: win.muted
                                panelColor: win.panel
                                lineColor: win.line
                            }

                            PlainLabel {
                                Layout.fillWidth: true
                                visible: backend.noteCount === 0
                                horizontalAlignment: Text.AlignHCenter
                                text: qsTr("Nothing to read yet")
                                color: win.muted
                                font.pixelSize: win.fontSize("heading", 18)
                            }
                        }
                    }
                }
            }

            // Footer: status, note count, relays.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.round(30 * win.layoutScale)
                color: win.bg

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    height: 1
                    color: win.line
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 20
                    spacing: 10

                    PlainLabel {
                        objectName: "statusText"
                        font.pixelSize: win.fontSize("body", 12)
                        color: (backend.publishing || backend.loading || backend.statusText !== "") ? win.accentColor
                                                                                                      : (win.muted)
                        text: backend.publishing ? qsTr("Publishing…")
                              : backend.loading ? qsTr("Loading…")
                              : backend.statusText
                    }

                    Item { Layout.fillWidth: true }

                    PlainLabel {
                        font.pixelSize: win.fontSize("body", 12)
                        color: win.muted
                        text: qsTr("%Ln notes", "", backend.noteCount)
                    }
                    PlainLabel {
                        visible: !demo
                        font.pixelSize: win.fontSize("body", 12)
                        color: win.muted
                        text: "·"
                    }
                    PlainLabel {
                        visible: !demo
                        font.pixelSize: win.fontSize("body", 12)
                        color: win.muted
                        text: qsTr("%1/%2 relays").arg(backend.connectedRelays).arg(backend.relayCount)
                    }
                }
            }
        }
    }

    // Compose a note. The draft lives in the field until it is published or
    // explicitly discarded.
    Dialog {
        id: searchDialog
        objectName: "searchDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        onOpened: {
            searchField.text = backend.searchQuery
            searchField.forceActiveFocus()
        }

        ColumnLayout {
            implicitWidth: Math.min(Math.round(460 * win.layoutScale), win.dialogMaxWidth)
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            PlainLabel {
                Layout.fillWidth: true
                text: qsTr("Search notes")
                font.pixelSize: win.fontSize("heading", 18)
                font.bold: true
            }
            TextField {
                id: searchField
                objectName: "searchField"
                Layout.fillWidth: true
                placeholderText: qsTr("Search relays (NIP-50)")
                placeholderTextColor: win.muted
                color: win.fg
                font.pixelSize: win.fontSize("body", 13)
                selectByMouse: true
                onAccepted: {
                    backend.search(searchField.text)
                    searchDialog.close()
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: 10

                Item { Layout.fillWidth: true }
                PanelButton {
                    objectName: "clearSearchButton"
                    text: qsTr("Clear search")
                    focusPolicy: Qt.NoFocus
                    onClicked: {
                        backend.clearSearch()
                        searchDialog.close()
                    }
                }
                PanelButton {
                    objectName: "runSearchButton"
                    text: qsTr("Search")
                    highlighted: true
                    focusPolicy: Qt.NoFocus
                    onClicked: {
                        backend.search(searchField.text)
                        searchDialog.close()
                    }
                }
            }
        }
    }

    Dialog {
        id: reportDialog
        objectName: "reportDialog"
        property string reason: "other"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        onOpened: {
            backend.clearError()
            reportCommentField.text = ""
            reportCommentField.forceActiveFocus()
        }

        Flickable {
            id: reportFlick
            implicitWidth: reportBody.implicitWidth
            implicitHeight: Math.min(reportBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: reportBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(reportFlick, event, false) }
            onContentHeightChanged: Qt.callLater(win.ensureDialogVisible)
            onHeightChanged: Qt.callLater(win.ensureDialogVisible)

            ScrollBar.vertical: ScrollBar {
                policy: reportFlick.contentHeight > reportFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: reportBody
                width: reportFlick.width - reportFlick.gutter
                implicitWidth: Math.min(Math.round(460 * win.layoutScale), win.dialogMaxWidth)
                spacing: 12
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: qsTr("Report note")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }
                PlainLabel {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Reports are signed with your key and sent to relays (NIP-56).")
                    color: win.muted
                    font.pixelSize: win.fontSize("body", 12)
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 8

                    Repeater {
                        model: [
                            { value: "nsfw", label: qsTr("NSFW") },
                            { value: "nudity", label: qsTr("Nudity") },
                            { value: "profanity", label: qsTr("Profanity") },
                            { value: "illegal", label: qsTr("Illegal") },
                            { value: "spam", label: qsTr("Spam") },
                            { value: "impersonation", label: qsTr("Impersonation") },
                            { value: "malware", label: qsTr("Malware") },
                            { value: "other", label: qsTr("Other") }
                        ]
                        delegate: PanelButton {
                            required property var modelData
                            objectName: "reportReason_" + modelData.value
                            text: modelData.label
                            highlighted: reportDialog.reason === modelData.value
                            focusPolicy: Qt.NoFocus
                            onClicked: reportDialog.reason = modelData.value
                        }
                    }
                }

                TextField {
                    id: reportCommentField
                    objectName: "reportCommentField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Details (optional)")
                    placeholderTextColor: win.muted
                    color: win.fg
                    font.pixelSize: win.fontSize("body", 13)
                    selectByMouse: true
                }

                PlainLabel {
                    Layout.fillWidth: true
                    visible: backend.error !== ""
                    text: backend.error
                    color: win.accentColor
                    wrapMode: Text.Wrap
                    font.pixelSize: win.fontSize("body", 12)
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Item { Layout.fillWidth: true }
                    PanelButton {
                        id: cancelReportButton
                        objectName: "cancelReportButton"
                        text: qsTr("Cancel")
                        focusPolicy: Qt.NoFocus
                        onClicked: reportDialog.close()
                    }
                    PanelButton {
                        id: sendReportButton
                        objectName: "sendReportButton"
                        text: qsTr("Send report")
                        highlighted: true
                        focusPolicy: Qt.NoFocus
                        onClicked: {
                            if (backend.reportSelected(reportDialog.reason, reportCommentField.text))
                                reportDialog.close()
                        }
                    }
                }
            }
        }
    }

    FileDialog {
        id: uploadFileDialog
        objectName: "uploadFileDialog"
        title: qsTr("Choose a file")
        fileMode: FileDialog.OpenFile
        onAccepted: backend.uploadFile(selectedFile)
    }

    Dialog {
        id: composeDialog
        objectName: "composeDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: win.dialogPadding
        closePolicy: backend.publishing || backend.uploading ? Popup.NoAutoClose : Popup.CloseOnEscape
        property real customEditorWidth: -1
        property real customEditorHeight: -1
        property bool sensitive: false
        property bool protectedEvent: false
        property var composeAttachments: []
        readonly property bool isComment: backend.commentTarget.id !== undefined && backend.commentTarget.id !== ""
        readonly property real minimumEditorWidth: Math.min(Math.round(320 * win.layoutScale), win.dialogMaxWidth)
        readonly property real minimumEditorHeight: Math.round(110 * win.layoutScale)
        readonly property real editorWidth: customEditorWidth > 0
                                                ? Math.min(customEditorWidth, win.dialogMaxWidth)
                                                : Math.min(Math.round(560 * win.layoutScale), win.dialogMaxWidth)
        readonly property real editorHeight: customEditorHeight > 0
                                                 ? customEditorHeight
                                                 : Math.round(180 * win.layoutScale)
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        onOpened: {
            backend.clearError()
            sensitive = false
            protectedEvent = false
            composeField.forceActiveFocus()
            Qt.callLater(win.ensureFocusVisible)
        }
        onRejected: {
            if (win.composeDirty)
                discardDialog.open()
            else {
                backend.cancelReply()
                backend.cancelComment()
            }
        }

        function tryPublish() {
            if (backend.publishing || backend.uploading || !win.composeDirty)
                return
            if (win.composeTarget !== "") {
                if (backend.sendMessage(win.composeTarget, composeField.text, composeSubject.text, ""))
                    win.composeTarget = ""
                composeDialog.close()
                return
            }
            backend.publishNote(composeField.text, composeSubject.text, sensitive, protectedEvent,
                                composeAttachments)
        }

        Flickable {
            id: composeFlick
            objectName: "composeFlick"
            implicitWidth: composeDialog.editorWidth
            implicitHeight: Math.min(composeBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: composeBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(composeFlick, event, false) }
            // Layout changes move the focused field and error label; wait
            // until the new geometry settles before scrolling to them.
            onContentHeightChanged: Qt.callLater(win.ensureDialogVisible)
            onHeightChanged: Qt.callLater(win.ensureDialogVisible)

            ScrollBar.vertical: ScrollBar {
                policy: composeFlick.contentHeight > composeFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: composeBody
                width: composeFlick.width - composeFlick.gutter
                implicitWidth: Math.min(Math.round(560 * win.layoutScale), win.dialogMaxWidth)
                spacing: 12
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: win.composeTarget !== "" ? qsTr("Private message")
                          : composeDialog.isComment ? qsTr("Comment")
                          : backend.replyTarget.id !== undefined && backend.replyTarget.id !== ""
                          ? qsTr("Reply") : qsTr("New note")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }

                PlainLabel {
                    Layout.fillWidth: true
                    visible: composeDialog.isComment
                    text: visible ? qsTr("Comment on %1").arg(backend.commentTarget.author || "") : ""
                    color: win.accentColor
                    font.pixelSize: win.fontSize("body", 12)
                }
                PlainLabel {
                    Layout.fillWidth: true
                    visible: composeDialog.isComment
                    text: backend.commentTarget.preview || ""
                    color: win.muted
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    font.pixelSize: win.fontSize("body", 12)
                }

                PlainLabel {
                    Layout.fillWidth: true
                    visible: backend.replyTarget.id !== undefined && backend.replyTarget.id !== ""
                    text: visible ? qsTr("Reply to %1").arg(backend.replyTarget.author || "") : ""
                    color: win.accentColor
                    font.pixelSize: win.fontSize("body", 12)
                }
                PlainLabel {
                    Layout.fillWidth: true
                    visible: backend.replyTarget.id !== undefined && backend.replyTarget.id !== ""
                    text: backend.replyTarget.preview || ""
                    color: win.muted
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    font.pixelSize: win.fontSize("body", 12)
                }

                TextField {
                    id: composeSubject
                    objectName: "composeSubject"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Subject (optional)")
                    placeholderTextColor: win.muted
                    color: win.fg
                    font.pixelSize: win.fontSize("body", 13)
                    selectByMouse: true
                    readOnly: backend.publishing || backend.uploading
                }

                Item {
                    id: composeEditorFrame
                    objectName: "composeEditorFrame"
                    Layout.fillWidth: true
                    Layout.preferredHeight: composeDialog.editorHeight
                    implicitHeight: composeDialog.editorHeight

                    TextArea {
                        id: composeField
                        objectName: "composeField"
                        anchors.fill: parent
                        placeholderText: qsTr("What's on your mind?")
                        placeholderTextColor: win.muted
                        color: win.fg
                        font.pixelSize: win.fontSize("title", 15)
                        wrapMode: TextEdit.Wrap
                        selectByMouse: true
                        readOnly: backend.publishing || backend.uploading
                        background: Rectangle {
                            color: win.panel
                            border.width: 1
                            border.color: composeField.activeFocus ? win.accentColor : win.line
                        }
                        onTextChanged: {
                            if (backend.error !== "")
                                backend.clearError()
                        }
                    }

                    Item {
                        id: composeResizeGrip
                        objectName: "composeResizeGrip"
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        width: Math.max(20, Math.round(22 * win.layoutScale))
                        height: width
                        z: 2

                        PlainLabel {
                            anchors.centerIn: parent
                            text: "◢"
                            color: composeResizeGripMouse.containsMouse || composeResizeGripMouse.pressed
                                   ? win.accentColor : win.muted
                            font.pixelSize: win.fontSize("body-small", 11)
                        }

                        MouseArea {
                            id: composeResizeGripMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.SizeFDiagCursor
                            property real startX: 0
                            property real startY: 0
                            property real startWidth: 0
                            property real startHeight: 0
                            onPressed: function(mouse) {
                                var point = mapToItem(win.contentItem, mouse.x, mouse.y)
                                startX = point.x
                                startY = point.y
                                startWidth = composeDialog.editorWidth
                                startHeight = composeDialog.editorHeight
                                mouse.accepted = true
                            }
                            onPositionChanged: function(mouse) {
                                if (!pressed)
                                    return
                                var point = mapToItem(win.contentItem, mouse.x, mouse.y)
                                var dx = point.x - startX
                                var dy = point.y - startY
                                var chrome = composeBody.implicitHeight - composeDialog.editorHeight
                                var maxHeight = Math.max(composeDialog.minimumEditorHeight,
                                                         win.dialogMaxHeight - chrome)
                                composeDialog.customEditorWidth = Math.max(
                                    composeDialog.minimumEditorWidth,
                                    Math.min(win.dialogMaxWidth, startWidth + dx))
                                composeDialog.customEditorHeight = Math.max(
                                    composeDialog.minimumEditorHeight,
                                    Math.min(maxHeight, startHeight + dy))
                            }
                            onDoubleClicked: {
                                composeDialog.customEditorWidth = -1
                                composeDialog.customEditorHeight = -1
                            }
                        }
                    }
                }

                PlainLabel {
                    Layout.fillWidth: true
                    visible: backend.publishing
                    text: qsTr("Publishing…")
                    color: win.accentColor
                    font.pixelSize: win.fontSize("body", 12)
                }

                PlainLabel {
                    objectName: "composeUploadStatus"
                    Layout.fillWidth: true
                    visible: backend.uploading
                    text: {
                        var percent = Math.round(backend.uploadProgress * 100)
                        return percent > 0 ? qsTr("Uploading…") + " " + percent + "%"
                                           : qsTr("Uploading…")
                    }
                    color: win.accentColor
                    font.pixelSize: win.fontSize("body", 12)
                }

                PlainLabel {
                    id: composeError
                    objectName: "composeError"
                    Layout.fillWidth: true
                    visible: backend.error !== "" && !backend.publishing
                    text: backend.error
                    color: win.accentColor
                    wrapMode: Text.Wrap
                    font.pixelSize: win.fontSize("body", 12)
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 8

                    PanelButton {
                        id: sensitiveButton
                        objectName: "sensitiveButton"
                        text: composeDialog.sensitive ? qsTr("Sensitive") : qsTr("Mark sensitive")
                        highlighted: composeDialog.sensitive
                        focusPolicy: Qt.NoFocus
                        enabled: !backend.publishing
                        onClicked: composeDialog.sensitive = !composeDialog.sensitive
                    }
                    PanelButton {
                        id: protectedButton
                        objectName: "protectedButton"
                        text: composeDialog.protectedEvent ? qsTr("Protected") : qsTr("Mark protected")
                        highlighted: composeDialog.protectedEvent
                        focusPolicy: Qt.NoFocus
                        enabled: !backend.publishing && !backend.uploading
                        onClicked: composeDialog.protectedEvent = !composeDialog.protectedEvent
                    }
                    PanelButton {
                        id: uploadButton
                        objectName: "uploadButton"
                        visible: win.composeTarget === ""
                        text: backend.uploading ? qsTr("Uploading…") : qsTr("Upload file")
                        focusPolicy: Qt.NoFocus
                        enabled: !backend.publishing && !backend.uploading
                        onClicked: uploadFileDialog.open()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Item { Layout.fillWidth: true }

                    PanelButton {
                        id: cancelComposeButton
                        objectName: "cancelComposeButton"
                        text: qsTr("Cancel")
                        enabled: !backend.publishing && !backend.uploading
                        focusPolicy: Qt.NoFocus
                        onClicked: composeDialog.reject()
                    }
                    PanelButton {
                        id: publishButton
                        objectName: "publishButton"
                        text: backend.publishing ? qsTr("Publishing…") : qsTr("Publish")
                        highlighted: true
                        enabled: !backend.publishing && !backend.uploading && win.composeDirty
                        focusPolicy: Qt.NoFocus
                        onClicked: composeDialog.tryPublish()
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
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        onOpened: keepWritingButton.forceActiveFocus()
        onRejected: {
            // Dismissing keeps the draft: re-open the editor with it.
            Qt.callLater(function() {
                composeDialog.open()
            })
        }

        Flickable {
            id: discardFlick
            implicitWidth: discardBody.implicitWidth
            implicitHeight: Math.min(discardBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: discardBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(discardFlick, event, false) }

            ScrollBar.vertical: ScrollBar {
                policy: discardFlick.contentHeight > discardFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: discardBody
                width: discardFlick.width - discardFlick.gutter
                implicitWidth: Math.min(Math.round(380 * win.layoutScale), win.dialogMaxWidth)
                spacing: 14
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: qsTr("Discard this note?")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }
                PlainLabel {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Your note hasn't been published. Discard it?")
                    color: win.muted
                    font.pixelSize: win.fontSize("subtitle", 13)
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Item { Layout.fillWidth: true }

                    PanelButton {
                        id: keepWritingButton
                        objectName: "keepWritingButton"
                        text: qsTr("Keep writing")
                        focusPolicy: Qt.TabFocus
                        onClicked: discardDialog.reject()
                    }
                    PanelButton {
                        id: discardButton
                        objectName: "discardButton"
                        text: qsTr("Discard")
                        highlighted: true
                        focusPolicy: Qt.TabFocus
                        onClicked: {
                            composeField.text = ""
                            composeSubject.text = ""
                            composeDialog.composeAttachments = []
                            composeDialog.protectedEvent = false
                            backend.cancelReply()
                            backend.cancelComment()
                            discardDialog.accept()
                        }
                    }
                }
            }
        }
    }

    Dialog {
        id: profileDialog
        objectName: "profileDialog"
        property string pubkey: ""
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }

        Flickable {
            id: profileFlick
            objectName: "profileFlick"
            implicitWidth: profileBody.implicitWidth
            implicitHeight: Math.min(profileBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: profileBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(profileFlick, event, false) }

            ScrollBar.vertical: ScrollBar {
                policy: profileFlick.contentHeight > profileFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: profileBody
                width: profileFlick.width - profileFlick.gutter
                implicitWidth: Math.min(Math.round(460 * win.layoutScale), win.dialogMaxWidth)
                spacing: 14
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 14

                    Avatar {
                        id: profileAvatar
                        objectName: "profileAvatar"
                        Layout.preferredWidth: Math.round(72 * win.layoutScale)
                        Layout.preferredHeight: Math.round(72 * win.layoutScale)
                        size: Math.round(72 * win.layoutScale)
                        source: win.profileData.avatar || ""
                        initial: win.profileData.initial || "?"
                        own: win.profileData.own === true
                        panelColor: win.panel
                        lineColor: win.line
                        textColor: win.fg
                        accentColor: win.accentColor
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 3

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            PlainLabel {
                                objectName: "profileName"
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: win.profileData.displayName || win.profileData.author || ""
                                font.pixelSize: win.fontSize("heading", 18)
                                font.bold: true
                            }
                            Rectangle {
                                objectName: "profileNip05Badge"
                                visible: (win.profileData.nip05 || "") !== ""
                                Layout.preferredWidth: Math.round(17 * win.layoutScale)
                                Layout.preferredHeight: Math.round(17 * win.layoutScale)
                                radius: width / 2
                                color: win.selectedBg
                                border.color: win.line
                                border.width: 1

                                PlainLabel {
                                    anchors.centerIn: parent
                                    text: "✓"
                                    color: win.accentColor
                                    font.bold: true
                                    font.pixelSize: Math.max(9, Math.round(10 * win.layoutScale))
                                }
                            }
                        }

                        PlainLabel {
                            objectName: "profileNip05"
                            Layout.fillWidth: true
                            visible: (win.profileData.nip05 || "") !== ""
                            elide: Text.ElideRight
                            text: visible ? win.handleFor(win.profileData.nip05) : ""
                            color: win.accentColor
                            font.pixelSize: win.fontSize("subtitle", 13)
                        }
                        PlainLabel {
                            objectName: "profileNpub"
                            Layout.fillWidth: true
                            elide: Text.ElideMiddle
                            text: backend.shortKey(win.profileData.npub || "")
                            color: win.muted
                            font.pixelSize: win.fontSize("body", 12)

                            MouseArea {
                                anchors.fill: parent
                                cursorShape: Qt.PointingHandCursor
                                onClicked: backend.copyText(win.profileData.npub || "")
                            }
                        }
                        PlainLabel {
                            objectName: "profileStatus"
                            Layout.fillWidth: true
                            visible: (win.profileData.status || "") !== ""
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                            text: visible ? qsTr("Status: %1").arg(win.profileData.status) : ""
                            color: win.accentColor
                            font.pixelSize: win.fontSize("body", 12)
                        }
                    }
                }

                PlainLabel {
                    objectName: "profileAbout"
                    Layout.fillWidth: true
                    visible: (win.profileData.about || "") !== ""
                    wrapMode: Text.Wrap
                    text: visible ? win.profileData.about : ""
                    font.pixelSize: win.fontSize("subtitle", 13)
                    lineHeight: 1.25
                }

                PlainLabel {
                    objectName: "profileWebsite"
                    Layout.fillWidth: true
                    visible: (win.profileData.website || "") !== ""
                    elide: Text.ElideMiddle
                    text: visible ? win.profileData.website : ""
                    color: win.accentColor
                    font.pixelSize: win.fontSize("body", 13)

                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: backend.openUrl(win.profileData.website || "")
                    }
                }

                PlainLabel {
                    objectName: "profileJoined"
                    Layout.fillWidth: true
                    visible: (win.profileData.createdAt || 0) > 0
                    text: visible ? qsTr("Joined %1").arg(win.formatJoined(win.profileData.createdAt)) : ""
                    color: win.muted
                    font.pixelSize: win.fontSize("body", 12)
                }

                Flow {
                    objectName: "profileBadges"
                    Layout.fillWidth: true
                    spacing: 8
                    visible: (((win.profileData.badges || []).length) > 0)

                    Repeater {
                        model: win.profileData.badges || []
                        delegate: Rectangle {
                            id: badgeCard
                            required property var modelData
                            height: badgeRow.implicitHeight + 12
                            width: badgeRow.implicitWidth + 16
                            color: win.panel
                            border.color: win.line
                            border.width: 1

                            RowLayout {
                                id: badgeRow
                                anchors.centerIn: parent
                                spacing: 6

                                Image {
                                    objectName: "badgeImage"
                                    visible: (badgeCard.modelData.image || "") !== ""
                                    Layout.preferredWidth: Math.round(24 * win.layoutScale)
                                    Layout.preferredHeight: Math.round(24 * win.layoutScale)
                                    source: visible ? badgeCard.modelData.image : ""
                                    asynchronous: true
                                    cache: true
                                    fillMode: Image.PreserveAspectFit
                                    sourceSize.width: Math.max(48, Math.round(48 * win.layoutScale))
                                }
                                PlainLabel {
                                    objectName: "badgeName"
                                    text: badgeCard.modelData.name || ""
                                    font.bold: true
                                    font.pixelSize: win.fontSize("body-small", 11)
                                }
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: win.line
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    PanelButton {
                        id: profileTimelineButton
                        objectName: "profileTimelineButton"
                        visible: (win.profileData.pubkey || "") !== "" && win.profileData.own !== true
                        text: qsTr("User timeline")
                        focusPolicy: Qt.NoFocus
                        onClicked: {
                            var pubkey = win.profileData.pubkey || ""
                            profileDialog.close()
                            backend.viewUserTimeline(pubkey)
                        }
                    }
                    PanelButton {
                        id: profileMessageButton
                        objectName: "profileMessageButton"
                        visible: (win.profileData.pubkey || "") !== "" && backend.canPublish
                        text: qsTr("Message")
                        focusPolicy: Qt.NoFocus
                        onClicked: {
                            var pubkey = win.profileData.pubkey || ""
                            profileDialog.close()
                            win.openDirectMessage(pubkey)
                        }
                    }
                    PanelButton {
                        id: profileMuteButton
                        objectName: "profileMuteButton"
                        visible: (win.profileData.pubkey || "") !== "" && win.profileData.own !== true
                                 && backend.canPublish
                        text: win.profileData.muted === true ? qsTr("Unmute") : qsTr("Mute")
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.toggleMutePubkey(win.profileData.pubkey || "")
                    }
                    Item { Layout.fillWidth: true }
                    PanelButton {
                        id: closeProfileButton
                        objectName: "closeProfileButton"
                        text: qsTr("Close")
                        focusPolicy: Qt.NoFocus
                        onClicked: profileDialog.close()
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
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        property bool revealSecret: false
        onOpened: {
            backend.clearError()
            revealSecret = false
            statusField.text = backend.identityProfile.status || ""
            importField.forceActiveFocus()
            Qt.callLater(win.ensureFocusVisible)
        }

        Flickable {
            id: identityFlick
            objectName: "identityFlick"
            implicitWidth: identityBody.implicitWidth
            implicitHeight: Math.min(identityBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: identityBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(identityFlick, event, false) }
            // Layout changes move the focused field and error label; wait
            // until the new geometry settles before scrolling to them.
            onContentHeightChanged: Qt.callLater(win.ensureDialogVisible)
            onHeightChanged: Qt.callLater(win.ensureDialogVisible)

            ScrollBar.vertical: ScrollBar {
                policy: identityFlick.contentHeight > identityFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: identityBody
                width: identityFlick.width - identityFlick.gutter
                implicitWidth: Math.min(Math.round(600 * win.layoutScale), win.dialogMaxWidth)
                spacing: 12
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: qsTr("Identity")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    visible: backend.hasIdentity

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        Avatar {
                            objectName: "identityAvatar"
                            Layout.preferredWidth: Math.round(40 * win.layoutScale)
                            Layout.preferredHeight: Math.round(40 * win.layoutScale)
                            size: Math.round(40 * win.layoutScale)
                            source: backend.identityProfile.avatar || ""
                            initial: backend.identityProfile.initial || "?"
                            own: true
                            panelColor: win.panel
                            lineColor: win.line
                            textColor: win.fg
                            accentColor: win.accentColor
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1

                            PlainLabel {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: backend.displayName
                                font.pixelSize: win.fontSize("heading", 16)
                                font.bold: true
                            }
                            PlainLabel {
                                Layout.fillWidth: true
                                visible: (backend.identityProfile.nip05 || "") !== ""
                                elide: Text.ElideRight
                                text: visible ? win.handleFor(backend.identityProfile.nip05) : ""
                                color: win.muted
                                font.pixelSize: win.fontSize("body", 12)
                            }
                        }
                    }

                    PlainLabel {
                        text: qsTr("Public key (npub)")
                        color: win.muted
                        font.pixelSize: win.fontSize("body", 12)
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
                            font.pixelSize: win.fontSize("body-small", 11)
                        }
                        PanelButton {
                            id: copyNpubButton
                            objectName: "copyNpubButton"
                            text: qsTr("Copy")
                            focusPolicy: Qt.NoFocus
                            onClicked: backend.copyText(backend.npub)
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        visible: backend.canPublish

                        PlainLabel {
                            text: qsTr("Secret key (nsec)")
                            color: win.muted
                            font.pixelSize: win.fontSize("body", 12)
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
                                font.pixelSize: win.fontSize("body-small", 11)
                            }
                            PanelButton {
                                id: revealButton
                                text: identityDialog.revealSecret ? qsTr("Hide") : qsTr("Show")
                                focusPolicy: Qt.NoFocus
                                onClicked: identityDialog.revealSecret = !identityDialog.revealSecret
                            }
                            PanelButton {
                                id: copyNsecButton
                                objectName: "copyNsecButton"
                                text: qsTr("Copy")
                                focusPolicy: Qt.NoFocus
                                onClicked: backend.copyText(backend.nsec)
                            }
                        }
                    }

                    PlainLabel {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: backend.readOnly
                        text: qsTr("This is a public key only. Import your nsec key to publish notes and follow people.")
                        color: win.accentColor
                        font.pixelSize: win.fontSize("body", 12)
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        visible: backend.canPublish

                        PlainLabel {
                            text: qsTr("Status (NIP-38)")
                            color: win.muted
                            font.pixelSize: win.fontSize("body", 12)
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            TextField {
                                id: statusField
                                objectName: "identityStatusField"
                                Layout.fillWidth: true
                                placeholderText: qsTr("What are you up to?")
                                placeholderTextColor: win.muted
                                color: win.fg
                                font.pixelSize: win.fontSize("body", 12)
                                selectByMouse: true
                                onAccepted: backend.setStatus(statusField.text)
                            }
                            PanelButton {
                                id: setStatusButton
                                objectName: "setStatusButton"
                                text: qsTr("Set status")
                                focusPolicy: Qt.NoFocus
                                onClicked: backend.setStatus(statusField.text)
                            }
                        }
                    }

                    PlainLabel {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("Your secret key is stored only on this computer. Back it up somewhere safe.")
                        color: win.muted
                        font.pixelSize: win.fontSize("body", 12)
                    }
                }

                PlainLabel {
                    Layout.fillWidth: true
                    visible: backend.hasIdentity && backend.mutedAuthors.length > 0
                    text: qsTr("Muted authors")
                    color: win.muted
                    font.pixelSize: win.fontSize("body", 12)
                }
                Repeater {
                    model: backend.hasIdentity ? backend.mutedAuthors : []
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 8

                        PlainLabel {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            text: modelData.displayName || modelData.shortNpub || ""
                            font.pixelSize: win.fontSize("body", 12)
                        }
                        PanelButton {
                            objectName: "unmuteAuthorButton"
                            text: qsTr("Unmute")
                            focusPolicy: Qt.NoFocus
                            onClicked: backend.toggleMutePubkey(modelData.pubkey || "")
                        }
                    }
                }

                PlainLabel {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: !backend.hasIdentity
                    text: qsTr("No identity yet. Create one to write notes, or import a key you already have.")
                    color: win.muted
                    font.pixelSize: win.fontSize("subtitle", 13)
                }

                PlainLabel {
                    text: qsTr("Import a key")
                    color: win.muted
                    font.pixelSize: win.fontSize("body", 12)
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    TextField {
                        id: importField
                        objectName: "importField"
                        Layout.fillWidth: true
                        placeholderText: qsTr("nsec1… or npub1…")
                        font.pixelSize: win.fontSize("body", 12)
                        onAccepted: identityDialog.tryImport()
                    }
                    PanelButton {
                        id: importKeyButton
                        objectName: "importButton"
                        text: qsTr("Import")
                        highlighted: true
                        focusPolicy: Qt.NoFocus
                        onClicked: identityDialog.tryImport()
                    }
                }

                PlainLabel {
                    text: qsTr("Encrypted key (NIP-49)")
                    color: win.muted
                    font.pixelSize: win.fontSize("body", 12)
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    TextField {
                        id: ncryptPasswordField
                        objectName: "ncryptPasswordField"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Password")
                        echoMode: TextInput.Password
                        font.pixelSize: win.fontSize("body", 12)
                    }
                    PanelButton {
                        id: exportNcryptButton
                        objectName: "exportNcryptButton"
                        visible: backend.canPublish
                        text: qsTr("Export")
                        focusPolicy: Qt.NoFocus
                        onClicked: {
                            var token = backend.exportNcryptsec(ncryptPasswordField.text)
                            if (token !== "")
                                backend.copyText(token)
                        }
                    }
                }
                TextField {
                    id: ncryptField
                    objectName: "ncryptField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("ncryptsec1…")
                    font.pixelSize: win.fontSize("body-small", 11)
                    selectByMouse: true
                }
                PanelButton {
                    id: importNcryptButton
                    objectName: "importNcryptButton"
                    text: qsTr("Import encrypted key")
                    focusPolicy: Qt.NoFocus
                    onClicked: {
                        if (backend.importNcryptsec(ncryptField.text, ncryptPasswordField.text)) {
                            ncryptField.text = ""
                            ncryptPasswordField.text = ""
                            identityDialog.close()
                        }
                    }
                }

                PlainLabel {
                    id: identityError
                    objectName: "identityError"
                    Layout.fillWidth: true
                    visible: backend.error !== ""
                    text: backend.error
                    color: win.accentColor
                    wrapMode: Text.Wrap
                    font.pixelSize: win.fontSize("body", 12)
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    PanelButton {
                        id: newIdentityButton
                        objectName: "newIdentityButton"
                        visible: backend.hasIdentity
                        text: qsTr("New identity")
                        focusPolicy: Qt.NoFocus
                        onClicked: identityConfirmDialog.ask("new")
                    }
                    PanelButton {
                        id: logoutButton
                        objectName: "logoutButton"
                        visible: backend.hasIdentity
                        text: qsTr("Log out")
                        focusPolicy: Qt.NoFocus
                        onClicked: identityConfirmDialog.ask("logout")
                    }
                    Item { Layout.fillWidth: true }
                    PanelButton {
                        id: closeIdentityButton
                        objectName: "closeIdentityButton"
                        text: qsTr("Close")
                        focusPolicy: Qt.NoFocus
                        onClicked: identityDialog.close()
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
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        property string action: "new"
        function ask(what) {
            action = what
            open()
        }
        onOpened: cancelIdentityButton.forceActiveFocus()

        Flickable {
            id: identityConfirmFlick
            implicitWidth: identityConfirmBody.implicitWidth
            implicitHeight: Math.min(identityConfirmBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: identityConfirmBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(identityConfirmFlick, event, false) }

            ScrollBar.vertical: ScrollBar {
                policy: identityConfirmFlick.contentHeight > identityConfirmFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: identityConfirmBody
                width: identityConfirmFlick.width - identityConfirmFlick.gutter
                implicitWidth: Math.min(Math.round(420 * win.layoutScale), win.dialogMaxWidth)
                spacing: 14
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: identityConfirmDialog.action === "new" ? qsTr("Replace your identity?") : qsTr("Log out?")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }
                PlainLabel {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: identityConfirmDialog.action === "new"
                          ? qsTr("This computer only holds your current secret key. If you haven't backed up its nsec key, it will be lost.")
                          : qsTr("Make sure you have copied your nsec key first. Logging out removes the identity from this computer.")
                    color: win.muted
                    font.pixelSize: win.fontSize("subtitle", 13)
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Item { Layout.fillWidth: true }

                    PanelButton {
                        id: cancelIdentityButton
                        objectName: "cancelIdentityButton"
                        text: qsTr("Cancel")
                        focusPolicy: Qt.TabFocus
                        onClicked: identityConfirmDialog.reject()
                    }
                    PanelButton {
                        id: confirmIdentityButton
                        objectName: "confirmIdentityButton"
                        text: identityConfirmDialog.action === "new" ? qsTr("Replace") : qsTr("Log out")
                        highlighted: true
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
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        onOpened: {
            backend.clearError()
            backend.requestRelayInfo()
            relayField.forceActiveFocus()
            Qt.callLater(win.ensureFocusVisible)
        }

        function tryAdd() {
            if (backend.addRelay(relayField.text))
                relayField.text = ""
        }

        Flickable {
            id: relaysFlick
            objectName: "relaysFlick"
            implicitWidth: relaysBody.implicitWidth
            implicitHeight: Math.min(relaysBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: relaysBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(relaysFlick, event, false) }
            // Layout changes move the focused field and error label; wait
            // until the new geometry settles before scrolling to them.
            onContentHeightChanged: Qt.callLater(win.ensureDialogVisible)
            onHeightChanged: Qt.callLater(win.ensureDialogVisible)

            ScrollBar.vertical: ScrollBar {
                policy: relaysFlick.contentHeight > relaysFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: relaysBody
                width: relaysFlick.width - relaysFlick.gutter
                implicitWidth: Math.min(Math.round(520 * win.layoutScale), win.dialogMaxWidth)
                spacing: 12
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: qsTr("Relays")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }
                PlainLabel {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Notes are read from and published to these relays.")
                    color: win.muted
                    font.pixelSize: win.fontSize("subtitle", 13)
                }

                ListView {
                    id: relayList
                    objectName: "relayList"
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(Math.round(240 * win.layoutScale), Math.max(Math.round(44 * win.layoutScale), backend.relays.length * Math.round(40 * win.layoutScale)))
                    clip: true
                    model: backend.relays
                    spacing: 2

                    delegate: Rectangle {
                        required property var modelData
                        width: ListView.view.width
                        height: Math.round(40 * win.layoutScale)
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
                                color: modelData.connected ? win.accentColor : win.muted
                            }
                            PlainLabel {
                                Layout.fillWidth: true
                                elide: Text.ElideRight
                                text: modelData.url
                                font.pixelSize: win.fontSize("subtitle", 13)
                            }
                            PlainLabel {
                                text: modelData.connected ? qsTr("connected") : qsTr("offline")
                                color: win.muted
                                font.pixelSize: win.fontSize("body", 12)
                            }
                            ToolButton {
                                text: "×"
                                font.pixelSize: win.fontSize("heading", 16)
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
                        font.pixelSize: win.fontSize("body", 12)
                        onAccepted: relaysDialog.tryAdd()
                    }
                    PanelButton {
                        id: addRelayButton
                        objectName: "addRelayButton"
                        text: qsTr("Add")
                        highlighted: true
                        focusPolicy: Qt.NoFocus
                        onClicked: relaysDialog.tryAdd()
                    }
                }

                PlainLabel {
                    objectName: "relayInfoList"
                    Layout.fillWidth: true
                    visible: backend.relayInfo.length > 0
                    wrapMode: Text.Wrap
                    color: win.muted
                    font.pixelSize: win.fontSize("body", 12)
                    text: {
                        var lines = []
                        var entries = backend.relayInfo || []
                        for (var i = 0; i < entries.length; ++i) {
                            var info = entries[i]
                            var line = info.url || ""
                            if (info.name)
                                line += " · " + info.name
                            if (info.supportedNips && info.supportedNips.length > 0)
                                line += " · NIP-" + info.supportedNips.join(", NIP-")
                            if (info.authRequired)
                                line += " · " + qsTr("auth required")
                            lines.push(line)
                        }
                        return lines.join("\n")
                    }
                }

                PlainLabel {
                    id: relaysError
                    objectName: "relaysError"
                    Layout.fillWidth: true
                    visible: backend.error !== ""
                    text: backend.error
                    color: win.accentColor
                    wrapMode: Text.Wrap
                    font.pixelSize: win.fontSize("body", 12)
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    PanelButton {
                        id: publishRelayListButton
                        objectName: "publishRelayListButton"
                        visible: backend.canPublish
                        text: backend.relayListPublished ? qsTr("Relay list published") : qsTr("Publish relay list")
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.publishRelayList()
                    }

                    Item { Layout.fillWidth: true }

                    PanelButton {
                        id: closeRelaysButton
                        objectName: "closeRelaysButton"
                        text: qsTr("Close")
                        focusPolicy: Qt.NoFocus
                        onClicked: relaysDialog.close()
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
        padding: win.dialogPadding
        closePolicy: Popup.CloseOnEscape
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }
        onOpened: cancelQuitButton.forceActiveFocus()

        Flickable {
            id: quitFlick
            implicitWidth: quitBody.implicitWidth
            implicitHeight: Math.min(quitBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: quitBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(quitFlick, event, false) }

            ScrollBar.vertical: ScrollBar {
                policy: quitFlick.contentHeight > quitFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: quitBody
                width: quitFlick.width - quitFlick.gutter
                implicitWidth: Math.min(Math.round(420 * win.layoutScale), win.dialogMaxWidth)
                spacing: 14
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: qsTr("Quit while publishing?")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }
                PlainLabel {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("A note is still being sent to the relays. If you quit now it may not arrive.")
                    color: win.muted
                    font.pixelSize: win.fontSize("subtitle", 13)
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 10

                    Item { Layout.fillWidth: true }

                    PanelButton {
                        id: cancelQuitButton
                        objectName: "cancelQuitButton"
                        text: qsTr("Wait")
                        focusPolicy: Qt.TabFocus
                        onClicked: quitDialog.reject()
                    }
                    PanelButton {
                        id: confirmQuitButton
                        objectName: "confirmQuitButton"
                        text: qsTr("Quit anyway")
                        highlighted: true
                        focusPolicy: Qt.TabFocus
                        onClicked: Qt.quit()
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
        padding: win.dialogPadding
        background: Rectangle {
            color: win.bg
            border.color: win.line
            border.width: 1
        }

        onOpened: {
            helpFlick.contentY = 0
            helpFlick.forceActiveFocus()
        }

        Flickable {
            id: helpFlick
            objectName: "helpFlick"
            focus: true
            implicitWidth: helpBody.implicitWidth
            implicitHeight: Math.min(helpBody.implicitHeight, win.dialogMaxHeight)
            contentWidth: width
            contentHeight: helpBody.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            readonly property real gutter: contentHeight > height ? win.scrollGutter : 0
            Keys.onPressed: function(event) { win.handleScrollKeys(helpFlick, event, true) }

            ScrollBar.vertical: ScrollBar {
                policy: helpFlick.contentHeight > helpFlick.height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
            }

            ColumnLayout {
                id: helpBody
                width: helpFlick.width - helpFlick.gutter
                implicitWidth: Math.min(Math.round(520 * win.layoutScale), win.dialogMaxWidth)
                spacing: 10
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                PlainLabel {
                    Layout.fillWidth: true
                    text: qsTr("Keyboard shortcuts")
                    font.pixelSize: win.fontSize("heading", 18)
                    font.bold: true
                }

                Repeater {
                    model: [
                        { keys: "Space / N", action: qsTr("Write a new note") },
                        { keys: "Up / Down / K / J", action: qsTr("Move through the notes") },
                        { keys: "Home / End", action: qsTr("Jump to the first or last note") },
                        { keys: "Return", action: qsTr("Read the selected note full screen") },
                        { keys: "F", action: qsTr("Follow or unfollow the author") },
                        { keys: "P", action: qsTr("Open the selected author's profile") },
                        { keys: "T", action: qsTr("Switch between your feed and the public timeline") },
                        { keys: "U", action: qsTr("View the selected note's author timeline") },
                        { keys: "Shift+R", action: qsTr("Reply to the selected note") },
                        { keys: "Shift+C", action: qsTr("Comment on the selected note (NIP-22)") },
                        { keys: "B", action: qsTr("Bookmark or unbookmark the selected note (NIP-51)") },
                        { keys: "Shift+B", action: qsTr("Show or leave bookmarks") },
                        { keys: "H", action: qsTr("Highlight the selected note (NIP-84)") },
                        { keys: "X", action: qsTr("Mute or unmute the selected author (NIP-51)") },
                        { keys: "E", action: qsTr("Report the selected note (NIP-56)") },
                        { keys: "C", action: qsTr("Copy the selected note's text") },
                        { keys: "/", action: qsTr("Search notes on relays (NIP-50)") },
                        { keys: "M", action: qsTr("Send a private message to the author") },
                        { keys: "R", action: qsTr("Manage relays") },
                        { keys: "I", action: qsTr("Identity and keys") },
                        { keys: "Ctrl+Return", action: qsTr("Publish the note from the editor") },
                        { keys: "Esc", action: qsTr("Close a dialog, dismiss an error, clear a filter, or leave full-screen reading") },
                        { keys: "#tag", action: qsTr("Show all notes with that hashtag") },
                        { keys: "?", action: qsTr("Show or hide the shortcuts") },
                        { keys: "Q", action: qsTr("Quit") }
                    ]
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        spacing: 20

                        PlainLabel {
                            Layout.preferredWidth: Math.round(132 * win.layoutScale)
                            text: modelData.keys
                            color: win.accentColor
                            font.bold: true
                            font.pixelSize: win.fontSize("subtitle", 13)
                        }
                        PlainLabel {
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            text: modelData.action
                            font.pixelSize: win.fontSize("subtitle", 13)
                        }
                    }
                }
            }
        }
    }

    // Frameless chrome: the 2px accent outline and bottom-right resize grip.
    Rectangle {
        z: 100
        anchors.fill: parent
        color: "transparent"
        border.width: 2
        border.color: win.accentColor
    }

    MouseArea {
        objectName: "windowResizeGrip"
        z: 110
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        width: 18
        height: 18
        cursorShape: Qt.SizeFDiagCursor
        onPressed: win.startSystemResize(Qt.RightEdge | Qt.BottomEdge)

        PlainLabel {
            anchors.centerIn: parent
            text: "◢"
            color: win.muted
            font.pixelSize: win.fontSize("caption", 12)
        }
    }
}
