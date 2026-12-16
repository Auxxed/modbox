import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    readonly property bool searchFocused: searchField.activeFocus

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 20
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            AccentButton {
                text: "Thunderstore"
                highlighted: backend.storeSource === "thunderstore"
                onClicked: {
                    backend.storeSource = "thunderstore"
                    backend.refreshStore(false)
                }
            }
            AccentButton {
                text: "Nexus Mods"
                highlighted: backend.storeSource === "nexus"
                onClicked: {
                    backend.storeSource = "nexus"
                    backend.refreshStore(false)
                }
            }

            TextField {
                id: searchField
                Layout.fillWidth: true
                placeholderText: qsTr("Filter packages...")
                text: backend.storeQuery
                onTextEdited: backend.storeQuery = text
            }

            ComboBox {
                id: sortBox
                model: [qsTr("Popular"), qsTr("Rating"), qsTr("Updated")]
                currentIndex: backend.storeSort === "rating" ? 1 : (backend.storeSort === "updated" ? 2 : 0)
                Material.roundedScale: theme.radius
                onActivated: {
                    if (currentIndex === 1)
                        backend.storeSort = "rating"
                    else if (currentIndex === 2)
                        backend.storeSort = "updated"
                    else
                        backend.storeSort = "downloads"
                }
            }

            Button {
                text: backend.storeLoading ? qsTr("Loading...") : qsTr("Refresh")
                enabled: !backend.storeLoading
                Material.roundedScale: theme.radius
                onClicked: backend.refreshStore(true)
            }
        }

        Label {
            Layout.fillWidth: true
            visible: backend.storeStatus !== ""
            text: backend.storeStatus
            color: theme.colors.muted || theme.foreground
            font.pixelSize: 12
            elide: Text.ElideRight
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: theme.radius
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || "#333333"

            ListView {
                id: storeList
                anchors.fill: parent
                anchors.margins: 8
                clip: true
                spacing: 8
                model: backend.storePackages

                delegate: Rectangle {
                    required property var modelData
                    width: ListView.view.width
                    height: 84
                    radius: Math.min(4, theme.radius)
                    color: theme.background
                    border.color: theme.colors.selection || "#333333"

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 12

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 6
                                Label {
                                    text: modelData.name
                                    font.pixelSize: 14
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                BadgePill { text: "v" + modelData.latestVersion }
                                BadgePill {
                                    text: qsTr("%1 dl").arg(Number(modelData.downloads).toLocaleString(Qt.locale(), 'f', 0))
                                    pillColor: theme.colors.selection || "#2a2a2a"
                                    textColor: theme.colors.muted || theme.foreground
                                }
                                Item { Layout.fillWidth: true }
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.owner + (modelData.dependencies && modelData.dependencies.length > 0
                                      ? " · " + qsTr("%Ln deps", "", modelData.dependencies.length)
                                      : "")
                                color: theme.colors.muted || theme.foreground
                                font.pixelSize: 11
                            }

                            Label {
                                Layout.fillWidth: true
                                text: modelData.description
                                color: theme.colors.dark_foreground || theme.foreground
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                        }

                        AccentButton {
                            text: modelData.installed ? qsTr("Reinstall") : qsTr("Install")
                            highlighted: !modelData.installed
                            enabled: !backend.busy && backend.activeProfile !== "Vanilla"
                            onClicked: backend.installStorePackage(modelData.fullName)
                        }
                    }
                }
            }

            ColumnLayout {
                anchors.centerIn: parent
                visible: backend.storePackages.length === 0
                spacing: 8
                width: Math.min(parent.width - 48, 420)

                Label {
                    Layout.alignment: Qt.AlignHCenter
                    text: backend.storeLoading ? qsTr("Fetching catalog...") : qsTr("Ready to browse mods")
                    font.pixelSize: 17
                    font.bold: true
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: theme.colors.muted || theme.foreground
                    text: qsTr("Click Refresh to load packages for this game's Thunderstore community or Nexus Mods domain. Dependencies install automatically.")
                }
                AccentButton {
                    Layout.alignment: Qt.AlignHCenter
                    text: qsTr("Load catalog now")
                    highlighted: true
                    enabled: !backend.storeLoading
                    onClicked: backend.refreshStore(false)
                }
            }
        }
    }
}
