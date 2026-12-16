import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// A list to pick one text from. The texts can be file names from a mod, so they show as written.
ComboBox {
    id: box
    Material.roundedScale: theme.radius

    contentItem: Label {
        leftPadding: box.mirrored ? 0 : 16
        rightPadding: box.mirrored ? 16 : 0
        text: box.displayText
        textFormat: Text.PlainText
        elide: Text.ElideMiddle
        horizontalAlignment: Text.AlignLeft
        verticalAlignment: Text.AlignVCenter
    }
    delegate: ItemDelegate {
        id: option
        required property int index
        required property string modelData
        width: ListView.view.width
        highlighted: box.highlightedIndex === index
        contentItem: Label {
            text: option.modelData
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
            color: box.currentIndex === option.index ? theme.accentText : theme.foreground
        }
    }
}
