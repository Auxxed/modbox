import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    readonly property bool typingInFields: r2CodeField.activeFocus || r2ProfileField.activeFocus
                                           || packPathField.activeFocus || packProfileField.activeFocus

    Flickable {
        anchors.fill: parent
        anchors.margins: 20
        contentWidth: width
        contentHeight: syncCol.implicitHeight
        clip: true

        ColumnLayout {
            id: syncCol
            width: parent.width
            spacing: 16

            // Card 1: Universal Friend Pack (.modbox.zip) + LAN Wi-Fi Share
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: packCol.implicitHeight + 28
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: packCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10

                    Label {
                        text: qsTr("Universal friend pack & LAN Wi-Fi sync")
                        font.pixelSize: 16
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("Exports a complete .modbox.zip bundle containing Thunderstore + Nexus refs, local/recomp staged mods, configs, and Proton DLL overrides.")
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10

                        AccentButton {
                            text: qsTr("Export .modbox.zip")
                            highlighted: true
                            onClicked: backend.exportUniversalPack()
                        }

                        Button {
                            text: backend.lanSharing ? qsTr("Stop LAN share") : qsTr("Share over LAN")
                            Material.roundedScale: theme.radius
                            onClicked: backend.toggleLanShare()
                        }

                        Item { Layout.fillWidth: true }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        visible: backend.lanSharing
                        spacing: 8
                        BadgePill {
                            text: qsTr("LIVE ON LAN")
                            pillColor: theme.colors.green || theme.accent
                            textColor: "#111111"
                        }
                        Label {
                            Layout.fillWidth: true
                            text: backend.lanShareUrl
                            font.family: "monospace"
                            elide: Text.ElideMiddle
                        }
                        Button {
                            text: qsTr("Copy URL")
                            Material.roundedScale: theme.radius
                            onClicked: backend.copyText(backend.lanShareUrl, qsTr("LAN share URL"))
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: backend.lastBundlePath !== ""
                        text: qsTr("Last bundle: %1").arg(backend.lastBundlePath)
                        font.pixelSize: 12
                        color: theme.colors.muted || theme.foreground
                        elide: Text.ElideMiddle
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        TextField {
                            id: packPathField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Import .modbox.zip, .modbox.json, or http://<lan-ip>:<port>/pack.modbox.zip")
                        }
                        TextField {
                            id: packProfileField
                            Layout.preferredWidth: 150
                            placeholderText: qsTr("Profile name")
                        }
                        Button {
                            text: qsTr("Import pack")
                            enabled: !backend.busy && packPathField.text.trim() !== ""
                            Material.roundedScale: theme.radius
                            onClicked: {
                                backend.importUniversalPack(packPathField.text, packProfileField.text)
                                packPathField.text = ""
                                packProfileField.text = ""
                            }
                        }
                    }
                }
            }

            // Card 2: r2modman / Gale Profile Codes
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: r2Col.implicitHeight + 28
                radius: theme.radius
                color: theme.colors.lighter_background || theme.background
                border.color: theme.colors.selection || "#333333"

                ColumnLayout {
                    id: r2Col
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 10

                    Label {
                        text: qsTr("r2modman & Gale profile codes")
                        font.pixelSize: 16
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: theme.colors.muted || theme.foreground
                        text: qsTr("Import or export Thunderstore profile codes compatible with r2modman and Gale.")
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        TextField {
                            id: r2CodeField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Paste Thunderstore profile code or #r2modman payload")
                        }
                        TextField {
                            id: r2ProfileField
                            Layout.preferredWidth: 150
                            placeholderText: qsTr("Profile name")
                        }
                        Button {
                            text: qsTr("Import code")
                            enabled: !backend.busy && r2CodeField.text.trim() !== ""
                            Material.roundedScale: theme.radius
                            onClicked: {
                                backend.importR2ModmanCode(r2CodeField.text, r2ProfileField.text)
                                r2CodeField.text = ""
                                r2ProfileField.text = ""
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Button {
                            text: qsTr("Export as profile code")
                            enabled: !backend.busy
                            Material.roundedScale: theme.radius
                            onClicked: backend.exportR2ModmanCode()
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: backend.lastExportCode !== ""
                            text: qsTr("Exported code: %1").arg(backend.lastExportCode)
                            font.family: "monospace"
                            font.bold: true
                            elide: Text.ElideRight
                        }
                        Button {
                            visible: backend.lastExportCode !== ""
                            text: qsTr("Copy code")
                            Material.roundedScale: theme.radius
                            onClicked: backend.copyText(backend.lastExportCode, qsTr("profile code"))
                        }
                    }
                }
            }
        }
    }
}
