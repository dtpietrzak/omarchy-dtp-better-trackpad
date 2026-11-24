import QtQuick
import Quickshell
import Quickshell.Io
import Quickshell.Wayland

// The on-screen debugger for omarchy-dtp-inertial: a small panel in the top-right
// corner of the screen showing what the scrolling is doing. It reads the numbers the
// daemon writes while `overlay = yes` and never touches the scrolling itself. Clicks
// go straight through it.
//
// Start it with `omarchy-dtp-inertial debug on`, stop it with `debug off`.
ShellRoot {
    id: root

    readonly property string statsPath: Quickshell.env("OMARCHY_DTP_INERTIAL_STATS") || "/run/omarchy-dtp-inertial/stats.json"
    property var s: null
    property real now: Date.now()
    readonly property bool fresh: s !== null && now - s.at < 2500
    readonly property string mono: "JetBrainsMono Nerd Font"
    readonly property color fg: "#e6e6e6"
    readonly property color dim: "#8a8a93"
    readonly property color accent: !fresh ? "#f87171" : s.state === "coasting" ? "#22c55e" : s.state === "scrolling" ? "#38bdf8" : "#8a8a93"

    function fmt(n) { return Math.round(n).toLocaleString(Qt.locale("en_US"), "f", 0) }
    function secs(ms) { return (ms / 1000).toFixed(1) + " s" }
    // Where a release speed lands between the gentlest and the hardest flick, 0 to 1.
    function along(speed) {
        if (!s) return 0
        var lo = s.settings.minVelocity, hi = s.settings.maxVelocity
        return hi > lo ? Math.max(0, Math.min(1, (speed - lo) / (hi - lo))) : 0
    }

    FileView {
        id: file
        path: root.statsPath
        printErrors: false
        onLoaded: {
            try { root.s = JSON.parse(file.text()) } catch (e) {}
        }
    }

    // The daemon replaces the file each time; read it again a few times a second.
    Timer {
        interval: 60
        running: true
        repeat: true
        onTriggered: {
            root.now = Date.now()
            file.reload()
        }
    }

    PanelWindow {
        id: win
        anchors { top: true; right: true }
        margins { top: 14; right: 14 }
        implicitWidth: 292
        implicitHeight: panel.implicitHeight + 24
        color: "transparent"
        exclusionMode: ExclusionMode.Ignore
        WlrLayershell.layer: WlrLayer.Overlay
        WlrLayershell.namespace: "omarchy-dtp-inertial-debug"
        WlrLayershell.keyboardFocus: WlrKeyboardFocus.None
        // Show only; never take a click from what is underneath.
        mask: Region {}

        Rectangle {
            anchors.fill: parent
            radius: 8
            color: Qt.rgba(0.05, 0.05, 0.07, 0.86)
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.12)

            Column {
                id: panel
                x: 12
                y: 12
                width: parent.width - 24
                spacing: 3

                // Title and state
                Row {
                    width: parent.width
                    Text { text: "INERTIAL"; color: root.fg; font.family: root.mono; font.pixelSize: 12; font.bold: true; width: parent.width - stateLabel.width }
                    Text {
                        id: stateLabel
                        text: !root.s ? "no data" : !root.fresh ? "stale" : "● " + root.s.state
                        color: root.accent
                        font.family: root.mono
                        font.pixelSize: 12
                        font.bold: true
                    }
                }
                Text {
                    visible: !root.fresh
                    width: parent.width
                    wrapMode: Text.WordWrap
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 10
                    text: !root.s ? "Waiting for the daemon. Is omarchy-dtp-inertial.service running, and installed from the latest version?"
                                  : "The daemon stopped updating this."
                }

                Item { width: 1; height: 4; visible: root.fresh }

                // Live finger speed against the thresholds
                Item {
                    visible: root.fresh
                    width: parent.width
                    height: 34
                    Text { text: "finger"; color: root.dim; font.family: root.mono; font.pixelSize: 11 }
                    Text {
                        anchors.right: parent.right
                        text: root.s ? root.fmt(root.s.fingerSpeed) + " px/s" : ""
                        color: root.fg
                        font.family: root.mono
                        font.pixelSize: 11
                    }
                    Rectangle {
                        id: bar
                        y: 17
                        width: parent.width
                        height: 6
                        radius: 3
                        color: Qt.rgba(1, 1, 1, 0.1)
                        Rectangle {
                            width: bar.width * root.along(root.s ? root.s.fingerSpeed : 0)
                            height: parent.height
                            radius: 3
                            color: root.s && root.s.fingerSpeed >= root.s.settings.minVelocity ? "#22c55e" : "#38bdf8"
                        }
                    }
                    Text { y: 24; text: "min " + (root.s ? root.fmt(root.s.settings.minVelocity) : ""); color: root.dim; font.family: root.mono; font.pixelSize: 9 }
                    Text { y: 24; anchors.right: parent.right; text: "max " + (root.s ? root.fmt(root.s.settings.maxVelocity) : ""); color: root.dim; font.family: root.mono; font.pixelSize: 9 }
                }

                Text {
                    visible: root.fresh
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? "step " + root.s.stepRaw.toFixed(1) + " raw = " + root.s.stepPx.toFixed(1) + " px  ·  " + root.fmt(root.s.eventsPerSecond) + "/s" : ""
                }
                Text {
                    visible: root.fresh && root.s.state === "scrolling"
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? "peak " + root.fmt(root.s.peakSpeed) + " px/s" : ""
                }

                Rectangle { visible: root.fresh; width: parent.width; height: 1; color: Qt.rgba(1, 1, 1, 0.1) }

                // The last lift
                Text { visible: root.fresh; text: "LAST LIFT"; color: root.dim; font.family: root.mono; font.pixelSize: 10; font.bold: true }
                Text {
                    visible: root.fresh && root.s.last.any
                    width: parent.width
                    textFormat: Text.PlainText
                    color: root.s && root.s.last.coasted ? "#22c55e" : root.fg
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? root.fmt(root.s.last.speed) + " px/s  → " + (root.s.last.coasted ? "coasts" : "no coast: " + root.s.last.reason) : ""
                }
                Text {
                    visible: root.fresh && root.s.last.any
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? "peak " + root.fmt(root.s.last.peak) + "  ·  gap " + root.fmt(root.s.last.gapMs) + " ms" : ""
                }
                Text {
                    visible: root.fresh && root.s.last.any && root.s.last.coasted
                    color: root.fg
                    font.family: root.mono
                    font.pixelSize: 11
                    // Which way the fingers went and which way the coast is sent. With natural scrolling
                    // the page should keep going the way the fingers went.
                    text: root.s ? "fingers " + (root.s.last.fingerDir > 0 ? "↑" : "↓") + "  → sends wheel " + (root.s.last.wheelDir > 0 ? "↑" : "↓") + " (page scrolls " + (root.s.last.wheelDir > 0 ? "up" : "down") + ")" : ""
                }
                Text {
                    visible: root.fresh && root.s.last.any && root.s.last.coasted
                    color: root.fg
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? "tau " + root.secs(root.s.last.tauMs) + "  ·  ~" + root.secs(root.s.last.totalMs) + " in all" : ""
                }
                Text {
                    visible: root.fresh && root.s.last.any && root.s.last.coasted
                    color: root.fg
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? "line " + Math.round(root.along(root.s.last.speed) * 100) + "%  ·  " + (root.s.state === "coasting" ? "still moving" : "moved " + root.fmt(root.s.last.distancePx) + " px") : ""
                }
                Text { visible: root.fresh && root.s && !root.s.last.any; text: "none yet"; color: root.dim; font.family: root.mono; font.pixelSize: 11 }

                // The coast in progress
                Rectangle { visible: root.fresh && root.s.state === "coasting"; width: parent.width; height: 1; color: Qt.rgba(1, 1, 1, 0.1) }
                Text { visible: root.fresh && root.s.state === "coasting"; text: "COASTING"; color: "#22c55e"; font.family: root.mono; font.pixelSize: 10; font.bold: true }
                Text {
                    visible: root.fresh && root.s.state === "coasting"
                    color: root.fg
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? root.fmt(root.s.coast.speed) + " px/s  ·  " + root.secs(root.s.coast.elapsedMs) : ""
                }
                Text {
                    visible: root.fresh && root.s.state === "coasting"
                    color: root.fg
                    font.family: root.mono
                    font.pixelSize: 11
                    text: root.s ? "moved " + root.fmt(root.s.coast.distancePx) + " px  ·  " + root.fmt(root.s.coast.wheelUnits) + " wheel" : ""
                }

                Rectangle { visible: root.fresh; width: parent.width; height: 1; color: Qt.rgba(1, 1, 1, 0.1) }

                // Settings in force
                Text {
                    visible: root.fresh
                    width: parent.width
                    wrapMode: Text.WordWrap
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 10
                    text: root.s ? "glide " + root.fmt(root.s.settings.glideMinMs) + "–" + root.fmt(root.s.settings.glideMaxMs) + " ms  ·  gain " + root.s.settings.gain.toFixed(2) + "  ·  " + (root.s.settings.enabled ? "on" : "OFF") : ""
                }
                // The last few release speeds, newest first; green ones coasted
                Row {
                    visible: root.fresh && root.s.history.length > 0
                    spacing: 7
                    Text { text: "lifts"; color: root.dim; font.family: root.mono; font.pixelSize: 10 }
                    Repeater {
                        model: root.s ? root.s.history : []
                        Text {
                            required property var modelData
                            text: root.fmt(modelData.speed)
                            color: modelData.coasted ? "#22c55e" : root.dim
                            font.family: root.mono
                            font.pixelSize: 10
                        }
                    }
                }
                Text {
                    visible: root.fresh
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 10
                    text: root.s ? root.s.flicks + " of " + root.s.lifts + " lifts coasted" : ""
                }
                Text {
                    visible: root.fresh
                    width: parent.width
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 9
                    text: root.s ? root.s.device : ""
                }
            }
        }
    }
}
