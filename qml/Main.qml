import QtQuick
import QtQuick.Window
import VeyAmoox 1.0
import "Strings.js" as S

Window {
    id: win
    visible: false          // shown from C++ once the graphics device is configured
    width: 1280
    height: 720
    minimumWidth: 720
    minimumHeight: 420
    color: Theme.bg
    Binding { target: Theme; property: "custom"; value: player.customThemes }
    Binding { target: Theme; property: "name"; value: player.theme }
    Binding { target: Theme; property: "opaque"; value: player.opaqueUi }
    title: player.hasMedia ? player.title + " — VeyAmoox" : "VeyAmoox"


    readonly property bool fs: visibility === Window.FullScreen
    // small screens (Steam Deck and other handhelds, under ~10" wide) and small windows: the menu fills the whole window
    readonly property real screenMm: Screen.pixelDensity > 0 ? Screen.width * Screen.devicePixelRatio / Screen.pixelDensity : 1000
    readonly property bool compactMenu: handheld || Qt.application.arguments.indexOf("--compact-menu") >= 0 || screenMm < 260 || width < 1000
    property bool panelOpen: startPanel
    Binding { target: player; property: "meterWanted"; value: win.panelOpen }   // the spectrum is only updated while it shows
    property bool controlsShown: true

    // texts: Strings.js; player.language is the chosen language (follows the system unless one is picked)
    function t(k) { var s = S.strings[player.language] || S.strings.en; if (s[k] !== undefined) return s[k]; return S.strings.en[k] !== undefined ? S.strings.en[k] : k }
    function wake() { controlsShown = true; hideTimer.restart() }
    // Quit VeyAmoox (start screen, menu, bottom bar): the source is closed first, then VeyAmoox quits
    function quitApp() {
        panelOpen = false
        if (player.hasMedia) player.closeMedia()
        Qt.quit()
    }
    // the pointer goes with the controls while something plays, in a window too (moving the mouse brings both back)
    readonly property bool pointerHidden: !controlsShown && player.hasMedia
    onPointerHiddenChanged: player.setPointerHidden(pointerHidden)
    readonly property var scales: [1.0, 1.5, 2.0, 3.0]

    Timer { id: hideTimer; interval: 1500; onTriggered: if (player.playing && !panelOpen && !keepControls && !barHover.hovered) controlsShown = false }

    // ------------------------------------------------------------- video surface
    // HDR output: the whole window is drawn into an FP16 layer and converted to scRGB light for the HDR swapchain
    Item {
    id: hdrRoot
    anchors.fill: parent
    layer.enabled: player.hdrOutputActive
    layer.format: ShaderEffectSource.RGBA16F
    layer.effect: ShaderEffect {
        property real white: 203.0
        property real mode: player.hdrModeActive
        fragmentShader: "qrc:/shaders/hdr_window.frag.qsb"
    }

    // paused: 0..1, eased, for the dimmed and desaturated picture and the pause sign
    property real pausedAmt: player.hasMedia && !player.playing ? 1 : 0
    readonly property real dimAmt: player.pauseDim ? pausedAmt : 0
    Behavior on pausedAmt { NumberAnimation { duration: 180; easing.type: Easing.OutQuad } }
    // (with HDR output or Qt's software renderer the picture is only dimmed, by the rectangle below)
    readonly property bool pausedShader: !player.hdrOutputActive && GraphicsInfo.api !== GraphicsInfo.Software

    VideoItem {
        id: video; anchors.fill: parent; bridge: player
        // HDR output: the picture is PQ-coded; this layer turns it into extended sRGB for the window layer below
        layer.enabled: player.hdrOutputActive || (hdrRoot.pausedShader && hdrRoot.dimAmt > 0)
        layer.effect: player.hdrOutputActive ? pqEffect : pausedEffect
        Component { id: pqEffect; ShaderEffect { fragmentShader: "qrc:/shaders/pq_video.frag.qsb" } }
        Component { id: pausedEffect; ShaderEffect { property real amount: hdrRoot.dimAmt; fragmentShader: "qrc:/shaders/paused.frag.qsb" } }
    }
    Rectangle { anchors.fill: parent; color: "black"; visible: !hdrRoot.pausedShader; opacity: 0.3 * hdrRoot.dimAmt }

    // the pause sign: two white bars with a black outline, readable on any picture
    Row {
        anchors.centerIn: parent
        visible: player.pauseSign && hdrRoot.pausedAmt > 0
        opacity: hdrRoot.pausedAmt
        scale: 0.9 + 0.1 * hdrRoot.pausedAmt
        spacing: 22
        Repeater {
            model: 2
            Rectangle { width: 26; height: 88; radius: 4; color: "white"; border.color: "black"; border.width: 3; antialiasing: true }
        }
    }


    // ------------------------------------------------------------- start screen (nothing playing)
    Item {
        id: startCol
        visible: !player.hasMedia
        anchors.fill: parent
        readonly property real k: Math.max(0.85, Math.min(1.5, win.height / 900))
        property string lastDev: player.lastCaptureDevice()
        property string lastName: player.lastCaptureName()
        // (mediaChanged also comes whenever the signal line changes: the controls show only when a source opens)
        property bool hadMedia: false
        Connections { target: player; function onMediaChanged() {
            if (!player.hasMedia) { startCol.lastDev = player.lastCaptureDevice(); startCol.lastName = player.lastCaptureName() }
            else if (!startCol.hadMedia) wake()
            startCol.hadMedia = player.hasMedia } }
        Row {
            anchors { right: parent.right; top: parent.top; margins: 12 * startCol.k }
            spacing: 4 * startCol.k
            IconButton { size: 40 * startCol.k; source: "icons/system.svg"; onClicked: win.panelOpen = true }
            IconButton { size: 40 * startCol.k; source: "icons/power.svg"; onClicked: win.quitApp() }
        }
        Column {
            anchors.centerIn: parent
            spacing: 14 * startCol.k
            Image { anchors.horizontalCenter: parent.horizontalCenter; source: Theme.logo; sourceSize: Qt.size(96, 96)
                width: 64 * startCol.k; height: width }
            Text { anchors.horizontalCenter: parent.horizontalCenter; font.family: Theme.font; font.pixelSize: 15 * startCol.k; color: Theme.muted
                text: startCol.lastDev !== "" ? t("startResume").replace("%1", startCol.lastName !== "" ? startCol.lastName : startCol.lastDev)
                                              : t("startNoSource") }
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 8 * startCol.k
                Rectangle {
                    visible: startCol.lastDev !== ""
                    width: openText.implicitWidth + 32 * startCol.k; height: 36 * startCol.k; radius: 6 * Theme.round
                    color: openMa.containsMouse ? Theme.accentHover : Theme.accent
                    Text { id: openText; anchors.centerIn: parent; font.family: Theme.font; font.pixelSize: 14 * startCol.k; color: Theme.accentInk; text: t("startOpen") }
                    MouseArea { id: openMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: player.openCaptureAuto(startCol.lastDev) }
                }
                Rectangle {
                    width: capText.implicitWidth + 32 * startCol.k; height: 36 * startCol.k; radius: 6 * Theme.round
                    color: capMa.containsMouse ? Theme.surfaceHover : Theme.surface
                    Text { id: capText; anchors.centerIn: parent; font.family: Theme.font; font.pixelSize: 14 * startCol.k; color: Theme.heading; text: t("startChoose") }
                    MouseArea { id: capMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: capDlg.openDialog() }
                }
            }
        }
        Text { anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: 14 * startCol.k }
            font.family: Theme.font; text: t("hint"); color: Theme.dim; font.pixelSize: 12 * startCol.k }
    }

    // mpv's mouse: right click pauses, double click toggles fullscreen, the wheel changes the volume
    MouseArea {
        id: videoMouse
        anchors.fill: parent
        hoverEnabled: true
        enabled: player.hasMedia
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        cursorShape: win.controlsShown ? Qt.ArrowCursor : Qt.BlankCursor
        // while the controls are hidden, the mouse brings them back only as set (Display -> Controls): never, after a
        // big move (about 160 px within half a second), or on any move
        property real ax: 0
        property real ay: 0
        property double at: 0
        onPositionChanged: (m) => {
            if (player.syntheticMove()) return   // gamescope keep-alive, not the user
            if (win.controlsShown) { wake(); return }
            const now = Date.now()
            if (player.mouseWake === 0) return
            if (player.mouseWake === 2) { wake(); return }
            if (now - at > 500) { ax = m.x; ay = m.y; at = now; return }
            if (Math.abs(m.x - ax) + Math.abs(m.y - ay) > 160) wake()
        }
        // on press, so a quick second right click is not taken as a double click and lost
        onPressed: (m) => { if (m.button === Qt.RightButton && player.rightPause) player.togglePlay(); wake() }
        onDoubleClicked: (m) => { if (m.button === Qt.LeftButton) win.visibility = fs ? Window.Windowed : Window.FullScreen }
        onWheel: (w) => {
            player.muted = false
            player.volume = Math.max(0, Math.min(1.0, player.volume + (w.angleDelta.y > 0 ? 0.05 : -0.05)))
            wake()
        }
    }

    // ------------------------------------------------------------- status toast
    Rectangle {
        visible: player.status !== ""
        anchors { top: parent.top; horizontalCenter: parent.horizontalCenter; topMargin: 18 }
        width: Math.min(parent.width - 40, toastText.implicitWidth + 32); height: 36; radius: 18 * Theme.round; color: player.hdrOutputActive ? Qt.rgba(Theme.toast.r, Theme.toast.g, Theme.toast.b, 1) : Theme.toast
        border.color: Theme.accentLine
        Text { font.family: Theme.font; id: toastText; anchors.centerIn: parent; text: player.status; color: Theme.warn; font.pixelSize: 14; elide: Text.ElideRight; width: parent.width - 28; horizontalAlignment: Text.AlignHCenter }
    }

    // short confirmations (profile loaded, clip or screenshot saved)
    Rectangle {
        visible: player.notice !== "" && player.status === ""
        anchors { top: parent.top; horizontalCenter: parent.horizontalCenter; topMargin: 18 }
        width: Math.min(parent.width - 40, noticeText.implicitWidth + 32); height: 36; radius: 18 * Theme.round; color: player.hdrOutputActive ? Qt.rgba(Theme.toast.r, Theme.toast.g, Theme.toast.b, 1) : Theme.toast
        border.color: Theme.okLine
        Text { font.family: Theme.font; id: noticeText; anchors.centerIn: parent; text: player.notice; color: Theme.ok; font.pixelSize: 14; elide: Text.ElideRight; width: parent.width - 28; horizontalAlignment: Text.AlignHCenter }
    }

    // frame-time overlay (F3)
    Rectangle {
        id: ftOverlay
        visible: player.overlay
        z: 6
        anchors { left: parent.left; bottom: parent.bottom; leftMargin: 16; bottomMargin: 90 }
        width: 440; height: ftCol.implicitHeight + 16; radius: 10 * Theme.round
        color: player.hdrOutputActive ? Theme.bg : Theme.overlay; border.color: Theme.border
        Column {
            id: ftCol
            x: 8; y: 8; width: parent.width - 16; spacing: 6
            Text { width: parent.width; wrapMode: Text.Wrap; text: player.overlayStats; color: Theme.text; font.pixelSize: 13; font.family: "monospace" }
            Canvas {
                id: ftCanvas
                width: parent.width; height: 70
                onPaint: {
                    const ctx = getContext("2d");
                    ctx.reset();
                    const g = player.overlayGraph, n = g.length;
                    const target = player.overlayTarget;
                    const top = Math.max(target * 2.5, 20);
                    ctx.fillStyle = "rgba(255,255,255,0.05)";
                    ctx.fillRect(0, 0, width, height);
                    if (target > 0) {   // average frame time
                        const y = height - target / top * height;
                        ctx.strokeStyle = Qt.rgba(Theme.ok.r, Theme.ok.g, Theme.ok.b, 0.7); ctx.lineWidth = 1;
                        ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(width, y); ctx.stroke();
                    }
                    if (n < 2) return;
                    ctx.strokeStyle = Theme.accent; ctx.lineWidth = 1.5;
                    ctx.beginPath();
                    for (let i = 0; i < n; ++i) {
                        const x = i * width / (n - 1);
                        const y = height - Math.min(g[i], top) / top * height;
                        if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
                    }
                    ctx.stroke();
                }
                Connections { target: player; function onOverlayTick() { ftCanvas.requestPaint() } }
            }
            Text { font.family: Theme.font; text: t("overlayHint"); color: Theme.dim; font.pixelSize: 12 }
        }
    }

    // recording: a dot and the time in the top right (only the picture is recorded, not the UI)
    Row {
        visible: player.recording
        anchors { top: parent.top; right: parent.right; topMargin: 12; rightMargin: 14 }
        spacing: 6; z: 5
        Rectangle { width: 10; height: 10; radius: 5; color: Theme.live; border.color: "black"; border.width: 1; anchors.verticalCenter: parent.verticalCenter
            SequentialAnimation on opacity { running: player.recording; loops: Animation.Infinite
                NumberAnimation { to: 0.35; duration: 700 } NumberAnimation { to: 1; duration: 700 } } }
        Text { font.family: Theme.font; font.pixelSize: 13; font.weight: Font.DemiBold; color: "white"; style: Text.Outline; styleColor: "black"
            text: Math.floor(player.recSeconds / 60) + ":" + ("0" + player.recSeconds % 60).slice(-2) }
    }

    // ------------------------------------------------------------- bottom bar (like mpv's OSC)
    Rectangle {
        id: bottomBar
        visible: player.hasMedia
        enabled: controlsShown   // hidden: its buttons do nothing, and the mouse goes to the picture (and its deadzone)
        // the bar stays while the pointer is on it (also while dragging the volume), and hides a moment after it leaves
        HoverHandler { id: barHover; onHoveredChanged: if (!hovered) hideTimer.restart() }
        anchors { bottom: parent.bottom; left: parent.left; right: parent.right }
        // larger on handhelds and small screens, so the buttons are easy to hit with a finger
        readonly property real k: win.compactMenu ? 1.4 : 1.0
        height: 44 * k
        color: Theme.barTop
        opacity: controlsShown ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 150 } }
        MouseArea { anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.AllButtons; onPositionChanged: wake() }   // keeps the bar while the pointer is on it
        Row {
            id: leftRow
            anchors { left: parent.left; leftMargin: 6; verticalCenter: parent.verticalCenter }
            spacing: 2
            IconButton { size: 36 * bottomBar.k; source: player.playing ? "icons/pause.svg" : "icons/play.svg"; onClicked: { player.togglePlay(); wake() } }
            IconButton { size: 36 * bottomBar.k; source: player.muted || player.volume < 0.01 ? "icons/mute.svg" : "icons/volume.svg"; onClicked: player.muted = !player.muted }
            VSlider {
                width: 80 * bottomBar.k; k: bottomBar.k; anchors.verticalCenter: parent.verticalCenter
                from: 0; to: 1.0; value: player.muted ? 0 : player.volume
                onMoved: (v) => { player.muted = false; player.volume = v }
            }
            Item { width: 8; height: 1 }
            IconButton { size: 36 * bottomBar.k; source: win.fs ? "icons/exitfs.svg" : "icons/fullscreen.svg"; onClicked: win.visibility = win.fs ? Window.Windowed : Window.FullScreen }
            IconButton { size: 36 * bottomBar.k; source: "icons/record.svg"; active: player.recording; activeColor: Theme.live; tint: player.recording ? "#ffffff" : Theme.icon
                onClicked: { player.toggleRecording(); wake() } }
            IconButton { size: 36 * bottomBar.k; source: "icons/capture.svg"; onClicked: capDlg.openDialog() }
            IconButton { size: 36 * bottomBar.k; source: "icons/home.svg"; onClicked: player.closeMedia() }
            IconButton { size: 36 * bottomBar.k; source: "icons/sparkles.svg"; active: win.panelOpen; onClicked: { win.panelOpen = !win.panelOpen; wake() } }
        }
        // the title in the middle, or on the right when the middle is taken by the buttons
        Column {
            id: titleCol
            readonly property real want: Math.max(titleText.implicitWidth, infoText.implicitWidth)
            readonly property real room: bottomBar.width - leftRow.x - leftRow.width - 24
            readonly property bool centred: (bottomBar.width + Math.min(want, room)) / 2 <= bottomBar.width - 12
                                            && (bottomBar.width - Math.min(want, room)) / 2 >= leftRow.x + leftRow.width + 12
            width: Math.max(0, Math.min(want, room))
            x: centred ? (bottomBar.width - width) / 2 : bottomBar.width - width - 12
            anchors.verticalCenter: parent.verticalCenter
            // the name, and a green dot while the source is live
            Text { id: titleText; width: parent.width; font.family: Theme.font; textFormat: Text.StyledText; font.pixelSize: 13 * bottomBar.k
                text: player.title + (player.live ? " <font color=\"" + Theme.ok + "\">●</font>" : ""); color: Theme.heading
                elide: Text.ElideRight; horizontalAlignment: titleCol.centred ? Text.AlignHCenter : Text.AlignRight }
            Text { id: infoText; width: parent.width; font.family: Theme.font; text: player.mediaInfo; color: Theme.muted; font.pixelSize: 11 * bottomBar.k
                elide: Text.ElideRight; horizontalAlignment: titleCol.centred ? Text.AlignHCenter : Text.AlignRight }
        }
        MouseArea { id: titleHover; x: titleCol.x; y: titleCol.y; width: titleCol.width; height: titleCol.height; hoverEnabled: true
            onPositionChanged: wake() }
        // the whole title and signal line, when the bar cuts them off
        Rectangle {
            visible: titleHover.containsMouse && (titleText.truncated || infoText.truncated)
            width: Math.min(Math.max(titleText.implicitWidth, infoText.implicitWidth) + 16, bottomBar.width - 16); height: tipCol.implicitHeight + 12
            x: Math.max(8, Math.min(bottomBar.width - width - 8, titleCol.x + titleCol.width - width))
            y: -height - 6
            radius: 4 * Theme.round; color: Theme.surfaceDeep; border.color: Theme.border
            Column {
                id: tipCol
                x: 8; y: 6; width: parent.width - 16
                Text { width: parent.width; font.family: Theme.font; font.pixelSize: 13 * bottomBar.k; color: Theme.heading; wrapMode: Text.Wrap; text: player.title }
                Text { width: parent.width; font.family: Theme.font; font.pixelSize: 11 * bottomBar.k; color: Theme.muted; wrapMode: Text.Wrap; text: player.mediaInfo }
            }
        }
    }

    // ------------------------------------------------------------- menu (Menu.qml: six tabs)
    Menu {
        id: panel
        tr: win.t
        open: win.panelOpen
        compact: win.compactMenu
        bottomInset: bottomBar.visible ? bottomBar.height : 0
        onCloseRequested: win.panelOpen = false
        onQuitRequested: win.quitApp()
        onAwake: wake()
    }

    CaptureDialog { id: capDlg; anchors.fill: parent; z: 100; tr: win.t }

    // ------------------------------------------------------------- keyboard
    Item {
        id: keyRoot
        anchors.fill: parent
        focus: true
        Keys.onPressed: (e) => {
            if (e.key >= Qt.Key_1 && e.key <= Qt.Key_9 && !(e.modifiers & (Qt.ControlModifier | Qt.AltModifier))) {
                player.loadProfileIndex(e.key - Qt.Key_1); e.accepted = true; return
            }
            if (capDlg.visible) { if (e.key === Qt.Key_Escape) { capDlg.visible = false; e.accepted = true } return }
            switch (e.key) {
            case Qt.Key_Space: if (player.spacePause) player.togglePlay(); else return; break
            case Qt.Key_Up: player.volume = Math.min(1.5, player.volume + 0.05); break
            case Qt.Key_Down: player.volume = Math.max(0, player.volume - 0.05); break
            case Qt.Key_M: player.muted = !player.muted; break
            case Qt.Key_F: case Qt.Key_F11: win.visibility = win.fs ? Window.Windowed : Window.FullScreen; break
            case Qt.Key_Escape: if (win.panelOpen) win.panelOpen = false; else if (win.fs) win.visibility = Window.Windowed; break
            case Qt.Key_E: player.enhance = !player.enhance; break
            case Qt.Key_P: win.panelOpen = !win.panelOpen; break
            case Qt.Key_C: capDlg.openDialog(); break
            case Qt.Key_F3: player.overlay = !player.overlay; break
            case Qt.Key_F9: player.saveReplay(); break
            case Qt.Key_F10: player.toggleRecording(); break
            case Qt.Key_F12: case Qt.Key_Print: player.screenshot(); break
            case Qt.Key_Home: player.closeMedia(); break
            default: return   // (keys that do nothing leave the bar hidden)
            }
            e.accepted = true
            wake()
        }
    }
    }   // hdrRoot
    Timer { id: testMenuTimer; interval: testMenu; onTriggered: { win.panelOpen = true; if (testTab >= 0) { panel.tab = testTab; panel.testScroll(testScroll) } } }
    Component.onCompleted: {
        hideTimer.start()
        if (startDialog) capDlg.openDialog()
        if (player.signalTestResults.length > 0) { capDlg.openDialog(); capDlg.testView = true }   // VEYAMOOX_TEST_SIGNALTEST
        if (testMenu > 0) testMenuTimer.start()
    }
}
