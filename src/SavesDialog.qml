import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

// The copies Modbox made of the selected game's saves, to put one back.
Dialog {
    id: dialog
    objectName: "savesDialog"
    readonly property var backups: backend.saveBackups
    readonly property var folders: backend.saveFolders

    // Moves on while the window is open, so "5 minutes ago" stays true.
    property date now: new Date()
    Timer {
        interval: 30000
        running: true
        repeat: true
        onTriggered: dialog.now = new Date()
    }
    onAboutToShow: now = new Date()

    function when(date, at) {
        const d = new Date(date)
        const now = at || dialog.now
        const minutes = Math.round((now - d) / 60000)
        if (minutes < 1)
            return qsTr("just now")
        if (minutes < 60)
            return qsTr("%Ln minutes ago", "", minutes)
        if (d.toDateString() === now.toDateString())
            return qsTr("today, %1").arg(Qt.formatTime(d, Locale.ShortFormat))
        return Qt.formatDateTime(d, Locale.ShortFormat)
    }
    function why(reason) {
        if (reason === "play")
            return qsTr("before playing")
        if (reason === "restore")
            return qsTr("before older saves were put back")
        return qsTr("by hand")
    }
    function size(bytes) {
        if (bytes >= 1024 * 1024 * 1024)
            return qsTr("%1 GB").arg((bytes / 1073741824).toFixed(1))
        if (bytes >= 1024 * 1024)
            return qsTr("%1 MB").arg((bytes / 1048576).toFixed(1))
        return qsTr("%1 KB").arg(Math.max(1, Math.round(bytes / 1024)))
    }

    title: qsTr("Saves of %1").arg(backend.currentGame.title || "")
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(620, (parent ? parent.width : 620) - 32)
    height: Math.min(560, (parent ? parent.height : 560) - 24)
    padding: 20
    topPadding: 8
    modal: true
    Material.roundedScale: theme.radius
    background: Rectangle {
        color: theme.background
        border.color: theme.outline
        radius: theme.radius
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

    AskDialog {
        id: confirm
        objectName: "restoreQuestion"
        property string backupId: ""
        dangerous: true
        acceptText: qsTr("Put back")
        action: () => {
            backend.restoreSaves(backupId)
            return !backend.statusError
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 13
            color: theme.secondaryText
            text: dialog.folders.length > 0
                  ? qsTr("Modbox copies these saves each time you play from here, when they changed, and keeps the last %1 copies. Putting one back copies the saves there now first.").arg(25)
                  : qsTr("Modbox doesn't know where %1 keeps its saves yet. Play it once and save, then look again.").arg(backend.currentGame.title || "")
        }

        Repeater {
            model: dialog.folders
            delegate: Label {
                required property var modelData
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideMiddle
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: theme.secondaryText
                text: modelData.label + ": " + modelData.path
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 120
            radius: Math.min(8, theme.radius)
            color: theme.panel
            border.color: theme.hairline
            clip: true

            ListView {
                id: list
                objectName: "saveBackupList"
                anchors.fill: parent
                anchors.margins: 8
                spacing: 6
                clip: true
                model: dialog.backups
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                delegate: Rectangle {
                    id: row
                    required property var modelData
                    required property int index
                    width: ListView.view.width
                    height: 54
                    radius: Math.min(4, theme.radius)
                    color: theme.background
                    border.color: theme.hairline

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 12
                        anchors.rightMargin: 8
                        spacing: 10
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                elide: Text.ElideRight
                                textFormat: Text.PlainText
                                font.pixelSize: 14
                                font.bold: row.index === 0
                                text: dialog.when(row.modelData.when, dialog.now) + (row.index === 0 ? "  ·  " + qsTr("newest") : "")
                            }
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                elide: Text.ElideRight
                                textFormat: Text.PlainText
                                font.pixelSize: 12
                                color: theme.secondaryText
                                text: (row.modelData.pack === "Default" ? qsTr("with your mods")
                                       : row.modelData.pack ? qsTr("with %1").arg(row.modelData.pack) : qsTr("without mods"))
                                      + "  ·  " + dialog.why(row.modelData.reason)
                                      + "  ·  " + qsTr("%Ln files", "", row.modelData.files) + ", " + dialog.size(row.modelData.bytes)
                            }
                        }
                        AccentButton {
                            objectName: "restoreButton"
                            enabled: !backend.gameRunning && !backend.busy
                            text: qsTr("Put back")
                            onClicked: {
                                confirm.backupId = row.modelData.id
                                confirm.title = qsTr("Put back the saves from %1?").arg(dialog.when(row.modelData.when))
                                confirm.body = qsTr("Your saves of %1 become what they were then. The saves there now are copied first, so you can come back to them here.").arg(backend.currentGame.title || "")
                                confirm.open()
                            }
                        }
                    }
                }
            }

            Label {
                anchors.centerIn: parent
                width: parent.width - 40
                visible: list.count === 0
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                color: theme.secondaryText
                text: qsTr("No copies yet. Modbox makes one the next time you play from here.")
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            AccentButton {
                objectName: "backUpNow"
                enabled: dialog.folders.length > 0 && !backend.busy
                text: qsTr("Back up now")
                onClicked: backend.backUpSaves()
            }
            AccentButton {
                enabled: dialog.folders.length > 0
                text: qsTr("Open save folder")
                onClicked: backend.openSaveFolder()
            }
            Item { Layout.fillWidth: true }
            AccentButton {
                highlighted: true
                text: qsTr("Close")
                onClicked: dialog.close()
            }
        }
    }
}
