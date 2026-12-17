import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Dialog {
    id: dialog
    signal started()
    readonly property var col: backend.nexusCollection

    function openWithUrl(url) {
        urlField.text = url || ""
        includeOptionalCheck.checked = false
        backend.clearNexusCollection()
        open()
        if (urlField.text.trim() !== "")
            backend.fetchNexusCollection(urlField.text.trim())
    }

    function formatBytes(bytes) {
        const n = Number(bytes || 0)
        if (n <= 0)
            return ""
        if (n >= 1024 * 1024 * 1024)
            return (n / (1024 * 1024 * 1024)).toFixed(1) + " GB"
        if (n >= 1024 * 1024)
            return (n / (1024 * 1024)).toFixed(1) + " MB"
        if (n >= 1024)
            return (n / 1024).toFixed(0) + " KB"
        return n + " B"
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(680, (parent ? parent.width : 680) - 32)
    height: Math.min(580, (parent ? parent.height : 580) - 32)
    padding: 0
    modal: true
    closePolicy: Popup.CloseOnEscape
    Material.roundedScale: theme.radius
    onClosed: backend.clearNexusCollection()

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
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("Import Nexus Mods collection")
                textFormat: Text.PlainText
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: qsTr("Creates a new mod pack from a Nexus Mods collection link.")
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

    contentItem: ColumnLayout {
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.topMargin: 16
            spacing: 8

            Field {
                id: urlField
                objectName: "collectionUrlField"
                Layout.fillWidth: true
                placeholderText: qsTr("https://next.nexusmods.com/...")
                onAccepted: if (text.trim() !== "") backend.fetchNexusCollection(text.trim())
            }
            AccentButton {
                objectName: "collectionLoadButton"
                enabled: !backend.nexusCollectionLoading && urlField.text.trim() !== ""
                text: qsTr("Load")
                onClicked: backend.fetchNexusCollection(urlField.text.trim())
            }
        }

        RowLayout {
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            visible: backend.nexusCollectionLoading
            spacing: 8
            BusyIndicator {
                implicitWidth: 20
                implicitHeight: 20
                running: backend.nexusCollectionLoading
            }
            Label {
                text: qsTr("Loading collection from Nexus Mods...")
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: theme.secondaryText
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            horizontalAlignment: Text.AlignLeft
            visible: !backend.nexusCollectionLoading && backend.nexusCollectionError !== ""
            text: backend.nexusCollectionError
            textFormat: Text.PlainText
            font.pixelSize: 12
            color: theme.readable(theme.colors.red, theme.background)
            wrapMode: Text.Wrap
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.bottomMargin: 8
            visible: Boolean(dialog.col.valid)
            spacing: 8

            Label {
                objectName: "collectionNameLabel"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: dialog.col.name || ""
                textFormat: Text.PlainText
                font.pixelSize: 16
                font.bold: true
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: {
                    const optional = dialog.col.optionalCount || 0
                    const size = dialog.formatBytes(dialog.col.size)
                    return (optional > 0 ? qsTr("%1 required mods, %2 optional").arg(dialog.col.requiredCount).arg(optional)
                                         : qsTr("%1 mods").arg(dialog.col.requiredCount || 0)) + (size !== "" ? " · " + size : "")
                }
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: theme.secondaryText
            }

            Label {
                objectName: "collectionNote"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                readonly property var missing: dialog.col.notIncluded || []
                text: dialog.col.wrongGame || [
                    missing.length > 0 ? qsTr("Not in the pack, because only the collection's own file has it: %1.").arg(missing.join(", ")) : "",
                    qsTr("Without a paid Nexus account, Modbox opens the page of each mod and you click Slow Download there. Mods with options ask you what to install.")
                ].filter(line => line !== "").join(" ")
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: dialog.col.wrongGame ? theme.readable(theme.colors.red, theme.background) : theme.secondaryText
                wrapMode: Text.Wrap
            }

            CheckBox {
                id: includeOptionalCheck
                objectName: "collectionOptionalCheck"
                visible: Number(dialog.col.optionalCount || 0) > 0
                text: qsTr("Include optional mods (%1)").arg(dialog.col.optionalCount || 0)
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: Math.min(6, theme.radius)
                color: theme.panel
                border.color: theme.hairline
                clip: true

                ListView {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 4
                    clip: true
                    model: dialog.col.files || []
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    delegate: RowLayout {
                        required property var modelData
                        width: ListView.view.width
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            text: modelData.name
                            textFormat: Text.PlainText
                            font.pixelSize: 13
                            elide: Text.ElideRight
                        }
                        BadgePill {
                            visible: modelData.elsewhere
                            text: qsTr("Not on Nexus Mods")
                            surface: theme.panel
                        }
                        BadgePill {
                            visible: modelData.optional
                            text: qsTr("Optional")
                            surface: theme.panel
                        }
                    }
                }
            }
        }

        Item {
            Layout.fillHeight: true
            visible: !Boolean(dialog.col.valid)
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
                flat: true
                text: qsTr("Close")
                onClicked: dialog.close()
            }

            AccentButton {
                objectName: "collectionInstallButton"
                highlighted: true
                enabled: Boolean(dialog.col.valid) && !dialog.col.wrongGame && !backend.busy
                text: qsTr("Install collection")
                onClicked: {
                    backend.installNexusCollection(includeOptionalCheck.checked)
                    dialog.close()
                    dialog.started()
                }
            }
        }
    }
}
