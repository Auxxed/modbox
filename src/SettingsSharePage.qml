import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Item {
    id: page
    signal openNewProfileDialog()
    signal openCollection(string url)

    property bool showAdvanced: false
    property bool showModSettings: false

    function saveSetting(field, value) {
        if (value !== field.value)
            backend.updateConfigValue(field.section, field.key, value)
    }
    // A slider's number as the file would hold it: whole, or as many decimals as its span needs.
    function rangeText(value, field) {
        if (field.whole)
            return String(Math.round(value))
        const span = Number(field.maximum) - Number(field.minimum)
        const decimals = span >= 100 ? 0 : span >= 10 ? 1 : span >= 1 ? 2 : 3
        return String(Number(value.toFixed(decimals)))
    }
    readonly property bool asking: renameDialog.opened || question.opened || logDialog.opened
    readonly property string game: backend.currentGame.title || ""
    readonly property string gameId: backend.selectedGameId
    onGameIdChanged: showModSettings = false
    readonly property bool narrow: width < 560
    readonly property bool blocked: Boolean(backend.currentGame.modsBlocked)
    // The Linux version of a game is started by a script instead, so Proton's controls say nothing there.
    readonly property bool nativeGame: (backend.protonReport.launchOption || "").startsWith("./")
    // The two packs every game has can't be renamed or deleted.
    readonly property bool ownPack: backend.activeProfile !== "Vanilla" && backend.activeProfile !== "Default"

    AskDialog {
        id: renameDialog
        objectName: "renameDialog"
        property string from: ""
        title: qsTr("Rename pack")
        acceptText: qsTr("Rename")
        canAccept: renameField.text.trim() !== ""
        firstFocus: renameField
        action: () => backend.renameProfile(from, renameField.text.trim())
        onAboutToShow: {
            from = backend.activeProfile
            renameField.text = from
            renameField.selectAll()
        }

        Field {
            id: renameField
            Layout.fillWidth: true
            Layout.topMargin: 8
            maximumLength: 40
            placeholderText: qsTr("Pack name (e.g. Co-op Night)")
            onAccepted: renameDialog.submit()
        }
    }

    AskDialog {
        id: question
        objectName: "settingsQuestion"
        dangerous: true

        function askDeletePack(name) {
            title = qsTr("Delete %1?").arg(name)
            body = qsTr("This removes the pack and its mods from Modbox. Your other packs stay as they are.")
            acceptText = qsTr("Delete pack")
            action = () => backend.deleteProfile(name)
            open()
        }
        function askRemoveGame(id, name) {
            title = qsTr("Remove %1 from Modbox?").arg(name)
            body = qsTr("The game itself stays on your computer, without the mods Modbox put in it.")
            acceptText = qsTr("Remove")
            action = () => backend.removeCustomGame(id)
            open()
        }
    }

    LogDialog {
        id: logDialog
        objectName: "logDialog"
    }

    Flickable {
        objectName: "settingsScroll"
        anchors.fill: parent
        anchors.margins: 20
        contentWidth: width
        contentHeight: mainCol.implicitHeight
        clip: true
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        ColumnLayout {
            id: mainCol
            width: parent.width
            spacing: 14

            // Card 1: Mod Packs (Profiles)
            Panel {
                visible: !page.blocked

                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        text: qsTr("Mod packs")
                        font.pixelSize: 16
                        font.bold: true
                        horizontalAlignment: Text.AlignLeft
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    AccentButton {
                        text: qsTr("+ New pack")
                        onClicked: page.openNewProfileDialog()
                    }
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.secondaryText
                    text: qsTr("Switch between different sets of mods, or pick Original to play with no mods at all.")
                }

                Flow {
                    id: packs
                    Layout.fillWidth: true
                    spacing: 8

                    Repeater {
                        model: backend.profiles
                        delegate: AccentButton {
                            required property var modelData
                            width: Math.min(implicitWidth, packs.width)
                            text: modelData.name === "Vanilla"
                                  ? qsTr("Original (No mods)")
                                  : (modelData.name === "Default" ? qsTr("Modded") : modelData.name)
                            highlighted: modelData.isActive
                            onClicked: backend.selectProfile(modelData.name)
                        }
                    }
                }

                Flow {
                    Layout.fillWidth: true
                    visible: page.ownPack
                    spacing: 8
                    AccentButton {
                        objectName: "renamePackButton"
                        flat: true
                        text: qsTr("Rename")
                        onClicked: renameDialog.open()
                    }
                    AccentButton {
                        objectName: "deletePackButton"
                        flat: true
                        text: qsTr("Delete pack")
                        onClicked: question.askDeletePack(backend.activeProfile)
                    }
                }
            }

            // Card 2: Share with Friends
            Panel {
                visible: !page.blocked

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: qsTr("Share your mod pack with friends")
                    font.pixelSize: 16
                    font.bold: true
                    wrapMode: Text.Wrap
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.secondaryText
                    text: qsTr("Send your exact mods and settings to a friend on Wi-Fi, save a shareable pack file, or import a friend's code.")
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.secondaryText
                    text: qsTr("Export code puts your mod list and settings on Thunderstore, where anyone with the code can open them.")
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: 8

                    AccentButton {
                        text: backend.lanSharing ? qsTr("Stop Wi-Fi share") : qsTr("Share on Wi-Fi")
                        highlighted: true
                        onClicked: backend.toggleLanShare()
                    }
                    AccentButton {
                        text: qsTr("Save pack file")
                        onClicked: backend.exportUniversalPack()
                    }
                    AccentButton {
                        text: qsTr("Export code")
                        enabled: !backend.busy
                        onClicked: backend.exportR2ModmanCode()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: backend.lanSharing
                    spacing: 8
                    BadgePill {
                        text: qsTr("LIVE ON WI-FI")
                        pillColor: theme.colors.green
                    }
                    Label {
                        Layout.fillWidth: true
                        text: backend.lanShareUrl
                        textFormat: Text.PlainText
                        font.family: "monospace"
                        elide: Text.ElideMiddle
                    }
                    AccentButton {
                        text: qsTr("Copy link")
                        onClicked: backend.copyText(backend.lanShareUrl, qsTr("Wi-Fi share link"))
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: backend.lanFirewallCommand !== ""
                    spacing: 8
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.secondaryText
                        text: qsTr("Your firewall is on. If your friend can't connect, run this in a terminal once: %1").arg(backend.lanFirewallCommand)
                        textFormat: Text.PlainText
                    }
                    AccentButton {
                        text: qsTr("Copy command")
                        onClicked: backend.copyText(backend.lanFirewallCommand, "")
                    }
                }

                RowLayout {
                    objectName: "savedPack"
                    Layout.fillWidth: true
                    visible: backend.lastBundlePath !== ""
                    spacing: 8
                    Label {
                        Layout.fillWidth: true
                        horizontalAlignment: Text.AlignLeft
                        text: qsTr("Pack file: %1").arg(backend.lastBundlePath.split("/").pop())
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                    }
                    AccentButton {
                        text: qsTr("Open folder")
                        onClicked: backend.openPacksFolder()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: backend.lastExportCode !== ""
                    spacing: 8
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Share code: %1").arg(backend.lastExportCode)
                        textFormat: Text.PlainText
                        font.family: "monospace"
                        font.bold: true
                        elide: Text.ElideRight
                    }
                    AccentButton {
                        text: qsTr("Copy code")
                        onClicked: backend.copyText(backend.lastExportCode, qsTr("share code"))
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    columns: page.narrow ? 1 : 2
                    columnSpacing: 8
                    rowSpacing: 8
                    Field {
                        id: packPathField
                        Layout.fillWidth: true
                        placeholderText: qsTr("Paste a Wi-Fi link or path to a friend's .modbox.zip pack")
                    }
                    AccentButton {
                        text: qsTr("Import pack")
                        enabled: !backend.busy && packPathField.text.trim() !== ""
                        onClicked: {
                            backend.importUniversalPack(packPathField.text, "")
                            if (!backend.statusError)
                                packPathField.text = ""
                        }
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: page.narrow ? 1 : 2
                    columnSpacing: 8
                    rowSpacing: 8
                    Field {
                        id: r2CodeField
                        Layout.fillWidth: true
                        placeholderText: qsTr("Paste a friend's r2modman / Gale profile code")
                    }
                    AccentButton {
                        text: qsTr("Import code")
                        enabled: !backend.busy && r2CodeField.text.trim() !== ""
                        onClicked: {
                            backend.importR2ModmanCode(r2CodeField.text, "")
                            if (!backend.statusError)
                                r2CodeField.text = ""
                        }
                    }
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: page.narrow ? 1 : 2
                    columnSpacing: 8
                    rowSpacing: 8
                    Field {
                        id: nexusCollectionField
                        Layout.fillWidth: true
                        placeholderText: qsTr("Paste a Nexus Mods collection link")
                    }
                    AccentButton {
                        objectName: "importCollectionButton"
                        text: qsTr("Import collection")
                        enabled: !backend.busy && nexusCollectionField.text.trim() !== ""
                        onClicked: {
                            page.openCollection(nexusCollectionField.text.trim())
                            nexusCollectionField.text = ""
                        }
                    }
                }
            }

            // Card 3: Nexus Account Key (1-click setup)
            Panel {
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    text: qsTr("Nexus Mods 1-click downloads (optional)")
                    font.pixelSize: 16
                    font.bold: true
                    wrapMode: Text.Wrap
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.secondaryText
                    text: qsTr("Paste your free Nexus Mods personal API key so clicking \"Mod Manager Download\" on Nexus downloads mods straight into Modbox.")
                }
                GridLayout {
                    Layout.fillWidth: true
                    Layout.topMargin: 4
                    columns: page.narrow ? 1 : 2
                    columnSpacing: 8
                    rowSpacing: 8
                    Field {
                        id: nexusKeyField
                        objectName: "nexusKeyField"
                        Layout.fillWidth: true
                        echoMode: TextInput.Password
                        placeholderText: qsTr("Paste Nexus Mods API key here")
                        text: backend.nexusApiKey
                        onAccepted: backend.nexusApiKey = text
                    }
                    RowLayout {
                        spacing: 8
                        AccentButton {
                            text: qsTr("Get free key")
                            onClicked: backend.openNexusApiKeysPage()
                        }
                        AccentButton {
                            objectName: "saveNexusKey"
                            readonly property bool unsaved: nexusKeyField.text.trim() !== backend.nexusApiKey
                            text: unsaved || backend.nexusApiKey === "" ? qsTr("Save") : qsTr("Saved ✓")
                            highlighted: unsaved
                            enabled: unsaved
                            onClicked: backend.nexusApiKey = nexusKeyField.text
                        }
                    }
                }
            }

            // Card 4: Advanced / Technical Settings (collapsed by default!)
            Panel {
                objectName: "advancedCard"

                Flow {
                    Layout.fillWidth: true
                    spacing: 8
                    AccentButton {
                        objectName: "advancedButton"
                        flat: true
                        width: Math.min(implicitWidth, parent.width)
                        text: page.showAdvanced
                              ? qsTr("▾ Hide advanced & Linux settings")
                              : qsTr("▸ Advanced & Linux / Proton settings")
                        onClicked: page.showAdvanced = !page.showAdvanced
                    }
                    AccentButton {
                        text: qsTr("Open game folder")
                        onClicked: backend.openGameFolder()
                    }
                    AccentButton {
                        objectName: "viewLogButton"
                        visible: !page.blocked && ((backend.currentGame.loaderType || "Generic") !== "Generic" || backend.loaderLogs.length > 0)
                        text: qsTr("Show what the mod loader said")
                        onClicked: logDialog.openLog()
                    }
                    AccentButton {
                        objectName: "copyModListButton"
                        visible: !page.blocked && backend.mods.length > 0
                        text: qsTr("Copy mod list")
                        onClicked: backend.copyModList()
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: page.showAdvanced
                    spacing: 12

                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        AccentButton {
                            visible: !page.blocked
                            text: qsTr("Re-run 1-click setup")
                            enabled: !backend.busy
                            onClicked: backend.runOneClickSetup()
                        }
                        AccentButton {
                            visible: !page.blocked
                            text: qsTr("Re-apply mods")
                            onClicked: backend.deployActiveProfile()
                        }
                        AccentButton {
                            text: qsTr("Restore clean game")
                            onClicked: backend.undeployCurrentGame()
                        }
                    }

                    CheckBox {
                        Layout.fillWidth: true
                        visible: !page.blocked && !page.nativeGame
                        text: qsTr("Auto-configure Proton DLL overrides")
                        checked: backend.autoPatchProton
                        onToggled: backend.autoPatchProton = checked
                    }
                    CheckBox {
                        objectName: "newVersionSwitch"
                        Layout.fillWidth: true
                        text: qsTr("Tell me when there is a new version of Modbox")
                        checked: backend.lookForNewVersion
                        onToggled: backend.lookForNewVersion = checked
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: !page.blocked
                        horizontalAlignment: Text.AlignLeft
                        text: backend.protonReport.summary || ""
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        color: theme.secondaryText
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: !page.blocked && text !== ""
                        text: backend.protonReport.launchOption || ""
                        textFormat: Text.PlainText
                        font.family: "monospace"
                        font.pixelSize: 12
                        wrapMode: Text.WrapAnywhere
                    }
                    Flow {
                        Layout.fillWidth: true
                        visible: !page.blocked
                        spacing: 8
                        AccentButton {
                            text: qsTr("Copy launch option")
                            enabled: (backend.protonReport.launchOption || "") !== ""
                            onClicked: backend.copyText(backend.protonReport.launchOption, qsTr("launch option"))
                        }
                        AccentButton {
                            visible: !page.nativeGame
                            text: qsTr("Wire Proton")
                            enabled: Boolean(backend.protonReport.prefixExists)
                            onClicked: backend.patchProtonPrefix()
                        }
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        visible: !page.blocked && !page.nativeGame
                        columns: page.narrow ? 1 : 2
                        columnSpacing: 8
                        rowSpacing: 8
                        Field {
                            id: overrideField
                            function add() {
                                backend.addManualDllOverride(text)
                                if (!backend.statusError)
                                    text = ""
                            }
                            objectName: "overrideField"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Extra DLL override (e.g. dinput8=n,b)")
                            onAccepted: add()
                        }
                        AccentButton {
                            text: qsTr("Add override")
                            enabled: overrideField.text.trim() !== ""
                            onClicked: overrideField.add()
                        }
                    }
                    Repeater {
                        model: page.blocked ? [] : backend.manualOverrides
                        delegate: RowLayout {
                            required property string modelData
                            Layout.fillWidth: true
                            Layout.leftMargin: 4
                            spacing: 8
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignLeft
                                text: modelData
                                textFormat: Text.PlainText
                                font.family: "monospace"
                                font.pixelSize: 12
                                elide: Text.ElideRight
                            }
                            AccentButton {
                                flat: true
                                text: qsTr("Remove")
                                onClicked: backend.removeManualDllOverride(modelData)
                            }
                        }
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        columns: page.width < 720 ? 1 : 3
                        columnSpacing: 8
                        rowSpacing: 12
                        Field {
                            id: slugField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Thunderstore page name")
                            text: backend.currentGame.thunderstoreSlug || ""
                        }
                        Field {
                            id: nexusField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Nexus Mods page name")
                            text: backend.currentGame.nexusDomain || ""
                        }
                        Choice {
                            id: loaderBox
                            Layout.fillWidth: true
                            Layout.maximumWidth: parent.columns === 1 ? Number.POSITIVE_INFINITY : 170
                            readonly property var known: ["BepInEx", "MelonLoader", "GDWeave", "ReturnOfModding", "CreationEngine", "SMAPI", "BG3", "Lovely", "UE4SS", "UnrealPak", "REDengine", "ASI/DLL", "Recomp", "SwitchMod", "Emulator", "Generic"]
                            readonly property string used: backend.currentGame.loaderType || "Generic"
                            model: known.includes(used) ? known : known.concat([used])
                            currentIndex: model.indexOf(used)
                        }
                    }
                    Field {
                        id: launchCmdField
                        Layout.fillWidth: true
                        placeholderText: qsTr("Custom launch command (optional)")
                        text: backend.currentGame.customLaunchCommand || ""
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        AccentButton {
                            text: qsTr("Save game settings")
                            onClicked: backend.updateGameSettings(slugField.text, nexusField.text, loaderBox.currentText, launchCmdField.text)
                        }
                        AccentButton {
                            objectName: "removeGameButton"
                            visible: Boolean(backend.currentGame.isCustom)
                            flat: true
                            text: qsTr("Remove game from Modbox")
                            onClicked: question.askRemoveGame(backend.currentGame.id, page.game)
                        }
                    }
                }
            }

            // Card 5: what the mods' own settings files hold, for the few who need it
            Panel {
                objectName: "modSettingsCard"
                visible: !page.blocked && backend.configFiles.length > 0

                AccentButton {
                    objectName: "modSettingsButton"
                    flat: true
                    Layout.maximumWidth: parent.width
                    text: page.showModSettings ? qsTr("▾ Hide mod settings") : qsTr("▸ Mod settings")
                    onClicked: page.showModSettings = !page.showModSettings
                }

                Choice {
                    Layout.fillWidth: true
                    visible: page.showModSettings
                    model: backend.configFileLabels
                    currentIndex: backend.selectedConfigIndex
                    onActivated: backend.selectedConfigIndex = currentIndex
                }

                Repeater {
                    model: page.showModSettings ? backend.configFields : []
                    delegate: Rectangle {
                        id: setting
                        required property var modelData
                        Layout.fillWidth: true
                        implicitHeight: fieldRow.implicitHeight + 14
                        radius: Math.min(4, theme.radius)
                        color: theme.background
                        border.color: theme.hairline

                        RowLayout {
                            id: fieldRow
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.margins: 10
                            spacing: 10

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Label {
                                    Layout.fillWidth: true
                                    horizontalAlignment: Text.AlignLeft
                                    text: setting.modelData.key
                                    textFormat: Text.PlainText
                                    font.bold: true
                                    font.pixelSize: 13
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    visible: setting.modelData.description !== ""
                                    horizontalAlignment: Text.AlignLeft
                                    text: setting.modelData.description
                                    textFormat: Text.PlainText
                                    font.pixelSize: 11
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 8
                                    elide: Text.ElideRight
                                    color: theme.secondaryText
                                }
                                Label {
                                    objectName: "settingChoices"
                                    Layout.fillWidth: true
                                    visible: setting.modelData.multiple
                                    horizontalAlignment: Text.AlignLeft
                                    text: qsTr("Any of %1, with commas between them").arg(setting.modelData.choices.join(", "))
                                    textFormat: Text.PlainText
                                    font.pixelSize: 11
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 3
                                    elide: Text.ElideRight
                                    color: theme.secondaryText
                                }
                                RowLayout {
                                    objectName: "settingDefault"
                                    visible: setting.modelData.defaultValue !== "" && setting.modelData.value !== setting.modelData.defaultValue
                                    spacing: 4
                                    Label {
                                        Layout.maximumWidth: page.narrow ? 150 : 320
                                        text: qsTr("The mod's own value: %1").arg(setting.modelData.defaultValue)
                                        textFormat: Text.PlainText
                                        font.pixelSize: 11
                                        elide: Text.ElideRight
                                        color: theme.secondaryText
                                    }
                                    AccentButton {
                                        flat: true
                                        font.pixelSize: 11
                                        verticalPadding: 2
                                        leftPadding: 6
                                        text: qsTr("Put back")
                                        Accessible.name: qsTr("Put back the mod's own value of %1").arg(setting.modelData.key)
                                        onClicked: page.saveSetting(setting.modelData, setting.modelData.defaultValue)
                                    }
                                }
                            }

                            Loader {
                                sourceComponent: setting.modelData.valueType === "bool" ? switchEditor
                                               : setting.modelData.choices.length > 0 && !setting.modelData.multiple ? choiceEditor
                                               : setting.modelData.minimum !== "" ? rangeEditor : textEditor
                                Component {
                                    id: switchEditor
                                    Switch {
                                        checked: setting.modelData.value.toLowerCase() === "true"
                                        onToggled: backend.updateConfigValue(setting.modelData.section, setting.modelData.key, checked ? "true" : "false")
                                    }
                                }
                                Component {
                                    id: choiceEditor
                                    Choice {
                                        objectName: "settingChoice"
                                        implicitWidth: page.narrow ? 130 : 190
                                        model: setting.modelData.choices
                                        currentIndex: setting.modelData.choices.findIndex(c => c.toLowerCase() === setting.modelData.value.toLowerCase())
                                        displayText: currentIndex < 0 ? setting.modelData.value : currentText
                                        Accessible.name: setting.modelData.key
                                        onActivated: index => page.saveSetting(setting.modelData, setting.modelData.choices[index])
                                    }
                                }
                                Component {
                                    id: rangeEditor
                                    RowLayout {
                                        objectName: "settingRange"
                                        spacing: 6
                                        Slider {
                                            id: slider
                                            implicitWidth: page.narrow ? 70 : 120
                                            from: Number(setting.modelData.minimum)
                                            to: Number(setting.modelData.maximum)
                                            stepSize: setting.modelData.whole ? 1 : 0
                                            snapMode: setting.modelData.whole ? Slider.SnapAlways : Slider.NoSnap
                                            value: Number(setting.modelData.value)
                                            Accessible.name: setting.modelData.key
                                            onMoved: {
                                                number.text = page.rangeText(value, setting.modelData)
                                                settle.restart()
                                            }
                                            // Written once it stops moving, by mouse or by keys.
                                            Timer {
                                                id: settle
                                                interval: 450
                                                onTriggered: slider.pressed ? restart() : page.saveSetting(setting.modelData, number.text)
                                            }
                                        }
                                        Field {
                                            id: number
                                            implicitWidth: 64
                                            text: setting.modelData.value
                                            inputMethodHints: Qt.ImhFormattedNumbersOnly
                                            Accessible.name: setting.modelData.key
                                            onEditingFinished: page.saveSetting(setting.modelData, text)
                                        }
                                    }
                                }
                                Component {
                                    id: textEditor
                                    Field {
                                        implicitWidth: page.narrow ? 130 : 190
                                        text: setting.modelData.value
                                        Accessible.name: setting.modelData.key
                                        Component.onCompleted: cursorPosition = 0 // a long value shows its start
                                        onEditingFinished: page.saveSetting(setting.modelData, text)
                                    }
                                }
                            }
                        }
                    }
                }

                Label {
                    objectName: "modSettingsLimit"
                    Layout.fillWidth: true
                    visible: page.showModSettings && backend.configFields.length >= 500
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    color: theme.secondaryText
                    text: qsTr("Modbox shows the first 500 settings. The rest are only in the file itself.")
                }
            }
        }
    }
}
