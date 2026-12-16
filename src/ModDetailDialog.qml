import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Dialog {
    id: dialog
    property var mod: ({})
    readonly property bool onNexus: (mod.source || "") === "nexus"
    readonly property bool done: Boolean(mod.installed) && !mod.updateAvailable
    readonly property bool hasKey: backend.nexusApiKey !== ""

    function openFor(pkg, keepLoadedFiles) {
        if (!pkg || !pkg.fullName)
            return
        mod = pkg
        if (!keepLoadedFiles) {
            backend.clearNexusModFiles()
            if (pkg.source === "nexus" && backend.nexusApiKey !== "")
                backend.fetchNexusModFiles(pkg.packageUrl || "")
        }
        open()
    }

    function formatSize(kb) {
        const n = Number(kb || 0)
        if (n <= 0)
            return ""
        if (n >= 1024 * 1024)
            return (n / (1024 * 1024)).toFixed(1) + " GB"
        if (n >= 1024)
            return (n / 1024).toFixed(1) + " MB"
        return n + " KB"
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(680, (parent ? parent.width : 680) - 32)
    height: Math.min(580, (parent ? parent.height : 580) - 32)
    padding: 0
    modal: true
    closePolicy: Popup.CloseOnEscape
    Material.roundedScale: theme.radius
    onClosed: backend.clearNexusModFiles()

    background: Rectangle {
        color: theme.background
        border.color: theme.outline
        radius: theme.radius
    }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }

    header: Item {
        implicitHeight: headRow.implicitHeight + 28
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            id: headRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            spacing: 12

            Picture {
                url: dialog.mod.iconUrl || ""
                side: 52
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3

                Label {
                    objectName: "modDetailTitle"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: dialog.mod.name || ""
                    textFormat: Text.PlainText
                    font.pixelSize: 18
                    font.bold: true
                    elide: Text.ElideRight
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: dialog.mod.latestVersion
                          ? qsTr("by %1 · v%2").arg(dialog.mod.owner || "").arg(dialog.mod.latestVersion)
                          : qsTr("by %1").arg(dialog.mod.owner || "")
                    textFormat: Text.PlainText
                    font.pixelSize: 12
                    color: theme.secondaryText
                    elide: Text.ElideRight
                }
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

    contentItem: Flickable {
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true
        contentWidth: width
        contentHeight: detailCol.implicitHeight + 32
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: detailCol
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 16
            spacing: 14

            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                text: (dialog.mod.description || "") !== "" ? dialog.mod.description : qsTr("No description provided.")
                textFormat: Text.PlainText
                font.pixelSize: 13
                wrapMode: Text.Wrap
            }

            // Dependencies (Thunderstore)
            ColumnLayout {
                Layout.fillWidth: true
                visible: !dialog.onNexus && (dialog.mod.dependencies || []).length > 0
                spacing: 6

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: qsTr("Also installs what it needs")
                    textFormat: Text.PlainText
                    font.pixelSize: 13
                    font.bold: true
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 6
                    Repeater {
                        model: dialog.mod.dependencies || []
                        delegate: BadgePill {
                            required property string modelData
                            text: modelData
                        }
                    }
                }
            }

            // Nexus file chooser (when API key is set)
            ColumnLayout {
                Layout.fillWidth: true
                visible: dialog.onNexus && dialog.hasKey
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: qsTr("Files to choose from")
                    textFormat: Text.PlainText
                    font.pixelSize: 14
                    font.bold: true
                }

                RowLayout {
                    visible: backend.nexusFilesLoading
                    spacing: 8
                    BusyIndicator {
                        implicitWidth: 20
                        implicitHeight: 20
                        running: backend.nexusFilesLoading
                    }
                    Label {
                        text: qsTr("Loading files from Nexus Mods...")
                        textFormat: Text.PlainText
                        font.pixelSize: 12
                        color: theme.secondaryText
                    }
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    visible: !backend.nexusFilesLoading && backend.nexusFilesError !== ""
                    text: backend.nexusFilesError
                    textFormat: Text.PlainText
                    font.pixelSize: 12
                    color: theme.readable(theme.colors.red, theme.background)
                    wrapMode: Text.Wrap
                }

                Repeater {
                    model: backend.nexusModFiles
                    delegate: Rectangle {
                        id: fileCard
                        required property var modelData
                        Layout.fillWidth: true
                        implicitHeight: fileRow.implicitHeight + 18
                        radius: Math.min(6, theme.radius)
                        color: theme.panel
                        border.color: theme.hairline

                        RowLayout {
                            id: fileRow
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.margins: 10
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 3

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    Label {
                                        Layout.fillWidth: true
                                        Layout.maximumWidth: Math.ceil(implicitWidth)
                                        horizontalAlignment: Text.AlignLeft
                                        text: fileCard.modelData.name || ""
                                        textFormat: Text.PlainText
                                        font.pixelSize: 13
                                        font.bold: true
                                        elide: Text.ElideRight
                                    }
                                    BadgePill {
                                        visible: (fileCard.modelData.categoryLabel || "") !== ""
                                        text: fileCard.modelData.categoryLabel || ""
                                        surface: theme.panel
                                    }
                                    Item { Layout.fillWidth: true; Layout.maximumWidth: 1 }
                                }

                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignLeft
                                    visible: text !== ""
                                    text: {
                                        const parts = []
                                        if (fileCard.modelData.version)
                                            parts.push(qsTr("v%1").arg(fileCard.modelData.version))
                                        const sz = dialog.formatSize(fileCard.modelData.sizeKb)
                                        if (sz !== "")
                                            parts.push(sz)
                                        return parts.join(" · ")
                                    }
                                    textFormat: Text.PlainText
                                    font.pixelSize: 11
                                    color: theme.secondaryText
                                }

                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignLeft
                                    visible: (fileCard.modelData.description || "") !== ""
                                    text: fileCard.modelData.description || ""
                                    textFormat: Text.PlainText
                                    font.pixelSize: 12
                                    color: theme.secondaryText
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 3
                                    elide: Text.ElideRight
                                }
                            }

                            AccentButton {
                                objectName: "nexusFileAddButton"
                                enabled: !backend.busy
                                highlighted: Boolean(fileCard.modelData.isMain)
                                text: qsTr("Add")
                                onClicked: {
                                    backend.installNexusModFile(dialog.mod.packageUrl || "",
                                                                fileCard.modelData.name || dialog.mod.name || "",
                                                                fileCard.modelData.fileId || "",
                                                                fileCard.modelData.version || "")
                                    dialog.close()
                                }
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

            AccentButton {
                flat: true
                visible: (dialog.mod.packageUrl || "") !== ""
                text: qsTr("Open page ↗")
                onClicked: backend.openModWebPage(dialog.mod.packageUrl || "")
            }

            Item { Layout.fillWidth: true }

            AccentButton {
                flat: true
                text: qsTr("Close")
                onClicked: dialog.close()
            }

            AccentButton {
                objectName: "modDetailAddButton"
                visible: !dialog.onNexus || !dialog.hasKey || backend.nexusModFiles.length === 0
                enabled: !dialog.done && !backend.busy
                highlighted: !dialog.done
                text: dialog.done ? qsTr("Added ✓")
                      : dialog.onNexus && !dialog.hasKey ? qsTr("Get on Nexus ↗")
                      : dialog.mod.updateAvailable ? qsTr("Update") : qsTr("Add")
                onClicked: {
                    if (dialog.onNexus)
                        backend.installNexusMod(dialog.mod.packageUrl || "", dialog.mod.fullName || "", dialog.mod.name || "")
                    else
                        backend.installStorePackage(dialog.mod.fullName || "")
                    dialog.close()
                }
            }
        }
    }
}
