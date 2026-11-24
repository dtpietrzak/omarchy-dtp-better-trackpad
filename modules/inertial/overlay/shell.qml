import QtQuick
import Quickshell
import Quickshell.Io
import Quickshell.Wayland

// The on-screen debugger for omarchy-dtp-inertial: a small panel in the top-right
// corner of the screen showing what the scrolling is doing. It reads the numbers the
// daemon writes while `overlay = yes` and never touches the scrolling itself. Clicks
// go straight through it.
//
// A light flick is over in a fraction of a second, so the summary of the last whole
// scroll stays on screen until the next one starts, and the recent ones are listed
// under it.
//
// Start it with `omarchy-dtp-inertial debug on`, stop it with `debug off`.
ShellRoot {
    id: root

    readonly property string statsPath: Quickshell.env("OMARCHY_DTP_INERTIAL_STATS") || "/run/omarchy-dtp-inertial/stats.json"
    property var s: null
    property real now: Date.now()
    readonly property bool fresh: s !== null && now - s.at < 2500
    readonly property bool scrolling: fresh && s.state === "scrolling"
    readonly property bool coasting: fresh && s.state === "coasting"
    readonly property string mono: "JetBrainsMono Nerd Font"
    readonly property color fg: "#e6e6e6"
    readonly property color dim: "#8a8a93"
    readonly property color good: "#22c55e"
    readonly property color accent: !fresh ? "#f87171" : coasting ? good : scrolling ? "#38bdf8" : dim

    // Small numbers keep a decimal: the slow end of the acceleration curve is under 10 px/s.
    function fmt(n) { return Math.abs(n) < 10 && n !== Math.round(n) ? n.toFixed(1) : Math.round(n).toLocaleString(Qt.locale("en_US"), "f", 0) }
    function secs(ms) { return (ms / 1000).toFixed(1) + " s" }
    function ms(n) { return Math.round(n) + " ms" }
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

    // One labelled line: a dim label and its value.
    component Line: Row {
        property string label
        property string value
        property color valueColor: root.fg
        spacing: 8
        Text { text: parent.label; color: root.dim; font.family: root.mono; font.pixelSize: 11; width: 74 }
        Text { text: parent.value; color: parent.valueColor; font.family: root.mono; font.pixelSize: 11 }
    }

    component Rule: Rectangle {
        width: parent ? parent.width : 0
        height: 1
        color: Qt.rgba(1, 1, 1, 0.1)
    }

    PanelWindow {
        id: win
        anchors { top: true; right: true }
        margins { top: 14; right: 14 }
        implicitWidth: 330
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
            color: Qt.rgba(0.05, 0.05, 0.07, 0.88)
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

                Item { width: 1; height: 2; visible: root.fresh }

                // The fingers right now, against the thresholds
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
                            color: root.s && root.s.fingerSpeed >= root.s.settings.minVelocity ? root.good : "#38bdf8"
                        }
                    }
                    Text { y: 24; text: "min " + (root.s ? root.fmt(root.s.settings.minVelocity) : ""); color: root.dim; font.family: root.mono; font.pixelSize: 9 }
                    Text { y: 24; anchors.right: parent.right; text: "max " + (root.s ? root.fmt(root.s.settings.maxVelocity) : ""); color: root.dim; font.family: root.mono; font.pixelSize: 9 }
                }
                Line {
                    visible: root.fresh
                    label: "scroll"
                    // What the acceleration curve makes of the finger speed above.
                    value: root.s ? root.fmt(root.s.scrollSpeed) + " px/s" + (root.s.fingerSpeed > 0 ? "  ·  ×" + (root.s.scrollSpeed / root.s.fingerSpeed).toFixed(2) : "") : ""
                }
                Line {
                    visible: root.fresh
                    label: "step"
                    value: root.s ? root.s.stepRaw.toFixed(1) + " raw = " + root.s.stepPx.toFixed(1) + " px  ·  " + root.fmt(root.s.eventsPerSecond) + "/s" : ""
                    valueColor: root.dim
                }

                Rule { visible: root.fresh }

                // The scroll in progress, live while the fingers are down
                Text { visible: root.scrolling; text: "THIS SCROLL"; color: "#38bdf8"; font.family: root.mono; font.pixelSize: 10; font.bold: true }
                Line { visible: root.scrolling; label: "time"; value: root.s ? root.ms(root.s.current.durationMs) + "  ·  " + root.s.current.steps + " steps" : "" }
                Line { visible: root.scrolling; label: "scrolled"; value: root.s ? root.fmt(root.s.current.scrolledPx) + " px" : "" }
                Line { visible: root.scrolling; label: "peak"; value: root.s ? root.fmt(root.s.peakSpeed) + " px/s" : "" }

                // The last whole scroll: stays until the next one starts
                Text { visible: root.fresh && !root.scrolling; text: "LAST SCROLL"; color: root.dim; font.family: root.mono; font.pixelSize: 10; font.bold: true }
                Text { visible: root.fresh && !root.scrolling && !root.s.last.any; text: "none yet"; color: root.dim; font.family: root.mono; font.pixelSize: 11 }
                Column {
                    visible: root.fresh && !root.scrolling && root.s.last.any
                    spacing: 3
                    width: parent.width
                    Line { label: "time"; value: root.s ? root.ms(root.s.last.durationMs) + "  ·  " + root.s.last.steps + " steps" : "" }
                    Line { label: "scrolled"; value: root.s ? root.fmt(root.s.last.scrolledPx) + " px  ·  avg " + root.fmt(root.s.last.avgSpeed) + " px/s" : "" }
                    Line { label: "peak"; value: root.s ? root.fmt(root.s.last.peak) + " px/s" : "" }
                    Line {
                        label: "release"
                        value: root.s ? root.fmt(root.s.last.speed) + " px/s  ·  gap " + root.ms(root.s.last.gapMs) : ""
                        valueColor: root.s && root.s.last.coasted ? root.good : root.fg
                    }
                    Line {
                        label: "result"
                        value: root.s ? (root.s.last.coasted ? "coasts" : "no coast: " + root.s.last.reason) : ""
                        valueColor: root.s && root.s.last.coasted ? root.good : "#fbbf24"
                    }
                    Line {
                        visible: root.s && root.s.last.coasted
                        label: "direction"
                        // Which way the fingers went. The virtual fingers carry on the same way, and the
                        // desktop applies natural scrolling to them like to real ones.
                        value: root.s ? "fingers " + (root.s.last.fingerDir > 0 ? "↑" : "↓") + " → virtual fingers keep going " + (root.s.last.fingerDir > 0 ? "↑" : "↓") : ""
                    }
                    Line {
                        visible: root.s && root.s.last.coasted
                        label: "glide"
                        value: root.s ? "tau " + root.secs(root.s.last.tauMs) + " · ~" + root.secs(root.s.last.totalMs) + " · line " + Math.round(root.along(root.s.last.speed) * 100) + "%" : ""
                    }
                }

                // The coast in progress
                Text { visible: root.coasting; text: "COASTING"; color: root.good; font.family: root.mono; font.pixelSize: 10; font.bold: true }
                Line { visible: root.coasting; label: "speed"; value: root.s ? root.fmt(root.s.coast.speed) + " px/s  ·  " + root.secs(root.s.coast.elapsedMs) : "" }
                Line { visible: root.coasting; label: "moved"; value: root.s ? root.fmt(root.s.coast.distancePx) + " px  ·  " + root.fmt(root.s.coast.fingerMm) + " mm of virtual finger" : "" }

                Rule { visible: root.fresh && root.s.history.length > 0 }

                // The recent scrolls, newest first: how long, how far, how fast, and whether it coasted
                Text { visible: root.fresh && root.s.history.length > 0; text: "RECENT SCROLLS"; color: root.dim; font.family: root.mono; font.pixelSize: 10; font.bold: true }
                Text {
                    visible: root.fresh && root.s.history.length > 0
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 9
                    text: "  " + "time".padStart(7) + "px".padStart(7) + "peak".padStart(7) + "release".padStart(8)
                }
                Repeater {
                    model: root.s ? root.s.history : []
                    Text {
                        required property var modelData
                        color: modelData.coasted ? root.good : root.dim
                        font.family: root.mono
                        font.pixelSize: 10
                        textFormat: Text.PlainText
                        text: (modelData.coasted ? "✓ " : "✗ ") + root.ms(modelData.durationMs).padStart(7) + root.fmt(modelData.scrolledPx).padStart(7)
                              + root.fmt(modelData.peak).padStart(7) + root.fmt(modelData.speed).padStart(8)
                    }
                }

                Rule { visible: root.fresh }

                // Settings in force and the totals
                Text {
                    visible: root.fresh
                    width: parent.width
                    wrapMode: Text.WordWrap
                    color: root.dim
                    font.family: root.mono
                    font.pixelSize: 10
                    text: root.s ? "glide " + root.fmt(root.s.settings.glideMinMs) + "–" + root.fmt(root.s.settings.glideMaxMs) + " ms · gain " + root.s.settings.gain.toFixed(2) + "  ·  " + (root.s.settings.enabled ? "" : "OFF · ") + root.s.flicks + "/" + root.s.lifts + " coasted" : ""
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
