import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Dialog {
    id: dialog
    readonly property var state: backend.fomodState
    readonly property bool active: backend.fomodActive
    readonly property bool narrow: width < 580
    property string previewName: ""
    property string previewDescription: ""
    property string previewImage: ""

    function resetPreview() {
        const groups = state.groups || []
        for (let g = 0; g < groups.length; ++g) {
            const plugins = groups[g].plugins || []
            for (let p = 0; p < plugins.length; ++p) {
                if (plugins[p].selected) {
                    showPreview(plugins[p])
                    return
                }
            }
        }
        if (groups.length > 0 && (groups[0].plugins || []).length > 0) {
            showPreview(groups[0].plugins[0])
            return
        }
        previewName = state.moduleName || ""
        previewDescription = ""
        previewImage = state.moduleImage || ""
    }

    function showPreview(plugin) {
        if (!plugin)
            return
        previewName = plugin.name || ""
        previewDescription = plugin.description || ""
        previewImage = plugin.imagePath || state.moduleImage || ""
    }

    onActiveChanged: {
        if (active) {
            resetPreview()
            open()
        } else if (visible) {
            close()
        }
    }

    // Each step starts with its own picture; a click keeps the one for the option that was clicked.
    readonly property string step: (state.stepIndex || 0) + (state.stepName || "")
    onStepChanged: {
        if (active)
            resetPreview()
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(760, (parent ? parent.width : 760) - 32)
    height: Math.min(580, (parent ? parent.height : 580) - 32)
    padding: 0
    modal: true
    closePolicy: Popup.CloseOnEscape
    Material.roundedScale: theme.radius
    onRejected: if (backend.fomodActive) backend.cancelFomodInstall()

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
                    objectName: "fomodTitle"
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: dialog.state.moduleName || qsTr("Mod options")
                    textFormat: Text.PlainText
                    font.pixelSize: 18
                    font.bold: true
                    elide: Text.ElideRight
                }
                BadgePill {
                    visible: (dialog.state.stepCount || 0) > 1
                    text: qsTr("Step %1 of %2").arg((dialog.state.stepIndex || 0) + 1).arg(dialog.state.stepCount || 1)
                }
            }

            Label {
                objectName: "fomodStepName"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                visible: text !== ""
                text: dialog.state.stepName || ""
                textFormat: Text.PlainText
                font.pixelSize: 13
                color: theme.secondaryText
                elide: Text.ElideRight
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

        GridLayout {
            anchors.fill: parent
            anchors.margins: 16
            columns: dialog.narrow ? 1 : 2
            columnSpacing: 16
            rowSpacing: 12

            // Left: option groups for the current step
            Flickable {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: dialog.narrow ? parent.width : Math.round(parent.width * 0.56)
                clip: true
                contentWidth: width
                contentHeight: groupsCol.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id: groupsCol
                    width: parent.width
                    spacing: 12

                    Repeater {
                        model: dialog.state.groups || []
                        delegate: Rectangle {
                            id: groupCard
                            required property var modelData
                            readonly property bool singleChoice: modelData.type === "SelectExactlyOne" || modelData.type === "SelectAtMostOne"
                            Layout.fillWidth: true
                            implicitHeight: groupInner.implicitHeight + 20
                            radius: Math.min(6, theme.radius)
                            color: theme.panel
                            border.color: theme.hairline

                            ColumnLayout {
                                id: groupInner
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.margins: 12
                                spacing: 6

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Label {
                                        Layout.fillWidth: true
                                        horizontalAlignment: Text.AlignLeft
                                        text: groupCard.modelData.name || qsTr("Options")
                                        textFormat: Text.PlainText
                                        font.pixelSize: 14
                                        font.bold: true
                                        wrapMode: Text.Wrap
                                    }
                                    Label {
                                        visible: (groupCard.modelData.typeHint || "") !== ""
                                        text: groupCard.modelData.typeHint || ""
                                        textFormat: Text.PlainText
                                        font.pixelSize: 11
                                        color: theme.secondaryText
                                    }
                                }

                                Repeater {
                                    model: groupCard.modelData.plugins || []
                                    delegate: ItemDelegate {
                                        id: optionRow
                                        required property var modelData
                                        Layout.fillWidth: true
                                        implicitHeight: Math.max(36, optContent.implicitHeight + 8)
                                        padding: 4
                                        enabled: !modelData.required
                                        hoverEnabled: true
                                        onHoveredChanged: if (hovered) dialog.showPreview(modelData)
                                        onClicked: {
                                            dialog.showPreview(modelData)
                                            if (modelData.usable)
                                                backend.setFomodOption(groupCard.modelData.index, modelData.index, !modelData.selected)
                                        }

                                        background: Rectangle {
                                            radius: Math.min(4, theme.radius)
                                            color: optionRow.hovered
                                                   ? Qt.tint(theme.panel, Qt.alpha(theme.foreground, 0.06))
                                                   : (optionRow.modelData.selected
                                                      ? Qt.tint(theme.panel, Qt.alpha(theme.accent, 0.12))
                                                      : "transparent")
                                        }

                                        contentItem: RowLayout {
                                            id: optContent
                                            opacity: optionRow.modelData.usable ? 1 : 0.6
                                            spacing: 8

                                            // Indicator circle (single choice) or square (multi choice)
                                            Rectangle {
                                                Layout.preferredWidth: 16
                                                Layout.preferredHeight: 16
                                                radius: groupCard.singleChoice ? 8 : Math.min(3, theme.radius)
                                                color: optionRow.modelData.selected ? theme.accent : "transparent"
                                                border.width: 2
                                                border.color: optionRow.modelData.selected ? theme.accent : theme.outline

                                                Label {
                                                    anchors.centerIn: parent
                                                    visible: optionRow.modelData.selected
                                                    text: groupCard.singleChoice ? "•" : "✓"
                                                    textFormat: Text.PlainText
                                                    font.pixelSize: 11
                                                    font.bold: true
                                                    color: theme.textOn(theme.accent)
                                                }
                                            }

                                            Label {
                                                Layout.fillWidth: true
                                                horizontalAlignment: Text.AlignLeft
                                                text: optionRow.modelData.name || ""
                                                textFormat: Text.PlainText
                                                font.pixelSize: 13
                                                wrapMode: Text.Wrap
                                                color: theme.readable(optionRow.modelData.selected ? theme.foreground : theme.secondaryText, theme.panel)
                                            }

                                            BadgePill {
                                                visible: optionRow.modelData.required || optionRow.modelData.recommended || !optionRow.modelData.usable
                                                text: !optionRow.modelData.usable ? qsTr("Not for your setup")
                                                      : optionRow.modelData.required ? qsTr("Required") : qsTr("Recommended")
                                                surface: theme.panel
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            // Right: preview image & description for the hovered/selected option
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: !dialog.narrow
                Layout.preferredWidth: dialog.narrow ? parent.width : Math.round(parent.width * 0.44)
                Layout.preferredHeight: dialog.narrow ? Math.min(180, previewCol.implicitHeight + 24) : 200
                radius: Math.min(6, theme.radius)
                color: theme.panel
                border.color: theme.hairline
                clip: true

                Flickable {
                    anchors.fill: parent
                    anchors.margins: 12
                    contentWidth: width
                    contentHeight: previewCol.implicitHeight
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        id: previewCol
                        width: parent.width
                        spacing: 10

                        Image {
                            Layout.fillWidth: true
                            Layout.maximumHeight: 180
                            visible: dialog.previewImage !== "" && status === Image.Ready
                            asynchronous: true
                            fillMode: Image.PreserveAspectFit
                            source: dialog.previewImage.startsWith("/")
                                    ? "file://" + dialog.previewImage.split("/").map(encodeURIComponent).join("/")
                                    : ""
                        }

                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            text: dialog.previewName
                            textFormat: Text.PlainText
                            font.pixelSize: 14
                            font.bold: true
                            wrapMode: Text.Wrap
                            visible: text !== ""
                        }

                        Label {
                            Layout.fillWidth: true
                            horizontalAlignment: Text.AlignLeft
                            text: dialog.previewDescription !== "" ? dialog.previewDescription : qsTr("Hover or pick an option to see what it includes.")
                            textFormat: Text.PlainText
                            font.pixelSize: 12
                            color: theme.secondaryText
                            wrapMode: Text.Wrap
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

            Label {
                objectName: "fomodValidationError"
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignLeft
                visible: (dialog.state.validationError || "") !== ""
                text: dialog.state.validationError || ""
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: theme.readable(theme.colors.red, theme.background)
                wrapMode: Text.Wrap
            }

            Item {
                Layout.fillWidth: true
                visible: (dialog.state.validationError || "") === ""
            }

            AccentButton {
                objectName: "fomodCancelButton"
                flat: true
                text: qsTr("Cancel")
                onClicked: backend.cancelFomodInstall()
            }

            AccentButton {
                objectName: "fomodBackButton"
                visible: Boolean(dialog.state.canGoBack)
                text: qsTr("Back")
                onClicked: backend.fomodBack()
            }

            AccentButton {
                objectName: "fomodNextButton"
                highlighted: true
                enabled: Boolean(dialog.state.canGoNext)
                text: dialog.state.isLastStep ? qsTr("Install") : qsTr("Next")
                onClicked: dialog.state.isLastStep ? backend.confirmFomodInstall() : backend.fomodNext()
            }
        }
    }
}
