import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openInstallDialog()
    signal openBrowseTab()

    property int selectedModIndex: -1

    function selectedMod() {
        if (selectedModIndex >= 0 && selectedModIndex < backend.mods.length)
            return backend.mods[selectedModIndex]
        return null
    }

    function toggleCurrentMod() {
        const m = selectedMod()
        if (m)
            backend.toggleMod(m.id)
    }

    function moveCurrentMod(delta) {
        const m = selectedMod()
        if (!m)
            return
        backend.moveMod(m.id, delta)
        selectedModIndex = Math.max(0, Math.min(backend.mods.length - 1, selectedModIndex + delta))
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 10

            Label {
                text: qsTr("Load order")
                font.pixelSize: 15
                font.bold: true
            }
            Label {
                text: qsTr("Higher priority wins conflicts")
                color: theme.colors.muted || theme.foreground
                font.pixelSize: 12
                Layout.fillWidth: true
                elide: Text.ElideRight
            }
            Button {
                text: qsTr("Add local / URL")
                enabled: backend.activeProfile !== "Vanilla"
                Material.roundedScale: theme.radius
                onClicked: page.openInstallDialog()
            }
            Button {
                text: qsTr("Browse online")
                Material.roundedScale: theme.radius
                onClicked: page.openBrowseTab()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: theme.radius
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            ListView {
                id: modList
                objectName: "modList"
                anchors.fill: parent
                anchors.margins: 8
                clip: true
                spacing: 6
                model: backend.mods
                currentIndex: page.selectedModIndex
                onCurrentIndexChanged: page.selectedModIndex = currentIndex

                delegate: Rectangle {
                    required property int index
                    required property var modelData
                    width: ListView.view.width
                    height: 62
                    radius: Math.min(4, theme.radius)
                    color: ListView.isCurrentItem
                           ? (theme.colors.selection || "#2c2c2c")
                           : theme.background
                    border.color: (modelData.conflicts && modelData.conflicts.length > 0)
                                  ? (theme.colors.yellow || "#e5c07b")
                                  : (theme.colors.selection || "#333333")

                    MouseArea {
                        anchors.fill: parent
                        onClicked: modList.currentIndex = index
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 10

                        Switch {
                            checked: modelData.enabled
                            onToggled: backend.toggleMod(modelData.id)
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6

                                Label {
                                    text: modelData.name
                                    font.pixelSize: 14
                                    font.bold: true
                                    elide: Text.ElideRight
                                    opacity: modelData.enabled ? 1.0 : 0.55
                                }
                                BadgePill {
                                    text: "v" + modelData.version
                                }
                                BadgePill {
                                    text: modelData.installKind
                                    pillColor: theme.colors.selection || "#2a2a2a"
                                    textColor: theme.colors.muted || theme.foreground
                                }
                                BadgePill {
                                    visible: modelData.conflicts && modelData.conflicts.length > 0
                                    text: qsTr("%Ln conflicts", "", modelData.conflicts ? modelData.conflicts.length : 0)
                                    pillColor: theme.colors.yellow || "#d19a66"
                                    textColor: "#111111"
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.author !== ""
                                      ? qsTr("%1 · %2 files · priority %3").arg(modelData.author).arg(modelData.files ? modelData.files.length : 0).arg(modelData.priority)
                                      : qsTr("%1 files · priority %2").arg(modelData.files ? modelData.files.length : 0).arg(modelData.priority)
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        ToolButton {
                            text: "↑"
                            enabled: index > 0
                            onClicked: backend.moveMod(modelData.id, -1)
                        }
                        ToolButton {
                            text: "↓"
                            enabled: index < backend.mods.length - 1
                            onClicked: backend.moveMod(modelData.id, 1)
                        }
                        ToolButton {
                            text: "×"
                            onClicked: backend.removeMod(modelData.id)
                        }
                    }
                }
            }

            ColumnLayout {
                anchors.centerIn: parent
                visible: backend.mods.length === 0
                spacing: 8
                width: Math.min(parent.width - 48, 420)

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: backend.activeProfile === "Vanilla"
                          ? qsTr("Clean Vanilla profile")
                          : qsTr("No mods in this profile yet")
                    font.pixelSize: 18
                    font.bold: true
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: theme.colors.muted || theme.foreground
                    text: backend.activeProfile === "Vanilla"
                          ? qsTr("Deploying Vanilla restores all backed-up originals and reverts Modbox Proton overrides.")
                          : qsTr("Press I to install a local archive, .pak, .dll, or URL — or press 2 to browse Thunderstore and Nexus.")
                }
            }
        }

        // Compact selected mod file & conflict inspector.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: inspectorCol.implicitHeight + 20
            visible: page.selectedMod() !== null
            radius: theme.radius
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            ColumnLayout {
                id: inspectorCol
                anchors.fill: parent
                anchors.margins: 10
                spacing: 4

                Label {
                    Layout.fillWidth: true
                    font.pixelSize: 12
                    font.bold: true
                    elide: Text.ElideRight
                    text: {
                        const m = page.selectedMod()
                        return m ? qsTr("Inspector: %1 (%2)").arg(m.name, m.source) : ""
                    }
                }
                Label {
                    Layout.fillWidth: true
                    font.pixelSize: 11
                    wrapMode: Text.Wrap
                    color: theme.colors.muted || theme.foreground
                    text: {
                        const m = page.selectedMod()
                        if (!m)
                            return ""
                        const files = m.files || []
                        const preview = files.slice(0, 4).join(", ") + (files.length > 4 ? " ..." : "")
                        return qsTr("Targets: %1").arg(preview.length > 0 ? preview : qsTr("(none)"))
                    }
                }
            }
        }
    }
}
