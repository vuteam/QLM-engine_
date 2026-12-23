import QtQuick 2.15

Rectangle {
    id: root
    width: 1920
    height: 1080
    color: "#07121f"
    focus: true

    // Set from Python (Screens/Menu.py, MainMenu) via eQmlRenderer.
    property string titleText: "Main menu"
    property string entriesText: ""
    property var entries: entriesText ? entriesText.split("\u001f") : []
    property int selected: 0
    property string clockText: ""
    property string dateText: ""

    property var accents: ["#22d3ee", "#a78bfa", "#fbbf24", "#34d399",
                           "#fb7185", "#60a5fa", "#f472b6", "#2dd4bf"]
    property real cardWidth: entries.length > 0
        ? Math.min(330, (1720 - (entries.length - 1) * 28) / entries.length)
        : 330

    function refreshClock() {
        var now = new Date()
        clockText = Qt.formatTime(now, "hh:mm")
        dateText = Qt.formatDate(now, "dddd dd MMMM yyyy")
    }

    function selectNext() {
        if (entries.length > 0)
            selected = (selected + 1) % entries.length
    }

    function selectPrev() {
        if (entries.length > 0)
            selected = (selected - 1 + entries.length) % entries.length
    }

    onEntriesTextChanged: {
        if (selected < 0 || selected >= entries.length)
            selected = 0
    }

    Keys.onPressed: {
        if (event.key === Qt.Key_Right || event.key === Qt.Key_Down) {
            selectNext()
            event.accepted = true
        } else if (event.key === Qt.Key_Left || event.key === Qt.Key_Up) {
            selectPrev()
            event.accepted = true
        }
    }

    Component.onCompleted: refreshClock()
    Timer {
        interval: 1000
        repeat: true
        running: true
        onTriggered: refreshClock()
    }

    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#050b14" }
            GradientStop { position: 0.55; color: "#0a1e35" }
            GradientStop { position: 1.0; color: "#071426" }
        }
    }

    // Soft decorative glow, top right.
    Rectangle {
        x: 1420; y: -340; width: 760; height: 760; radius: 380
        color: "#12314e"; opacity: 0.35
    }
    Rectangle {
        x: -260; y: 760; width: 560; height: 560; radius: 280
        color: "#0d2a44"; opacity: 0.30
    }

    Text {
        x: 100; y: 66
        text: root.titleText
        color: "#f3f8ff"
        font.pixelSize: 56
        font.bold: true
    }
    Text {
        x: 102; y: 142
        text: "Select an item and press OK"
        color: "#8caac0"
        font.pixelSize: 25
    }

    Text {
        anchors.right: parent.right
        anchors.rightMargin: 100
        y: 58
        text: root.clockText
        color: "#f3f8ff"
        font.pixelSize: 48
        font.bold: true
    }
    Text {
        anchors.right: parent.right
        anchors.rightMargin: 100
        y: 124
        text: root.dateText
        color: "#8caac0"
        font.pixelSize: 24
    }

    Rectangle {
        x: 100; y: 196; width: 1720; height: 2
        color: "#1d3a54"
    }

    Row {
        anchors.horizontalCenter: parent.horizontalCenter
        y: 430
        spacing: 28

        Repeater {
            model: root.entries.length

            Rectangle {
                id: card
                property bool isSelected: index === root.selected
                property string accent: root.accents[index % root.accents.length]

                width: root.cardWidth
                height: 330
                radius: 26
                y: isSelected ? -14 : 0
                scale: isSelected ? 1.06 : 1.0
                z: isSelected ? 2 : 1

                color: isSelected ? "#16344f" : "#0d1f33"
                border.width: isSelected ? 4 : 1
                border.color: isSelected ? accent : "#28455e"

                Behavior on color { ColorAnimation { duration: 160 } }
                Behavior on y { NumberAnimation { duration: 180 } }
                Behavior on scale { NumberAnimation { duration: 180 } }

                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: 52
                    width: 112; height: 112; radius: 56
                    color: card.accent
                    opacity: card.isSelected ? 1.0 : 0.5

                    Behavior on opacity { NumberAnimation { duration: 160 } }

                    Text {
                        anchors.centerIn: parent
                        text: modelData ? modelData.charAt(0).toUpperCase() : ""
                        color: "#ffffff"
                        font.pixelSize: 54
                        font.bold: true
                    }
                }

                Text {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.margins: 18
                    y: 192
                    height: 76
                    text: modelData
                    color: card.isSelected ? "#ffffff" : "#a9c2d8"
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    font.pixelSize: 28
                    font.bold: card.isSelected
                }

                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: 288
                    text: "PRESS OK"
                    visible: card.isSelected
                    color: card.accent
                    font.pixelSize: 19
                    font.bold: true
                    font.letterSpacing: 3
                }
            }
        }
    }

    Rectangle {
        x: 100; y: 938; width: 1720; height: 2
        color: "#1d3a54"
    }
    Text {
        anchors.horizontalCenter: parent.horizontalCenter
        y: 968
        text: "LEFT / RIGHT : SELECT      OK : OPEN      EXIT : CLOSE"
        color: "#7e97ad"
        font.pixelSize: 22
        font.letterSpacing: 2
    }
}
