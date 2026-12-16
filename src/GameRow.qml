import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One game in the sidebar.
ListRow {
    id: row
    required property int index
    property var games: []
    property bool near: true // Close enough to the view for its cover to load
    readonly property var modelData: games[index] || { id: "", title: "" }
    readonly property int modsOn: modelData.activeProfile === "Vanilla" ? 0 : (modelData.enabledModCount || 0)
    readonly property bool modsInGame: modsOn > 0 && modelData.deployedProfile === modelData.activeProfile

    Layout.fillWidth: true
    implicitHeight: 56
    selected: modelData.id !== "" && modelData.id === backend.selectedGameId
    hovered: mouse.containsMouse

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: backend.selectGameById(row.modelData.id)
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 10
        spacing: 10

        Picture {
            path: row.modelData.coverPath || ""
            wanted: row.near
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2

            Label {
                Layout.fillWidth: true
                text: row.modelData.title
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft // set, so that it mirrors in Arabic
                font.pixelSize: 13
                font.bold: row.selected
                color: theme.readable(theme.foreground, row.surface)
                elide: Text.ElideRight
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: row.modsInGame ? qsTr("%Ln mods on", "", row.modsOn) : (row.modelData.modHubLabel || "")
                textFormat: Text.PlainText
                font.pixelSize: 11
                elide: Text.ElideRight
                color: theme.readable(row.modsInGame ? theme.colors.green : theme.secondaryText, row.surface)
            }
        }

        Rectangle {
            visible: row.modsInGame
            Layout.preferredWidth: 8
            Layout.preferredHeight: 8
            radius: 4
            color: theme.readable(theme.colors.green, row.surface)
        }
    }
}
