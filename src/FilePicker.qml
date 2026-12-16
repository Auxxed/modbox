import QtQuick
import QtQuick.Dialogs

// The file and folder windows, loaded the first time one is opened.
Item {
    id: picker
    signal picked(string path)

    function pickFile() { fileDialog.open() }
    function pickFolder() { folderDialog.open() }

    FileDialog {
        id: fileDialog
        title: qsTr("Pick a mod file")
        nameFilters: [qsTr("Mods and packs (%1)").arg("*.zip *.7z *.rar *.pak *.dll *.json *.r2z"), qsTr("All files (%1)").arg("*")]
        onAccepted: picker.picked(selectedFile.toString())
    }
    FolderDialog {
        id: folderDialog
        title: qsTr("Pick the game's folder")
        onAccepted: picker.picked(selectedFolder.toString())
    }
}
