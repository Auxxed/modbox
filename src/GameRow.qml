import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One game in the sidebar.
ListRow {
    id: row
    required property var modelData
    readonly property int modsOn: modelData.activeProfile === "Vanilla" ? 0 : (modelData.enabledModCount || 0)
    readonly property bool modsInGame: modsOn > 0 && modelData.deployedProfile === modelData.activeProfile

    Layout.fillWidth: true
    implicitHeight: 54
    selected: modelData.id === backend.selectedGameId

    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: backend.selectGameById(row.modelData.id)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 10
        anchors.topMargin: 7
        anchors.bottomMargin: 7
        spacing: 2

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            Label {
                Layout.fillWidth: true
                text: row.modelData.title
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft // set, so that it mirrors in Arabic
                font.pixelSize: 14
                font.bold: row.selected
                elide: Text.ElideRight
            }
            Rectangle {
                visible: row.modsInGame
                Layout.preferredWidth: 8
                Layout.preferredHeight: 8
                radius: 4
                color: theme.readable(theme.colors.green, row.surface)
            }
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
}
