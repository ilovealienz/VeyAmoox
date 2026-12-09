import QtQuick
import VeyAmoox 1.0
import "Strings.js" as S

// The settings panel (P / the ✨ button): a narrow panel on the right with six tabs. On small screens it fills the window.
Rectangle {
    id: menu
    function testScroll(y) { flickArea.contentY = y }   // (screenshots: VEYAMOOX_TEST_TAB)
    property var tr: function (k) { return k }
    property bool open: false
    property bool compact: false
    property real bottomInset: 0          // the bottom bar: the panel stops above it
    readonly property real k: compact ? 1.25 : 1.33   // everything inside is laid out at 1x and scaled by this
    signal closeRequested()
    signal quitRequested()
    signal awake()


    property int tab: 0
    Component.onCompleted: { for (const a of Qt.application.arguments) if (a.startsWith("--tab=")) tab = parseInt(a.substring(6)) }
    readonly property var tabs: [
        { key: "tabPicture", icon: "icons/picture.svg" },
        { key: "tabFrameGen", icon: "icons/sparkles.svg" },
        { key: "tabDisplay", icon: "icons/display.svg" },
        { key: "tabSound", icon: "icons/volume.svg" },
        { key: "tabRecord", icon: "icons/record.svg" },
        { key: "Debug", icon: "icons/bug.svg" }
    ]
    readonly property var scales: [1.0, 1.5, 2.0, 3.0]

    width: compact ? (parent ? parent.width : 800) : 390 * k
    height: (parent ? parent.height : 600) - bottomInset - (compact ? 0 : 16)
    x: compact ? 0 : (parent ? parent.width - width - 8 : 0)
    y: compact ? 0 : 8
    radius: compact ? 0 : 6 * Theme.round
    opacity: open ? 1 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: 120 } }
    // HDR output: fully opaque (bright HDR video behind a see-through panel greys it out)
    color: Qt.rgba(Theme.panel.r, Theme.panel.g, Theme.panel.b, player.hdrOutputActive || Theme.opaque ? 1 : 0.88)
    border.color: Theme.border
    // (right clicks and the wheel stop here, so they do not pause the video or change the volume behind the panel)
    MouseArea { objectName: "padSkip"; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.AllButtons
        onPositionChanged: menu.awake(); onWheel: (w) => w.accepted = true }

    // ---------------------------------------------------------------- building blocks
    readonly property int fs: 13   // body text
    // a theme in Display: its background, accent dot and name
    component ThemeSwatch: Rectangle {
        id: sw
        required property string modelData
        readonly property var pal: Theme.palettes[modelData]
        readonly property bool sel: Theme.name === modelData
        height: 26; radius: 4 * Theme.round
        color: pal.bg
        border.width: sel ? 2 : 1; border.color: sel ? Theme.accent : (swMa.containsMouse ? Theme.muted : Theme.border)
        Row {
            anchors { left: parent.left; leftMargin: 7; right: parent.right; rightMargin: 5; verticalCenter: parent.verticalCenter }
            spacing: 5
            Rectangle { width: 8; height: 8; radius: 4; color: sw.pal.accent; anchors.verticalCenter: parent.verticalCenter }
            Text { width: parent.width - 13; text: sw.modelData; elide: Text.ElideRight; font.family: Theme.font; font.pixelSize: 11
                color: sw.pal.fg; anchors.verticalCenter: parent.verticalCenter }
        }
        MouseArea { id: swMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: player.theme = sw.modelData }
    }
    component Head: Text { font.family: Theme.font; color: Theme.muted; font.pixelSize: 11; font.weight: Font.DemiBold
        font.capitalization: Font.AllUppercase; font.letterSpacing: 0.8; topPadding: 6; width: parent ? parent.width : 100 }
    component Label_: Text { font.family: Theme.font; color: Theme.label; font.pixelSize: menu.fs; width: parent ? parent.width : 100; elide: Text.ElideRight }
    // a status or warning line (plain explanations are left out)
    component Note: Text { font.family: Theme.font; color: Theme.warn; font.pixelSize: 12; width: parent ? parent.width : 100; wrapMode: Text.Wrap
        visible: text !== "" }
    component Sep: Rectangle { width: parent ? parent.width : 100; height: 1; color: Theme.line }
    component SwitchRow: Item {
        id: sr
        property string text
        property bool checked: false
        property bool active: true
        property string key            // its keyboard shortcut, shown beside the switch
        signal toggled(bool v)
        width: parent ? parent.width : 100; height: 24
        opacity: active ? 1 : 0.45
        Text { font.family: Theme.font; text: sr.text; color: Theme.label; font.pixelSize: menu.fs; width: parent.width - 44 - (sr.key !== "" ? 40 : 0)
            elide: Text.ElideRight; anchors.verticalCenter: parent.verticalCenter }
        KeyChip { visible: sr.key !== ""; text: sr.key; anchors { right: parent.right; rightMargin: 42; verticalCenter: parent.verticalCenter } }
        ToggleSwitch { anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter; checked: sr.checked; onToggled: (v) => { if (sr.active) sr.toggled(v) } }
    }
    component KeyChip: Rectangle {
        property alias text: kcText.text
        width: Math.max(22, kcText.implicitWidth + 10); height: 18; radius: 3 * Theme.round
        color: "transparent"; border.color: Theme.border
        Text { id: kcText; anchors.centerIn: parent; font.family: Theme.font; font.pixelSize: 11; color: Theme.muted }
    }
    component Btn: Rectangle {
        id: b
        property string text
        property bool primary: false
        property bool danger: false
        signal clicked()
        width: bText.implicitWidth + 18; height: 24; radius: 4 * Theme.round
        color: danger ? (bMa.containsMouse ? "#f07b66" : Theme.live)
             : primary ? (bMa.containsMouse ? Theme.accentHover : Theme.accent)
             : (bMa.containsMouse ? Theme.surfaceHover : Theme.surface)
        Text { id: bText; font.family: Theme.font; anchors.centerIn: parent; text: b.text; font.pixelSize: 12
            color: b.primary || b.danger ? Theme.accentInk : Theme.text }
        MouseArea { id: bMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: b.clicked() }
    }
    component Param: Item {
        id: p
        property string label
        property real from; property real to; property real value; property real neutral: NaN
        property int decimals: 2
        property string suffix
        signal moved(real v)
        width: parent ? parent.width : 100; height: 22
        Text { id: pl; font.family: Theme.font; text: p.label; color: Theme.label; font.pixelSize: menu.fs; width: 96; elide: Text.ElideRight
            anchors.verticalCenter: parent.verticalCenter }
        VSlider { anchors { left: pl.right; right: pv.left; rightMargin: 6; verticalCenter: parent.verticalCenter }
            k: 0.8; from: p.from; to: p.to; value: p.value; neutral: p.neutral; onMoved: (v) => p.moved(v) }
        Text { id: pv; font.family: Theme.font; text: p.value.toFixed(p.decimals) + p.suffix; color: Theme.muted; font.pixelSize: 12; width: 44
            horizontalAlignment: Text.AlignRight; anchors { right: parent.right; verticalCenter: parent.verticalCenter } }
    }
    // a list to pick one from (sound output, microphone)
    component PickList: Column {
        id: pk
        property var items: []      // [{name, desc}]
        property string current
        signal picked(string name)
        width: parent ? parent.width : 100; spacing: 2
        Repeater {
            model: pk.items
            delegate: Rectangle {
                required property var modelData
                readonly property bool sel: pk.current === modelData.name
                width: pk.width; height: 24; radius: 4 * Theme.round
                color: sel ? Theme.accentSoft : (plMa.containsMouse ? Theme.surfaceHover : "transparent")
                Text { font.family: Theme.font; anchors { left: parent.left; right: parent.right; leftMargin: 8; rightMargin: 8; verticalCenter: parent.verticalCenter }
                    text: modelData.desc; elide: Text.ElideRight; font.pixelSize: 12; color: parent.sel ? Theme.heading : Theme.text }
                MouseArea { id: plMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: pk.picked(modelData.name) }
            }
        }
    }
    // frame generation modes
    component Radio: Rectangle {
        id: rd
        property int mode
        property string text
        property bool usable: true
        readonly property bool sel: player.frameGenMode === mode
        width: parent ? parent.width : 100; height: 24; radius: 4 * Theme.round
        opacity: usable ? 1 : 0.45
        color: sel ? Theme.accentSoft : (rdMa.containsMouse && usable ? Theme.surfaceHover : "transparent")
        Rectangle { x: 8; anchors.verticalCenter: parent.verticalCenter; width: 10; height: 10; radius: 5
            color: "transparent"; border.color: rd.sel ? Theme.accent : Theme.dim; border.width: 2
            Rectangle { anchors.centerIn: parent; width: 4; height: 4; radius: 2; color: Theme.accent; visible: rd.sel } }
        Text { x: 26; anchors.verticalCenter: parent.verticalCenter; font.family: Theme.font; text: rd.text; font.pixelSize: menu.fs
            color: rd.sel ? Theme.heading : Theme.text }
        MouseArea { id: rdMa; anchors.fill: parent; hoverEnabled: true; enabled: rd.usable; cursorShape: Qt.PointingHandCursor
            onClicked: player.frameGenMode = rd.mode }
    }

    Item {
    id: body
    width: menu.width / menu.k; height: menu.height / menu.k
    scale: menu.k; transformOrigin: Item.TopLeft

    // ---------------------------------------------------------------- header: tabs, quit, close
    Row {
        id: tabBar
        x: 6; y: 6
        spacing: 2
        Repeater {
            model: menu.tabs
            delegate: Rectangle {
                required property var modelData
                required property int index
                readonly property bool sel: menu.tab === index
                width: 34; height: 30; radius: 4 * Theme.round
                color: sel ? Theme.accentSoft : (tMa.containsMouse ? Theme.surfaceHover : "transparent")
                Image { anchors.centerIn: parent; source: player.tintedIcon(modelData.icon, Theme.icon); width: 16; height: 16; sourceSize: Qt.size(32, 32); opacity: sel ? 1 : 0.6 }
                Rectangle { visible: sel; anchors.bottom: parent.bottom; anchors.horizontalCenter: parent.horizontalCenter; width: 16; height: 2; color: Theme.accent }
                MouseArea { id: tMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: { menu.tab = index; flickArea.contentY = 0 } }
            }
        }
    }
    Text { anchors { left: tabBar.right; leftMargin: 10; verticalCenter: tabBar.verticalCenter } font.family: Theme.font; font.pixelSize: menu.fs
        font.weight: Font.DemiBold; color: Theme.heading; text: tr(menu.tabs[menu.tab].key) }
    Row {
        anchors { right: parent.right; rightMargin: 4; verticalCenter: tabBar.verticalCenter }
        Repeater {
            model: [{ icon: "icons/power.svg", act: 0 }, { icon: "icons/close.svg", act: 1 }]
            delegate: Rectangle {
                required property var modelData
                width: 30; height: 30; radius: 4 * Theme.round
                color: hMa.containsMouse ? Theme.surfaceHover : "transparent"
                Image { anchors.centerIn: parent; source: player.tintedIcon(modelData.icon, Theme.icon); width: 16; height: 16; sourceSize: Qt.size(32, 32); opacity: 0.85 }
                MouseArea { id: hMa; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: modelData.act === 0 ? menu.quitRequested() : menu.closeRequested() }
            }
        }
    }
    Rectangle { anchors.top: tabBar.bottom; anchors.topMargin: 6; width: parent.width; height: 1; color: Theme.line }

    // ---------------------------------------------------------------- content (one tab at a time, scrolls)
    Flickable {
        id: flickArea
        anchors { top: tabBar.bottom; topMargin: 7; left: parent.left; right: parent.right; bottom: parent.bottom }
        clip: true
        contentWidth: width
        contentHeight: pages.height + 16
        boundsBehavior: Flickable.StopAtBounds
        Item {
            id: pages
            width: Math.min(flickArea.width - 24, 420)
            x: (flickArea.width - width) / 2; y: 6
            height: children[menu.tab] ? children[menu.tab].height : 0

            // ======================================== Picture
            Column {
                visible: menu.tab === 0
                width: parent.width; spacing: 6
                SwitchRow { text: tr("enhance"); checked: player.enhance; onToggled: (v) => player.enhance = v }
                Column {
                    width: parent.width; spacing: 6; opacity: player.enhance ? 1 : 0.45; enabled: player.enhance
                    Head { text: tr("upscale") }
                    Segmented { width: parent.width; model: [tr("native"), "1.5×", "2×", "3×"]
                        current: { var i = menu.scales.indexOf(Math.round(player.scale * 10) / 10); return i < 0 ? 0 : i }
                        onPicked: (i) => player.scale = menu.scales[i] }
                    Segmented { width: parent.width
                        readonly property var values: [3, 0, 1, 4]   // NIS | SGSR | FSR 3.1 | FSR 4 (the saved settings)
                        model: ["NIS", "SGSR", "FSR 3.1", "FSR 4"]
                        current: Math.max(0, values.indexOf(player.upscaler)); onPicked: (i) => player.upscaler = values[i] }
                    // FSR 4 is a download: say when it is missing, being fetched, or cannot run here; and any upscaler error
                    Note {
                        readonly property bool fsr4Waiting: player.upscaler === 4 && player.fsr4State !== 3
                        color: player.upscaler === 4 && player.fsr4State === 3 && player.upscalerError === "" ? Theme.ok
                             : player.fsr4State === 2 && fsr4Waiting ? Theme.label : Theme.warn
                        text: player.upscalerError !== "" && !fsr4Waiting ? tr("fsrFallback").replace("FSR 3.1", player.upscaler === 4 ? "FSR 4" : "FSR 3.1") + player.upscalerError
                              : player.upscaler === 4 && player.fsr4State === 3 ? tr("fsr4Ready") + (player.fsr4Path !== "" ? " (" + player.fsr4Path + ")" : "")
                              : !fsr4Waiting ? ""
                              : player.fsr4State === 0 ? tr("fsr4NoGpu") : player.fsr4State === 2 ? player.fsr4Text
                              : player.fsr4State === 4 ? tr("fsr4NotYet")
                              : tr("fsr4Missing") + (player.fsr4Text !== "" ? "\n" + player.fsr4Text : "")
                    }
                    Btn { visible: player.upscaler === 4 && player.fsr4State === 1; text: tr("fsr4Get"); primary: true; onClicked: player.installFsr4() }
                    // when the choice above does nothing or something else than upscaling (EnhanceChain::process)
                    Note {
                        readonly property bool native_: player.scale <= 1.001
                        readonly property string name: ({ 0: "SGSR", 1: "FSR 3.1", 3: "NIS", 4: "FSR 4" })[player.upscaler] || ""
                        color: Theme.label
                        text: player.retroTv || player.pixelPerfect ? tr("upOffRetro")
                            : native_ && (player.upscaler === 0 || player.upscaler === 3) ? tr("upNeedsScale").replace("%1", name)
                            : native_ && (player.upscaler === 1 || (player.upscaler === 4 && player.fsr4State === 3)) ? tr("upNativeAa").replace("%1", name)
                            : ""
                    }

                    Head { text: tr("denoise") }
                    Segmented { width: parent.width; model: tr("denoiseModes"); current: player.denoise; onPicked: (i) => player.denoise = i }
                    Segmented { visible: player.denoise > 0; width: parent.width; model: tr("denoiseLevels")
                        current: player.denoiseStrength; onPicked: (i) => player.denoiseStrength = i }

                    Head { text: tr("tabPicture") }
                    SwitchRow { text: tr("deflicker"); checked: player.deflicker; onToggled: (v) => player.deflicker = v }
                    SwitchRow { text: tr("aa"); checked: player.fxaa; onToggled: (v) => player.fxaa = v }
                    Segmented { visible: player.fxaa; width: parent.width; model: ["FXAA", "SMAA"]
                        current: player.smaa ? 1 : 0; onPicked: (i) => player.smaa = i === 1 }
                    Param { label: tr("sharpen"); from: 0; to: 1; value: player.sharpen; onMoved: (v) => player.sharpen = v }
                    Param { label: tr("exposure"); from: -2; to: 2; value: player.exposure; neutral: 0; onMoved: (v) => player.exposure = v }
                    Param { label: tr("contrast"); from: 0.6; to: 1.4; value: player.contrast; neutral: 1; onMoved: (v) => player.contrast = v }
                    Param { label: tr("saturation"); from: 0; to: 2; value: player.saturation; neutral: 1; onMoved: (v) => player.saturation = v }
                    Param { label: tr("texture"); from: -1; to: 1; value: player.texture; neutral: 0; onMoved: (v) => player.texture = Math.abs(v) < 0.03 ? 0 : v }
                    Param { label: tr("clarity"); from: -1; to: 1; value: player.clarity; neutral: 0; onMoved: (v) => player.clarity = Math.abs(v) < 0.03 ? 0 : v }
                    Param { label: tr("dehaze"); from: -1; to: 1; value: player.dehaze; neutral: 0; onMoved: (v) => player.dehaze = Math.abs(v) < 0.03 ? 0 : v }
                    Btn { text: tr("reset"); onClicked: player.resetEnhance() }
                }

                Head { text: tr("profiles") }
                Flow {
                    width: parent.width; spacing: 4
                    visible: player.profiles.length > 0
                    Repeater {
                        model: player.profiles
                        delegate: Rectangle {
                            required property string modelData
                            required property int index
                            readonly property bool active: player.activeProfile === modelData
                            readonly property string bound: player.profileSignal(modelData)
                            height: 24; radius: 4 * Theme.round; width: chipRow.implicitWidth + 14
                            color: active ? Theme.accent : (chipMa.containsMouse ? Theme.surfaceHover : Theme.surface)
                            Row {
                                id: chipRow; anchors.centerIn: parent; spacing: 6
                                Text { font.family: Theme.font; text: (index < 9 ? (index + 1) + "  " : "") + modelData + (bound !== "" ? "  ⚡" : "")
                                    color: active ? Theme.accentInk : Theme.text; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
                                Text { font.family: Theme.font; text: "×"; color: active ? Theme.accentInk : Theme.muted; font.pixelSize: 14; anchors.verticalCenter: parent.verticalCenter
                                    MouseArea { anchors.fill: parent; anchors.margins: -4; cursorShape: Qt.PointingHandCursor; onClicked: player.deleteProfile(modelData) } }
                            }
                            MouseArea { id: chipMa; anchors.fill: parent; anchors.rightMargin: 16; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: player.loadProfile(modelData) }
                        }
                    }
                }
                Row {
                    width: parent.width; spacing: 4
                    Rectangle {
                        width: parent.width - saveBtn.width - 4; height: 24; radius: 4 * Theme.round; color: Theme.surfaceDeep
                        border.color: nameIn.activeFocus ? Theme.accent : Theme.border
                        TextInput {
                            id: nameIn; anchors { fill: parent; leftMargin: 8; rightMargin: 8 }
                            verticalAlignment: TextInput.AlignVCenter; color: Theme.text; font.family: Theme.font; font.pixelSize: 12
                            maximumLength: 24; clip: true; selectByMouse: true
                            Text { font.family: Theme.font; anchors.verticalCenter: parent.verticalCenter; visible: !parent.text && !parent.activeFocus
                                text: tr("profileName"); color: Theme.dim; font.pixelSize: 12 }
                            onAccepted: saveBtn.save()
                        }
                    }
                    Btn {
                        id: saveBtn
                        function save() { if (nameIn.text.trim() !== "") { player.saveProfile(nameIn.text, bindSig.checked); nameIn.text = "" } }
                        text: tr("saveProfile"); primary: nameIn.text.trim() !== ""; onClicked: save()
                    }
                }
                SwitchRow { id: bindSig; visible: player.signalKey !== ""; text: tr("bindSignal").replace("%1", player.signalKey)
                    onToggled: (v) => checked = v }
            }

            // ======================================== Frame generation
            Column {
                visible: menu.tab === 1
                width: parent.width; spacing: 4
                readonly property string ls: player.lsfgState
                readonly property bool lsUsable: ls === "active" || ls === "ready"
                Radio { mode: 0; text: tr("fgOff") }
                Radio { mode: 7; text: "VeyAmoox " + tr("vxFg") }
                Radio { mode: 2; usable: parent.lsUsable; text: "Lossless Scaling 2×" }
                Radio { mode: 3; usable: parent.lsUsable; text: "Lossless Scaling 3×" }
                Item { width: 1; height: 4 }
                SwitchRow { visible: player.frameGenMode === 0; text: "VRR"; checked: player.vrr; onToggled: (v) => player.vrr = v }
                Column {
                    visible: player.frameGenMode === 7
                    width: parent.width; spacing: 6
                    Head { text: tr("fgMult") }
                    Segmented { width: parent.width; model: ["2×", "3×", "4×"]; current: player.fgMult - 2; onPicked: (i) => player.fgMult = i + 2 }
                    Head { text: tr("fgNeural") }
                    Segmented { width: parent.width; model: ["VeyAmoox", "+ MihawkGen", "MihawkGen"]; current: player.fgNeural; onPicked: (i) => player.fgNeural = i }
                    SwitchRow { text: tr("hudLock"); checked: player.hudLock; onToggled: (v) => player.hudLock = v }
                }
                SwitchRow { visible: parent.lsUsable && (player.frameGenMode === 2 || player.frameGenMode === 3)
                    text: tr("lsPerf"); checked: player.lsfgPerformance; onToggled: (v) => player.lsfgPerformance = v }
                SwitchRow { visible: player.frameGenMode !== 0; text: tr("pacingRepair"); checked: player.pacingRepair; onToggled: (v) => player.pacingRepair = v }
                Note { text: player.vrrRestartNeeded ? tr("vrrRestart") : "" }
                Note { text: player.lsfgVrrWarning ? tr("lsVrrWarn").replace("%1", player.vrrScreens) : "" }
                Note { text: player.fgOverRefresh }
                Note { color: Theme.ok; text: player.fgPaused && player.frameGenMode === 7 ? tr("fgPaused") : "" }
                // Lossless Scaling: whether it was found, what lsfg-vk says, and a restart (it is only picked up at start)
                Rectangle {
                    width: parent.width; height: lsCol.implicitHeight + 12; radius: 4 * Theme.round
                    color: Theme.surfaceDeep; border.color: parent.lsUsable ? Theme.border : Theme.accentLine
                    Column {
                        id: lsCol
                        readonly property string ls: parent.parent.ls
                        x: 8; y: 6; width: parent.width - 16; spacing: 6
                        Head { text: "Lossless Scaling"; topPadding: 0 }
                        Note {
                            color: lsCol.ls === "active" ? Theme.ok : lsCol.ls === "ready" && !player.restartNeeded ? Theme.label : Theme.warn
                            text: lsCol.ls === "active" ? tr("lsActive").replace("%1", player.lsfgFolder)
                                : lsCol.ls === "ready" ? (player.restartNeeded ? tr("lsRestart") : tr("lsReady").replace("%1", player.lsfgFolder))
                                : lsCol.ls === "noInstall" ? tr("lsNoInstall") : lsCol.ls === "noDll" ? tr("lsNoDll") : lsCol.ls === "noLayer" ? tr("lsNoLayer")
                                : lsCol.ls === "oldLayer" ? tr("lsOldLayer") : lsCol.ls === "noVulkanUi" ? tr("lsNoVulkan") : lsCol.ls === "crashed" ? tr("lsCrashed") : ""
                        }
                        Note { color: player.lsfgInstall === "error" ? Theme.warn : Theme.label; text: player.lsfgInstallText }
                        Note { wrapMode: Text.WrapAnywhere; text: player.lsfgLog
                            color: player.lsfgLog.indexOf("[ERROR]") >= 0 || player.lsfgLog.indexOf("[WARNING]") >= 0 ? Theme.warn : Theme.muted }
                        Flow {
                            width: parent.width; spacing: 4
                            Btn { text: tr("restartNow"); primary: player.restartNeeded || player.lsfgInstall === "done" || player.vrrRestartNeeded; onClicked: player.restartApp() }
                            Btn { visible: lsCol.ls !== "active" && lsCol.ls !== "crashed"; text: tr("checkAgain"); onClicked: player.refreshLsfg() }
                            Btn { visible: (lsCol.ls === "oldLayer" || lsCol.ls === "noLayer") && player.lsfgInstall !== "busy" && player.lsfgInstall !== "done"
                                  text: tr("installLsfg2"); onClicked: player.installLsfg() }
                            Btn { visible: lsCol.ls === "crashed"; text: tr("tryAgain"); onClicked: player.retryLsfg() }
                            Btn { visible: lsCol.ls === "noInstall" || lsCol.ls === "noDll"; text: tr("chooseFolder"); onClicked: player.chooseLsfgFolder() }
                        }
                    }
                }
            }

            // ======================================== Display
            Column {
                visible: menu.tab === 2
                width: parent.width; spacing: 6
                Head { text: "Latency"; topPadding: 0 }
                SwitchRow { text: player.lowLatencyMethod !== "" ? player.lowLatencyMethod : tr("lowLatencyNone")
                    active: player.lowLatencyMethod !== ""; checked: player.lowLatency; onToggled: (v) => player.lowLatency = v }
                Head { text: "HDR" }
                Label_ { text: tr("hdr"); color: Theme.muted; font.pixelSize: 12 }
                Segmented { width: parent.width; model: ["600", "1000", "2000", "4000"]
                    readonly property var peaks: [600, 1000, 2000, 4000]
                    current: Math.max(0, peaks.indexOf(player.hdrPeak)); onPicked: (i) => player.hdrPeak = peaks[i] }
                SwitchRow { text: tr("hdrOut"); checked: player.hdrOutput; onToggled: (v) => player.hdrOutput = v }
                Segmented { visible: player.hdrOutput; width: parent.width; model: ["HDR10", "scRGB"]; current: player.hdrMode; onPicked: (i) => player.hdrMode = i }
                Segmented { visible: player.hdrOutput; width: parent.width; model: ["Auto", "400", "600", "1000", "1500"]
                    readonly property var peaks: [0, 400, 600, 1000, 1500]
                    current: Math.max(0, peaks.indexOf(player.displayPeak)); onPicked: (i) => player.displayPeak = peaks[i] }
                Note { visible: player.hdrOutput && text !== ""; color: player.hdrOutputActive && !player.hdrOutputRestart ? Theme.ok : Theme.warn
                    text: player.hdrOutputRestart ? tr("hdrOutRestart") : player.hdrOutputActive ? "" : player.hdrOutputNoVulkan ? tr("hdrOutSw")
                          : player.hdrOutputXwayland ? tr("hdrOutX11") : tr("hdrOutNo") }
                Btn { visible: player.hdrOutputRestart; text: tr("restartNow"); primary: true; onClicked: player.restartApp() }
                Head { text: "Scaling" }
                SwitchRow { text: "Retro TV"; checked: player.retroTv; onToggled: (v) => player.retroTv = v }
                Segmented { visible: player.retroTv; width: parent.width; model: ["Geom", "Lottes", "Easy", "zfast", "LCD"]
                    current: player.retroLook; onPicked: (i) => player.retroLook = i }
                Segmented { visible: player.retroTv; width: parent.width
                    readonly property var values: [240, 480, 0]
                    model: ["240", "480", tr("native")]
                    current: Math.max(0, values.indexOf(player.retroLines)); onPicked: (i) => player.retroLines = values[i] }
                SwitchRow { text: tr("pixelPerfect"); checked: player.pixelPerfect; onToggled: (v) => player.pixelPerfect = v }
                Segmented { visible: player.pixelPerfect; width: parent.width; model: tr("pixelGridModes"); current: player.pixelGrid; onPicked: (i) => player.pixelGrid = i }
                Head { text: "Controls" }
                SwitchRow { text: "Space pauses"; key: "Space"; checked: player.spacePause; onToggled: (v) => player.spacePause = v }
                SwitchRow { text: "Right click pauses"; checked: player.rightPause; onToggled: (v) => player.rightPause = v }
                SwitchRow { text: "Dim the picture when paused"; checked: player.pauseDim; onToggled: (v) => player.pauseDim = v }
                SwitchRow { text: "Pause sign"; checked: player.pauseSign; onToggled: (v) => player.pauseSign = v }
                Label_ { text: "Moving the mouse shows the bar"; font.pixelSize: 12; color: Theme.muted }
                Segmented { width: parent.width; model: ["Never", "Big move", "Any move"]; current: player.mouseWake; onPicked: (i) => player.mouseWake = i }
                Head { text: "Theme" }
                Flow {
                    id: themeFlow
                    width: parent.width; spacing: 6
                    Repeater { model: Theme.builtinNames; delegate: ThemeSwatch { width: (themeFlow.width - 12) / 3 } }
                }
                Head { text: "Your themes"; visible: ownThemes.count > 0 }
                Flow {
                    width: parent.width; spacing: 6; visible: ownThemes.count > 0
                    Repeater { id: ownThemes; model: Theme.names.slice(Theme.builtinNames.length); delegate: ThemeSwatch { width: (themeFlow.width - 12) / 3 } }
                }
                SwitchRow { text: "See-through menus"; checked: !player.opaqueUi; onToggled: (v) => player.opaqueUi = !v }
            }

            // ======================================== Sound
            Column {
                id: soundPage
                visible: menu.tab === 3
                width: parent.width; spacing: 6
                property var sinks: []
                function refresh() { sinks = player.audioSinks() }
                Component.onCompleted: refresh()
                Connections { target: menu; function onOpenChanged() { if (menu.open) soundPage.refresh() } }
                Head { text: tr("audioOut") }
                PickList { items: [{ name: "", desc: tr("audioOutDefault") }].concat(soundPage.sinks.slice(0, 8))
                    current: player.audioOutput; onPicked: (n) => player.audioOutput = n }
                Rectangle {   // the source's sound: 24 bands
                    width: parent.width; height: 24; radius: 3 * Theme.round; color: Theme.surfaceDeep
                    Row {
                        id: specRow
                        anchors { fill: parent; margins: 3 }
                        spacing: 1
                        readonly property int n: 24
                        Repeater {
                            model: specRow.n
                            delegate: Item {
                                required property int index
                                width: (specRow.width - (specRow.n - 1) * specRow.spacing) / specRow.n; height: specRow.height
                                readonly property real level: player.audioBands.length > index ? player.audioBands[index] : 0
                                Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: Math.max(1, parent.height * parent.level)
                                    color: Theme.accent; opacity: player.muted ? 0.45 : 1 }
                            }
                        }
                    }
                }
                Param { label: "Audio delay"; from: -300; to: 300; decimals: 0; neutral: 0; value: player.audioDelay; suffix: " ms"
                    onMoved: (v) => player.audioDelay = Math.round(v / 10) * 10 }
                Row {
                    visible: player.live; spacing: 4
                    Btn { text: player.avSyncState === 1 ? tr("avSyncBusy") : tr("avSyncMeasure"); onClicked: if (player.avSyncState !== 1) player.avSyncMeasure() }
                    Btn { visible: player.avSyncState === 2; primary: true; text: tr("avSyncApply").arg(player.avSyncSuggest); onClicked: player.avSyncApply() }
                }
                Note { visible: player.live && text !== ""; color: player.avSyncState === 2 ? Theme.label : Theme.warn
                    text: player.avSyncState === 2 ? tr("avSyncResult").arg(player.avSyncOffset > 0 ? "+" + player.avSyncOffset : player.avSyncOffset)
                        : player.avSyncState === 3 ? tr("avSyncNone") : "" }
                SwitchRow { text: tr("normalize"); checked: player.normalize; onToggled: (v) => player.normalize = v }
            }

            // ======================================== Record
            Column {
                id: recPage
                visible: menu.tab === 4
                width: parent.width; spacing: 6
                readonly property var lengths: [30, 60, 120]
                readonly property var heights: [720, 1080, 1440, 0]
                property var sources: []
                Component.onCompleted: sources = player.audioSources()
                Connections { target: menu; function onOpenChanged() { if (menu.open) recPage.sources = player.audioSources() } }
                Flow {
                    width: parent.width; spacing: 4
                    Btn { text: player.recording ? tr("recStop") : tr("recStart"); danger: player.recording; primary: !player.recording; onClicked: player.toggleRecording() }
                    Btn { visible: player.replay; text: tr("recSave"); onClicked: player.saveReplay() }
                    Btn { text: tr("recShot"); onClicked: player.screenshot() }
                    Btn { text: tr("recFolder"); onClicked: player.openRecordingsFolder() }
                }
                Label_ { visible: player.recInfo !== ""; text: player.recInfo; color: player.recording ? Theme.live : Theme.muted; font.pixelSize: 12 }
                Head { text: tr("recRes") }
                Segmented { width: parent.width; model: ["720p", "1080p", "1440p", tr("native")]
                    current: Math.max(0, recPage.heights.indexOf(player.recHeight)); onPicked: (i) => player.recHeight = recPage.heights[i] }
                Head { text: "Format" }
                Segmented { width: parent.width; readonly property var values: [1, 0, 2]   // the saved setting: 0 H.265, 1 H.264, 2 AV1
                    model: ["H.264", "H.265", "AV1"]; current: Math.max(0, values.indexOf(player.recCodec)); onPicked: (i) => player.recCodec = values[i] }
                Segmented { width: parent.width; model: ["MP4", "MKV"]; current: player.recMkv ? 1 : 0; onPicked: (i) => player.recMkv = i === 1 }
                Head { text: "Quality" }
                Segmented { width: parent.width; model: ["Low", "Medium", "High"]; current: player.recQuality; onPicked: (i) => player.recQuality = i }
                Head { text: "Save to" }
                Repeater {
                    model: [{ label: "Recordings", path: player.recFolderPath, pics: false }, { label: "Screenshots", path: player.shotFolderPath, pics: true }]
                    delegate: Item {
                        required property var modelData
                        width: recPage.width; height: 24
                        Text { id: flLabel; font.family: Theme.font; text: modelData.label; color: Theme.label; font.pixelSize: menu.fs; width: 84
                            anchors.verticalCenter: parent.verticalCenter }
                        Text { anchors { left: flLabel.right; right: flBtn.left; rightMargin: 6; verticalCenter: parent.verticalCenter }
                            font.family: Theme.font; text: modelData.path; color: Theme.muted; font.pixelSize: 12; elide: Text.ElideLeft }
                        Btn { id: flBtn; anchors { right: parent.right; verticalCenter: parent.verticalCenter } text: "Change…"
                            onClicked: player.chooseRecFolder(modelData.pics) }
                    }
                }
                Sep {}
                SwitchRow { text: tr("recWithFg"); checked: player.recWithFg; onToggled: (v) => player.recWithFg = v }
                SwitchRow { text: tr("recDirect"); checked: player.recDirect; onToggled: (v) => player.recDirect = v }
                Sep {}
                SwitchRow { text: "Instant replay"; checked: player.replay; onToggled: (v) => player.replay = v }
                Segmented { visible: player.replay; width: parent.width; model: ["30 s", "60 s", "120 s"]
                    current: Math.max(0, recPage.lengths.indexOf(player.replaySeconds)); onPicked: (i) => player.replaySeconds = recPage.lengths[i] }
                Sep {}
                SwitchRow { text: tr("micTitle"); checked: player.micOn; onToggled: (v) => player.micOn = v }
                Column {
                    visible: player.micOn
                    width: parent.width; spacing: 6
                    SwitchRow { text: tr("micDenoise"); checked: player.micDenoise; onToggled: (v) => player.micDenoise = v }
                    Param { label: tr("micVolume"); from: 0; to: 2; value: player.micGain; neutral: 1; onMoved: (v) => player.micGain = v }
                    Rectangle {   // the level now
                        width: parent.width; height: 4; radius: 2; color: Theme.surfaceDeep
                        Rectangle { height: parent.height; radius: 2; width: parent.width * Math.min(1, player.micLevel)
                            color: player.micLevel > 0.95 ? Theme.live : Theme.ok }
                    }
                    Note { text: player.micStatus !== "on" && player.micStatus !== "waiting" ? tr("micStateError") + " " + player.micStatus : "" }
                    PickList { items: [{ name: "", desc: tr("micDefault") }].concat(recPage.sources.slice(0, 8))
                        current: player.micDevice; onPicked: (n) => player.micDevice = n }
                }
                Sep {}
                SwitchRow { text: tr("obs"); checked: player.obsEnabled; onToggled: (v) => player.obsEnabled = v }
                Column {
                    visible: player.obsEnabled
                    width: parent.width; spacing: 6
                    Label_ { text: player.obsError !== "" ? player.obsError : player.obsViewers > 0 ? tr("obsLive").replace("%1", player.obsViewers) : player.obsUrl
                        color: player.obsError !== "" ? Theme.warn : player.obsViewers > 0 ? Theme.ok : Theme.muted; font.pixelSize: 12 }
                    Segmented { width: parent.width; model: ["720p", "1080p", "1440p", tr("native")]
                        current: Math.max(0, recPage.heights.indexOf(player.obsHeight)); onPicked: (i) => player.obsHeight = recPage.heights[i] }
                    Row { spacing: 4
                        Btn { text: tr("obsCopy"); onClicked: player.copyObsUrl() }
                        Btn { text: tr("obsSave"); onClicked: player.saveObsFile() } }
                }
            }

            // ======================================== Debug
            Column {
                id: dbgPage
                visible: menu.tab === 5
                width: parent.width; spacing: 6
                property var checks: []
                property var switches: []
                Component.onCompleted: switches = player.debugSwitches()
                Label_ { text: player.buildInfo; color: Theme.muted; font.pixelSize: 12 }
                Label_ { visible: player.hasMedia; text: player.gpuName !== "" ? player.gpuName : tr("cpuOnly"); color: Theme.muted; font.pixelSize: 12 }
                Label_ { visible: player.hasMedia && player.perf !== ""; text: player.perf; wrapMode: Text.Wrap; elide: Text.ElideNone }
                SwitchRow { text: "Frame-time overlay"; key: "F3"; checked: player.overlay; onToggled: (v) => player.overlay = v }

                Head { text: "Check my setup" }
                Row { spacing: 4
                    Btn { text: "Check now"; primary: true; onClicked: dbgPage.checks = player.setupCheck() }
                    Btn { text: "Copy performance report"; onClicked: { player.copyPerfReport() } } }
                Repeater {
                    model: dbgPage.checks
                    delegate: Rectangle {
                        required property var modelData
                        width: dbgPage.width; height: ckCol.implicitHeight + 10; radius: 4 * Theme.round; color: Theme.surfaceDeep
                        border.color: modelData.kind === "warn" ? Theme.accentLine : Theme.border
                        Column {
                            id: ckCol
                            x: 8; y: 5; width: parent.width - 16; spacing: 3
                            Text { width: parent.width; font.family: Theme.font; font.pixelSize: menu.fs; wrapMode: Text.Wrap; text: modelData.title
                                color: modelData.kind === "warn" ? Theme.warn : modelData.kind === "ok" ? Theme.ok : Theme.heading }
                            Text { width: parent.width; font.family: Theme.font; font.pixelSize: 12; wrapMode: Text.Wrap; color: Theme.muted; text: modelData.detail }
                            Btn { visible: modelData.fix !== ""; text: modelData.fix
                                onClicked: { player.applySetupFix(modelData.id); dbgPage.checks = player.setupCheck() } }
                        }
                    }
                }

                Head { text: "At the next start" }
                Repeater {
                    model: dbgPage.switches
                    delegate: SwitchRow {
                        required property var modelData
                        text: modelData.title; checked: modelData.on
                        onToggled: (v) => { player.setDebugSwitch(modelData.env, v); dbgPage.switches = player.debugSwitches() }
                    }
                }
                Btn { visible: player.debugRestartNeeded; text: tr("restartNow"); primary: true; onClicked: player.restartApp() }

                Head { text: "Keys" }
                Repeater {
                    model: [[[player.spacePause ? "Space" : "", player.rightPause ? "right click" : ""].filter(k => k !== "").join(" / ") || "—", "Pause"], ["F / F11 / double click", "Fullscreen"], ["M", "Mute"], ["↑ ↓ / wheel", "Volume"],
                            ["E", "Enhancement on / off"], ["P", "This panel"], ["C", "Source"], ["1 – 9", "Load profile"], ["F3", "Frame-time overlay"],
                            ["F9", "Save replay"], ["F10", "Record"], ["F12", "Screenshot"], ["Home", "Back to the start screen"]]
                    delegate: Item {
                        required property var modelData
                        width: dbgPage.width; height: 20
                        KeyChip { text: modelData[0]; anchors.verticalCenter: parent.verticalCenter }
                        Text { x: 150; anchors.verticalCenter: parent.verticalCenter; font.family: Theme.font; font.pixelSize: 12; color: Theme.label; text: modelData[1] }
                    }
                }
            }
        }
    }
    }   // body
}
