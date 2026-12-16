import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Dialog {
    id: dialog
    property string modId: ""
    property var report: ({})

    function openFor(id) {
        modId = id
        refresh()
        if ((report.items || []).length > 0)
            open()
    }

    function refresh() {
        if (modId === "") {
            report = ({})
            return
        }
        report = backend.inspectModConflicts(modId)
        if (opened && (report.items || []).length === 0)
            close()
    }

    Connections {
        target: backend
        function onProfileStateChanged() {
            if (dialog.opened)
                dialog.refresh()
        }
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(680, (parent ? parent.width : 680) - 32)
    height: Math.min(540, (parent ? parent.height : 540) - 32)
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

            Label {
                objectName: "conflictDialogTitle"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("File overlaps for %1").arg(dialog.report.modName || "")
                textFormat: Text.PlainText
                font.pixelSize: 18
                font.bold: true
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("When two mods bring the same file, the one further down the list wins. Pick which mod should take priority.")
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

        ListView {
            id: conflictList
            objectName: "conflictList"
            anchors.fill: parent
            anchors.margins: 16
            clip: true
            spacing: 8
            model: dialog.report.items || []
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Rectangle {
                id: itemCard
                required property var modelData
                width: ListView.view.width
                implicitHeight: itemCol.implicitHeight + 20
                radius: Math.min(6, theme.radius)
                color: theme.panel
                border.color: modelData.isWinner ? theme.hairline : theme.colors.yellow

                ColumnLayout {
                    id: itemCol
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.margins: 10
                    spacing: 6

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            text: itemCard.modelData.path || ""
                            textFormat: Text.PlainText
                            font.family: "monospace"
                            font.pixelSize: 12
                            elide: Text.ElideMiddle
                        }

                        BadgePill {
                            surface: theme.panel
                            text: itemCard.modelData.isWinner
                                  ? qsTr("Wins")
                                  : qsTr("Overridden by %1").arg(itemCard.modelData.winnerName || "")
                            pillColor: itemCard.modelData.isWinner
                                       ? Qt.tint(theme.panel, Qt.alpha(theme.colors.green, 0.22))
                                       : theme.colors.yellow
                            textColor: itemCard.modelData.isWinner
                                       ? theme.readable(theme.colors.green, pillColor)
                                       : theme.textOn(pillColor)
                        }
                    }

                    Flow {
                        Layout.fillWidth: true
                        spacing: 8

                        AccentButton {
                            visible: !itemCard.modelData.isWinner
                            enabled: !backend.busy
                            highlighted: true
                            text: qsTr("Make %1 win").arg(dialog.report.modName || "")
                            onClicked: backend.resolveConflictWinner(dialog.modId, itemCard.modelData.winnerId)
                        }

                        Repeater {
                            model: itemCard.modelData.isWinner ? (itemCard.modelData.others || []) : []
                            delegate: AccentButton {
                                required property var modelData
                                flat: true
                                enabled: !backend.busy
                                text: qsTr("Let %1 win").arg(modelData.name || "")
                                onClicked: backend.resolveConflictWinner(modelData.id, dialog.modId)
                            }
                        }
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

            Item { Layout.fillWidth: true }

            AccentButton {
                objectName: "conflictCloseButton"
                text: qsTr("Close")
                onClicked: dialog.close()
            }
        }
    }
}
