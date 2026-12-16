import QtQuick
import QtQuick.Controls

// For games that people mod offline, but that ban for it online.
Label {
    objectName: "antiCheatWarning"
    visible: Boolean(backend.currentGame.hasAntiCheat) && Boolean(backend.currentGame.modsAvailable)
             && !backend.currentGame.modsBlocked
    horizontalAlignment: Text.AlignLeft
    wrapMode: Text.Wrap
    font.pixelSize: 13
    color: theme.readable(theme.colors.yellow, theme.background)
    text: qsTr("%1 uses anti-cheat. Playing online with mods can get your account banned, so only use them offline.").arg(backend.currentGame.title || "")
    textFormat: Text.PlainText
}
