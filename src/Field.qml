import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A text field. Its placeholder is also its only label, so it has to read in every theme.
TextField {
    // Said outright, or the gap in the border for the label follows the direction of the typed text.
    horizontalAlignment: TextInput.AlignLeft
    color: theme.foreground
    placeholderTextColor: activeFocus ? theme.accentText : theme.secondaryText
}
