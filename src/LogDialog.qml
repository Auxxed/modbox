import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Dialog {
    id: dialog
    property int logIndex: 0
    property var logs: []
    property var snippet: ({})

    function openLog() {
        logIndex = 0
        refresh()
        open()
    }

    function refresh() {
        logs = backend.discoverLoaderLogs()
        if (logs.length === 0) {
            snippet = ({ ok: false, text: "", truncated: false })
            return
        }
        if (logIndex >= logs.length)
            logIndex = 0
        snippet = backend.readLoaderLog(logIndex)
        Qt.callLater(scrollToBottom)
    }

    function scrollToBottom() {
        if (!logScroll.contentItem)
            return
        const flick = logScroll.contentItem
        flick.contentY = Math.max(0, flick.contentHeight - flick.height)
    }

    onOpened: Qt.callLater(scrollToBottom)

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(760, (parent ? parent.width : 760) - 32)
    height: Math.min(560, (parent ? parent.height : 560) - 32)
    padding: 0
    modal: true
    closePolicy: Popup.CloseOnEscape
    Material.roundedScale: theme.radius

    background: Rectangle {
        color: theme.background
        border.color: theme.outline
        radius: theme.radius
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

    header: Item {
        implicitHeight: headCol.implicitHeight + 28
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            id: headCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            spacing: 4

            RowLayout {
                Layout.fillWidth: true
                spacing: 10
                Label {
                    objectName: "logDialogTitle"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: qsTr("Mod log for %1").arg(backend.currentGame.title || "")
                    textFormat: Text.PlainText
                    font.pixelSize: 18
                    font.bold: true
                    elide: Text.ElideRight
                }
                Choice {
                    visible: dialog.logs.length > 1
                    model: dialog.logs.map(item => item.label)
                    currentIndex: dialog.logIndex
                    onActivated: {
                        dialog.logIndex = currentIndex
                        dialog.refresh()
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("Your home folder name is removed when you copy it, but check the rest before sharing.")
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: theme.secondaryText
                wrapMode: Text.Wrap
            }
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: theme.hairline
        }
    }

    contentItem: Item {
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 8

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                visible: Boolean(dialog.snippet.truncated)
                text: qsTr("Showing the newest lines of the log.")
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: theme.secondaryText
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: Math.min(6, theme.radius)
                color: theme.panel
                border.color: theme.hairline
                clip: true

                ScrollView {
                    id: logScroll
                    objectName: "logDialogScroll"
                    anchors.fill: parent
                    anchors.margins: 8
                    clip: true

                    TextArea {
                        id: logArea
                        objectName: "logDialogText"
                        readOnly: true
                        selectByMouse: true
                        textFormat: Text.PlainText
                        wrapMode: TextEdit.WrapAnywhere
                        font.family: "monospace"
                        font.pixelSize: 12
                        color: theme.foreground
                        background: null
                        text: dialog.logs.length === 0
                              ? qsTr("The mod loader hasn't written anything yet. Start the game once with mods.")
                              : (dialog.snippet.text || qsTr("The log is empty."))
                        onContentHeightChanged: if (dialog.opened) Qt.callLater(dialog.scrollToBottom)
                    }
                }
            }
        }
    }

    footer: ColumnLayout {
        spacing: 0
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: theme.hairline
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 16
            Layout.topMargin: 12
            Layout.bottomMargin: 12
            spacing: 8

            AccentButton {
                flat: true
                text: qsTr("Refresh")
                onClicked: dialog.refresh()
            }

            Item { Layout.fillWidth: true }

            AccentButton {
                objectName: "logCopyButton"
                enabled: dialog.logs.length > 0 && (dialog.snippet.text || "") !== ""
                text: qsTr("Copy log")
                onClicked: backend.copyLoaderLog(dialog.snippet.text || "")
            }

            AccentButton {
                objectName: "logCloseButton"
                highlighted: true
                text: qsTr("Close")
                onClicked: dialog.close()
            }
        }
    }
}
