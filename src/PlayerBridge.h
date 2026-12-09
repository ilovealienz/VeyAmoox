// QML-facing wrapper around veyamoox::MediaEngine.
#pragma once
#include <QRectF>
#include <QCoreApplication>
#include <map>
#include <array>
#include <algorithm>
#include <cmath>
#include <QElapsedTimer>
#include <QSettings>
#include <mutex>
#include <deque>
#include <functional>
#include <thread>
#include <atomic>
#include <QStandardPaths>
#include "LiveVulkan.h"
#include "LowLatency.h"
#include "LosslessScaling.h"
#include "MediaEngine.h"
#include "ObsStream.h"
#include "Recorder.h"
#include "MicInput.h"
#include "AudioMeter.h"
#include "AvSync.h"
#include "ScreenCast.h"
#include "ScreenCastPortal.h"
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QTimer>
#include <QHash>
#include <QSet>
#include <QJsonObject>
#include <QUrl>
#include <QVariantList>
#include <QPointer>
#include <QWindow>
#include <memory>

class QProcess;
class LowLatency;
class PlayerBridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool hasMedia READ hasMedia NOTIFY mediaChanged)
    // the Debug tab (PlayerBridgeDebug.cpp)
    Q_PROPERTY(QString buildInfo READ buildInfo CONSTANT)
    Q_PROPERTY(bool debugRestartNeeded READ debugRestartNeeded NOTIFY debugChanged)
    // "Find the best signal" in the capture dialog (PlayerBridgeSignalTest.cpp)
    Q_PROPERTY(bool signalTestRunning READ signalTestRunning NOTIFY signalTestChanged)
    Q_PROPERTY(QString signalTestText READ signalTestText NOTIFY signalTestChanged)
    Q_PROPERTY(double signalTestProgress READ signalTestProgress NOTIFY signalTestChanged)
    Q_PROPERTY(QVariantList signalTestResults READ signalTestResults NOTIFY signalTestChanged)
    Q_PROPERTY(bool live READ live NOTIFY mediaChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(double position READ position NOTIFY positionChanged)
    Q_PROPERTY(QString title READ title NOTIFY mediaChanged)
    Q_PROPERTY(QString mediaInfo READ mediaInfo NOTIFY mediaChanged)
    Q_PROPERTY(double volume READ volume WRITE setVolume NOTIFY audioChanged)
    // Audio offset in ms (positive = sound later); capture can only delay the sound
    Q_PROPERTY(int audioDelay READ audioDelay WRITE setAudioDelay NOTIFY audioChanged)
    // A/V sync measurement with a sync test clip on the source: 0 idle, 1 measuring, 2 measured, 3 nothing found
    Q_PROPERTY(int avSyncState READ avSyncState NOTIFY avSyncChanged)
    Q_PROPERTY(int avSyncOffset READ avSyncOffset NOTIFY avSyncChanged)   // ms, + = the sound comes after the picture
    Q_PROPERTY(int avSyncSuggest READ avSyncSuggest NOTIFY avSyncChanged) // the sound delay that evens it out
    // Output device (sink name, "" = system default) and loudness levelling
    Q_PROPERTY(QString audioOutput READ audioOutput WRITE setAudioOutput NOTIFY audioChanged)
    Q_PROPERTY(bool normalize READ normalize WRITE setNormalize NOTIFY audioChanged)
    Q_PROPERTY(bool muted READ muted WRITE setMuted NOTIFY audioChanged)
    // spectrum of the source's sound (before volume and mute): 24 bands 0..1, ~30 updates per second
    Q_PROPERTY(QVariantList audioBands READ audioBands NOTIFY audioMeterChanged)
    // the menu (with the spectrum) is open: only then is the meter sent to the UI, 30 times a second
    Q_PROPERTY(bool meterWanted READ meterWanted WRITE setMeterWanted)
    Q_PROPERTY(QString gpuName READ gpuName NOTIFY statsChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString perf READ perf NOTIFY statsChanged)
    // enhancement
    Q_PROPERTY(bool enhance READ enhance WRITE setEnhance NOTIFY enhanceChanged)
    Q_PROPERTY(double scale READ scale WRITE setScale NOTIFY enhanceChanged)
    Q_PROPERTY(int upscaler READ upscaler WRITE setUpscaler NOTIFY enhanceChanged)
    // AMD FSR 4 add-on: 0 the GPU cannot run it, 1 not installed, 2 downloading, 3 ready, 4 not offered yet
    Q_PROPERTY(int fsr4State READ fsr4State NOTIFY fsr4Changed)
    Q_PROPERTY(QString fsr4Text READ fsr4Text NOTIFY fsr4Changed)
    Q_PROPERTY(QString upscalerError READ upscalerError NOTIFY statsChanged)
    Q_PROPERTY(QString fsr4Path READ fsr4Path NOTIFY statsChanged)   // "FP8" / "INT8" while FSR 4 runs
    // Frame generation: 0 off, 2 Lossless Scaling fixed 2x (default), 3 Lossless Scaling fixed 3x
    Q_PROPERTY(int frameGenMode READ frameGenMode WRITE setFrameGenMode NOTIFY enhanceChanged)
    Q_PROPERTY(bool lsfgPerformance READ lsfgPerformance WRITE setLsfgPerformance NOTIFY lsfgChanged)
    // OBS browser source (local MJPEG stream + saved HTML file)
    Q_PROPERTY(bool obsEnabled READ obsEnabled WRITE setObsEnabled NOTIFY obsChanged)
    Q_PROPERTY(int obsHeight READ obsHeight WRITE setObsHeight NOTIFY obsChanged)
    Q_PROPERTY(int obsViewers READ obsViewers NOTIFY obsChanged)
    Q_PROPERTY(QString obsUrl READ obsUrl NOTIFY obsChanged)
    Q_PROPERTY(QString obsError READ obsError NOTIFY obsChanged)
    // Lossless Scaling (lsfg-vk): state code for the UI, see lsfgState()
    Q_PROPERTY(QString lsfgState READ lsfgState NOTIFY lsfgChanged)
    Q_PROPERTY(QString lsfgFolder READ lsfgFolder NOTIFY lsfgChanged)
    Q_PROPERTY(QString lsfgLog READ lsfgLog NOTIFY lsfgChanged)
    Q_PROPERTY(bool restartNeeded READ restartNeeded NOTIFY lsfgChanged)
    // lsfg-vk 2 install (when only lsfg-vk 1 is found): "" / "busy" / "done" / "error", and the text to show
    Q_PROPERTY(QString lsfgInstall READ lsfgInstall NOTIFY lsfgChanged)
    Q_PROPERTY(QString lsfgInstallText READ lsfgInstallText NOTIFY lsfgChanged)
    // frame generation paused automatically while the capture runs at ~120 Hz (the game is already fast)
    Q_PROPERTY(bool fgPaused READ fgPaused NOTIFY lsfgChanged)
    Q_PROPERTY(bool fxaa READ fxaa WRITE setFxaa NOTIFY enhanceChanged)
    Q_PROPERTY(bool deflicker READ deflicker WRITE setDeflicker NOTIFY enhanceChanged)
    Q_PROPERTY(bool retroTv READ retroTv WRITE setRetroTv NOTIFY enhanceChanged)
    // UI language: languageChoice is auto or a code (saved as ui/lang); language is the one in use
    Q_PROPERTY(QString language READ language NOTIFY languageChanged)
    Q_PROPERTY(int retroLines READ retroLines WRITE setRetroLines NOTIFY enhanceChanged)
    Q_PROPERTY(int retroLook READ retroLook WRITE setRetroLook NOTIFY enhanceChanged)   // 0 CRT-Geom ... 4 LCD
    // pixel-perfect scaling (EnhanceSettings::pixelPerfect); pixelDisplay = the display enlarges with sharp pixels now
    Q_PROPERTY(bool pixelPerfect READ pixelPerfect WRITE setPixelPerfect NOTIFY enhanceChanged)
    Q_PROPERTY(int pixelGrid READ pixelGrid WRITE setPixelGrid NOTIFY enhanceChanged)
    // Denoise: 0 off, 1 spatial (NLM), 2 temporal, 3 both; strength 0 light, 1 medium, 2 strong
    Q_PROPERTY(int denoise READ denoise WRITE setDenoise NOTIFY enhanceChanged)
    // HDR capture (P010): brightest level of the source in nits (tone-mapped to SDR)
    Q_PROPERTY(int hdrPeak READ hdrPeak WRITE setHdrPeak NOTIFY enhanceChanged)
    // VRR mode: the game's own pictures at an even pace (frame generation off); vsync changes need a restart
    // HDR display output (experimental): requested in the settings (takes effect at the next start) / actually running
    Q_PROPERTY(bool hdrOutput READ hdrOutput WRITE setHdrOutput NOTIFY enhanceChanged)
    Q_PROPERTY(bool hdrOutputActive READ hdrOutputActive NOTIFY enhanceChanged)
    Q_PROPERTY(bool hdrOutputRestart READ hdrOutputRestart NOTIFY enhanceChanged)
    Q_PROPERTY(int displayPeak READ displayPeak WRITE setDisplayPeak NOTIFY enhanceChanged)
    Q_PROPERTY(bool hdrOutputXwayland READ hdrOutputXwayland NOTIFY enhanceChanged)
    Q_PROPERTY(bool hdrOutputNoVulkan READ hdrOutputNoVulkan NOTIFY enhanceChanged)
    // 0 = HDR10 (PQ), 1 = scRGB: the swapchain format chosen in the settings / the one this run uses
    Q_PROPERTY(int hdrMode READ hdrMode WRITE setHdrMode NOTIFY enhanceChanged)
    Q_PROPERTY(int hdrModeActive READ hdrModeActive NOTIFY enhanceChanged)
    Q_PROPERTY(bool vrr READ vrr WRITE setVrr NOTIFY enhanceChanged)
    // frame pacing repair for frame generation (MediaEngine / FramePacingRepair.h)
    Q_PROPERTY(bool pacingRepair READ pacingRepair WRITE setPacingRepair NOTIFY enhanceChanged)
    // AMD Anti-Lag / NVIDIA Reflex for the window (LowLatency); method is empty when the GPU/driver has neither
    Q_PROPERTY(bool lowLatency READ lowLatency WRITE setLowLatencyOn NOTIFY enhanceChanged)
    Q_PROPERTY(QString lowLatencyMethod READ lowLatencyMethod NOTIFY enhanceChanged)   // set after the window exists (main.cpp)
    Q_PROPERTY(bool hudLock READ hudLock WRITE setHudLock NOTIFY enhanceChanged)
    // VeyAmoox Debug: which in-between frames FSR frame generation makes (0 FSR 3.1.6, 1 afmf-linux's, 2 VeyAmoox's own)
    Q_PROPERTY(int fgMult READ fgMult WRITE setFgMult NOTIFY enhanceChanged)
    Q_PROPERTY(int fgNeural READ fgNeural WRITE setFgNeural NOTIFY enhanceChanged)
    // the desktop has VRR on for a screen while Lossless Scaling is chosen: lsfg-vk 2 cannot pace its frames then
    Q_PROPERTY(bool lsfgVrrWarning READ lsfgVrrWarning NOTIFY lsfgChanged)
    // frame generation asks for more pictures than the screen shows (30 fps x 3 on a 60 Hz screen): its text, or empty
    Q_PROPERTY(QString fgOverRefresh READ fgOverRefresh NOTIFY lsfgChanged)
    Q_PROPERTY(QString vrrScreens READ vrrScreens NOTIFY lsfgChanged)
    Q_PROPERTY(bool vrrRestartNeeded READ vrrRestartNeeded NOTIFY enhanceChanged)
    Q_PROPERTY(int denoiseStrength READ denoiseStrength WRITE setDenoiseStrength NOTIFY enhanceChanged)
    // Named settings profiles (picture settings + audio delay); a profile can be bound to a capture signal and is then
    // applied automatically when that signal is opened. Keys 1-9 load profile 1-9.
    Q_PROPERTY(QStringList profiles READ profiles NOTIFY profilesChanged)
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)   // short confirmation (profile loaded, clip saved)
    Q_PROPERTY(QString activeProfile READ activeProfile NOTIFY profilesChanged)
    Q_PROPERTY(QString signalKey READ signalKey NOTIFY mediaChanged)
    // Instant replay / recording / screenshots
    Q_PROPERTY(bool replay READ replay WRITE setReplay NOTIFY recChanged)
    // the microphone in recordings and the replay (never the speakers): on, its input, RNNoise noise
    // suppression, volume 0..2, and the level now (0..1, while it runs)
    Q_PROPERTY(bool micOn READ micOn WRITE setMicOn NOTIFY micChanged)
    // recordings and the replay get frame generation's in-between frames too (as smooth as the screen)
    Q_PROPERTY(bool recWithFg READ recWithFg WRITE setRecWithFg NOTIFY micChanged)
    Q_PROPERTY(QString micDevice READ micDevice WRITE setMicDevice NOTIFY micChanged)
    // GPU-direct recording (experimental): the encoder reads the GPU's picture itself (VA-API), no copies through the CPU
    Q_PROPERTY(bool recDirect READ recDirect WRITE setRecDirect NOTIFY micChanged)
    Q_PROPERTY(bool micDenoise READ micDenoise WRITE setMicDenoise NOTIFY micChanged)
    Q_PROPERTY(double micGain READ micGain WRITE setMicGain NOTIFY micChanged)
    Q_PROPERTY(double micLevel READ micLevel NOTIFY micLevelChanged)
    Q_PROPERTY(QString micStatus READ micStatus NOTIFY micLevelChanged)   // "on", "waiting" (nothing records), or an error
    Q_PROPERTY(int replaySeconds READ replaySeconds WRITE setReplaySeconds NOTIFY recChanged)
    Q_PROPERTY(int recHeight READ recHeight WRITE setRecHeight NOTIFY recChanged)
    Q_PROPERTY(bool recording READ recording NOTIFY recChanged)
    Q_PROPERTY(QString recInfo READ recInfo NOTIFY recTick)
    Q_PROPERTY(int recSeconds READ recSeconds NOTIFY recTick)
    Q_PROPERTY(QString recFolderPath READ recFolderPath NOTIFY recChanged)
    Q_PROPERTY(QString shotFolderPath READ shotFolderPath NOTIFY recChanged)
    Q_PROPERTY(int recCodec READ recCodec WRITE setRecCodec NOTIFY recChanged)
    Q_PROPERTY(int recQuality READ recQuality WRITE setRecQuality NOTIFY recChanged)
    Q_PROPERTY(bool recMkv READ recMkv WRITE setRecMkv NOTIFY recChanged)
    // Frame-time overlay (F3): intervals between pictures on screen (ms, newest last) and a summary line
    Q_PROPERTY(bool overlay READ overlay WRITE setOverlay NOTIFY overlayChanged)
    Q_PROPERTY(QVariantList overlayGraph READ overlayGraph NOTIFY overlayTick)
    Q_PROPERTY(QString overlayStats READ overlayStats NOTIFY overlayTick)
    Q_PROPERTY(double overlayTarget READ overlayTarget NOTIFY overlayTick)
    Q_PROPERTY(double sharpen READ sharpen WRITE setSharpen NOTIFY enhanceChanged)
    Q_PROPERTY(double exposure READ exposure WRITE setExposure NOTIFY enhanceChanged)
    Q_PROPERTY(double contrast READ contrast WRITE setContrast NOTIFY enhanceChanged)
    Q_PROPERTY(double saturation READ saturation WRITE setSaturation NOTIFY enhanceChanged)
    Q_PROPERTY(bool smaa READ smaa WRITE setSmaa NOTIFY enhanceChanged)            // anti-aliasing: SMAA instead of FXAA
    Q_PROPERTY(double texture READ texture WRITE setTexture NOTIFY enhanceChanged)   // colour effects, -1..1
    Q_PROPERTY(double clarity READ clarity WRITE setClarity NOTIFY enhanceChanged)
    Q_PROPERTY(double dehaze READ dehaze WRITE setDehaze NOTIFY enhanceChanged)
public:
    explicit PlayerBridge(const QString& shaderDir, QObject* parent = nullptr);
    ~PlayerBridge() override;

    bool hasMedia() const { return engine_.isOpen(); }
    bool live() const { return engine_.isLive(); }
    bool playing() const { return engine_.playing(); }
    double position() const { return engine_.isOpen() ? engine_.position() : 0.0; }
    QString title() const {
        if (engine_.info().videoCodec == "PipeWire") return L("Screen share: window / screen", "Skærmdeling: vindue / skærm");
        QString t = QString::fromStdString(engine_.info().title);
        if (t.startsWith(QLatin1String("Capture: "))) t = t.mid(9);
        // V4L2 card names often repeat themselves ("Elgato 4K S: Elgato 4K S")
        if (const int c = t.indexOf(QLatin1String(": ")); c > 0 && t.left(c) == t.mid(c + 2)) t = t.left(c);
        return t;
    }
    QString mediaInfo() const;
    QString outputFpsText(double srcFps) const;
    double frameGenBaseFps() const;
    double volume() const { return volume_; }
    bool muted() const { return muted_; }
    QString gpuName() const { return gpuName_; }
    QString status() const { return status_; }
    QString perf() const { return perf_; }
    double videoAspect() const { return aspect_; }
    bool enhance() const { return s_.enabled; }
    double scale() const { return s_.scale; }
    int upscaler() const { return int(s_.upscaler); }
    QString upscalerError() const { return upError_; }
    QString fsr4Path() const { return liveVk_ && s_.upscaler == veyamoox::Upscaler::AmdFsr4 ? liveVk_->fsr4Path() : QString(); }
    bool fxaa() const { return s_.fxaa; }
    bool deflicker() const { return s_.deflicker; }
    bool retroTv() const { return s_.retroTv; }
    QString language() const { return lang_; }
    QString languageChoice() const { return langChoice_; }
    void setLanguageChoice(const QString& c);
    static QString systemLanguage();
    int retroLines() const { return s_.retroLines; }
    int retroLook() const { return s_.retroLook; }
    bool pixelPerfect() const { return s_.pixelPerfect; }
    int pixelGrid() const { return s_.pixelGrid; }
    bool pixelDisplay() const { return s_.pixelActive(); }
    QString pixelGridSize() const { return s_.gridW > 0 ? QStringLiteral("%1×%2").arg(s_.gridW).arg(s_.gridH) : QString(); }
    int denoise() const { return int(s_.denoise); }
    int hdrPeak() const { return int(std::lround(s_.hdrPeak)); }
    void setHdrPeak(int v) { s_.hdrPeak = float(std::clamp(v, 203, 10000)); QSettings().setValue("enh/hdrPeak", hdrPeak()); applyEnhance(); }
    bool vrr() const { return s_.vrr; }
    bool pacingRepair() const { return s_.pacingRepair; }
    bool hudLock() const { return s_.hudLock; }
    void setHudLock(bool v) { s_.hudLock = v; QSettings().setValue("enh/hudLock", v); applyEnhance(); }
    int fgInterp() const { return s_.fgInterp; }
    void setFgInterp(int v) { s_.fgInterp = std::clamp(v, 0, 2); QSettings().setValue("enh/fgInterp", s_.fgInterp); applyEnhance(); }
    int fgMult() const { return s_.fgMult; }
    int fgNeural() const { return s_.fgNeural; }
    void setFgNeural(int v) { s_.fgNeural = std::clamp(v, 0, 2); QSettings().setValue("enh/fgNeural", s_.fgNeural); applyEnhance(); }
    void setFgMult(int v) { s_.fgMult = std::clamp(v, 2, 4); QSettings().setValue("enh/fgMult", s_.fgMult); applyEnhance(); }
    void setPacingRepair(bool v) { s_.pacingRepair = v; QSettings().setValue("enh/pacingRepair", v); applyEnhance(); }
    bool lsfgVrrWarning() const { return desktopVrr_ && s_.lsfgFg(); }
    QString vrrScreens() const { return vrrScreens_; }
    Q_INVOKABLE void checkDesktopVrr();
    bool desktopVrr_ = false, vrrNoticed_ = false;
    QString vrrScreens_;
    QElapsedTimer pacingClock_;
    double pacingShown_ = -1;
    void setVrr(bool v) { s_.vrr = v; QSettings().setValue("enh/vrr", v); applyEnhance(); }
    // vsync is chosen at start: VRR mode with frame generation off wants it on
    bool vrrRestartNeeded() const { return (s_.vrr && s_.frameGen == veyamoox::FrameGenMode::Off) != vrrAtStart_; }
    void setVrrAtStart(bool v) { vrrAtStart_ = v; }
    bool hdrOutput() const { return hdrOutWanted_; }
    void setHdrOutput(bool v) { hdrOutWanted_ = v; QSettings().setValue("enh/hdrOut", v); s_.hdrOut = v && hdrOutActive_; applyEnhance(); }
    bool hdrOutputActive() const { return s_.hdrOut; }
    bool hdrOutputRestart() const { return hdrOutWanted_ != hdrOutAtStart_ || (hdrOutWanted_ && hdrMode_ != hdrModeAtStart_); }
    int hdrMode() const { return hdrMode_; }
    void setHdrMode(int m) { hdrMode_ = m == 1 ? 1 : 0; QSettings().setValue("enh/hdrMode", hdrMode_); emit enhanceChanged(); }
    int hdrModeActive() const { return hdrModeAtStart_; }
    bool inGamescope() const { return qEnvironmentVariableIsSet("GAMESCOPE_WAYLAND_DISPLAY") || qEnvironmentVariableIsSet("VEYAMOOX_IN_GAMESCOPE"); }
    void setHdrModeAtStart(int m) { hdrModeAtStart_ = m; emit enhanceChanged(); }
    // 0 = automatic (the display's own maximum from its EDID, 1000 nits if it does not say)
    int displayPeak() const { return peakAuto_ ? 0 : int(std::lround(s_.displayPeak)); }
    void setDisplayPeak(int v);
    int displayPeakEdid() const { return edidPeak_; }   // 0 = unknown
    // EDID HDR static metadata: the display's maximum luminance in nits for a DRM connector ("DP-1"), 0 if not given
    static int edidPeakNits(const QString& connector);
    static int edidPeakFromBytes(const QByteArray& edid);
    // main(): what this run asked Qt for, and whether the window really got an HDR (scRGB) swapchain
    void setHdrOutputState(bool requested, bool active) {
        hdrOutAtStart_ = requested; hdrOutActive_ = requested && active; s_.hdrOut = hdrOutWanted_ && hdrOutActive_; applyEnhance();
    }
    // HDR output mode: the finished picture is PQ-coded; this turns a copy of it back into normal SDR (OBS, files)
    QImage sdrCopy(QImage img) const;
    bool hdrOutputXwayland() const { return hdrOutXwayland_; }
    bool hdrOutputNoVulkan() const { return hdrOutNoVulkan_; }
    void setHdrOutputNoVulkan(bool v) { hdrOutNoVulkan_ = v; emit enhanceChanged(); }
    void setHdrOutputXwayland(bool v) { hdrOutXwayland_ = v; emit enhanceChanged(); }
    void setDenoise(int v) { s_.denoise = veyamoox::Denoise(std::clamp(v, 0, 3)); applyEnhance(); }
    int denoiseStrength() const { return s_.denoiseStrength; }
    void setDenoiseStrength(int v) { s_.denoiseStrength = std::clamp(v, 0, 2); applyEnhance(); }
    int frameGenMode() const { return int(s_.frameGen); }
    bool lsfgPerformance() const { return lsfgPerformance_; }
    void setLsfgPerformance(bool v);
    int lsfgFlowPercent() const { return int(std::lround(lsfgFlowScale() * 100)); }
    double lsfgFlowScale() const;
    // "active", "ready" (restart to enable), "noInstall", "noDll" (only Lossless.dll: needs the lsfg-vk Steam branch),
    // "noLayer" (lsfg-vk not installed), "oldLayer" (lsfg-vk 1.x), "noVulkanUi", "crashed"
    QString lsfgState() const;
    QString lsfgFolder() const { return lsfg_.installDir; }
    // What lsfg-vk itself reports in this run (from its log file), translated framing; empty when not applicable.
    QString lsfgLog() const { return lsfgLog_; }
    QString lsfgInstall() const { return lsfgInstall_; }
    QString lsfgInstallText() const { return lsfgInstallText_; }
    bool lsfgActive() const { return lsfgActive_; }
    bool restartNeeded() const;
    int lsfgMultiplier() const { return lsfgMultiplier_; }
    bool fgPaused() const { return fgPaused_; }
    QString fgOverRefresh() const { return fgOverRefresh_; }
    double displayHz() const;
    // Set by main() before the window exists: whether Vulkan UI is used and whether lsfg-vk was enabled for this run.
    void setRunContext(bool vulkanUi, bool lsfgActive, bool lsfgCrashed);
    void setWindow(QWindow* w) {
        window_ = w;
        refreshEdidPeak();
        if (w) connect(w, &QWindow::screenChanged, this, [this] { refreshEdidPeak(); applyEnhance(); });
    }
    QString translateMessage(const QString& msg) const;
    int fxaaQuality() const { return s_.fxaaQuality; }
    QStringList profiles() const;
    QString notice() const { return notice_; }
    void showNotice(const QString& s);
    QString activeProfile() const { return activeProfile_; }
    QString signalKey() const;   // "1920x1080@60 NV12"-style key of the open capture signal, "" for files
    Q_INVOKABLE void saveProfile(const QString& name, bool bindToSignal);
    Q_INVOKABLE bool loadProfile(const QString& name);
    Q_INVOKABLE void loadProfileIndex(int i) { const auto p = profiles(); if (i >= 0 && i < p.size()) loadProfile(p[i]); }
    Q_INVOKABLE void deleteProfile(const QString& name);
    Q_INVOKABLE QString profileSignal(const QString& name) const;
    double sharpen() const { return s_.sharpen; }
    double exposure() const { return s_.exposure; }
    double contrast() const { return s_.contrast; }
    double saturation() const { return s_.saturation; }
    bool smaa() const { return s_.smaa; }
    double texture() const { return s_.texture; }
    double clarity() const { return s_.clarity; }
    double dehaze() const { return s_.dehaze; }

    void setVolume(double v);
    int audioDelay() const { return audioDelay_; }
    int avSyncState() const { return avSyncState_; }
    int avSyncOffset() const { return avSyncOffset_; }
    // (live sound can only be held back: 0 ... 300 ms; a negative setting acts as 0 there)
    int avSyncSuggest() const { return std::clamp(int(std::lround((std::max(0, audioDelay_) - avSyncOffset_) / 10.0)) * 10, 0, 300); }
    Q_INVOKABLE void avSyncMeasure();
    Q_INVOKABLE void avSyncApply() { setAudioDelay(avSyncSuggest()); avSyncState_ = 0; emit avSyncChanged(); }
    void setAudioDelay(int ms) { audioDelay_ = std::clamp(ms, -300, 300); engine_.setAudioDelay(audioDelay_); QSettings().setValue("audio/delayMs", audioDelay_); emit audioChanged(); }
    void setMuted(bool m);
    void setEnhance(bool v);
    void setScale(double v);
    void setUpscaler(int v);
    void setFxaa(bool v);
    void setDeflicker(bool v);
    void setRetroTv(bool v) { s_.retroTv = v; applyEnhance(); }
    void setRetroLines(int v) { s_.retroLines = (v == 0 || v == 240 || v == 480) ? v : 240; applyEnhance(); }
    void setRetroLook(int v) { s_.retroLook = std::clamp(v, 0, 4); applyEnhance(); }
    void setPixelPerfect(bool v) { s_.pixelPerfect = v; applyEnhance(); }
    void setPixelGrid(int v) { s_.pixelGrid = std::clamp(v, 0, 1); applyEnhance(); }
    void setFrameGenMode(int v);
    int inAppMultNow() const;
    void setFxaaQuality(int v);
    void setSharpen(double v);
    void setExposure(double v);
    void setContrast(double v);
    void setSaturation(double v);
    void setSmaa(bool v) { s_.smaa = v; applyEnhance(); }
    void setTexture(double v) { s_.texture = float(qBound(-1.0, v, 1.0)); applyEnhance(); }
    void setClarity(double v) { s_.clarity = float(qBound(-1.0, v, 1.0)); applyEnhance(); }
    void setDehaze(double v) { s_.dehaze = float(qBound(-1.0, v, 1.0)); applyEnhance(); }

    QImage currentImage();
    void setGpuDevice(const QString& n) { gpuDevice_ = n; }
    void setLowLatency(LowLatency* l) {
        lowLatency_ = l;
        if (l) l->setEnabled(QSettings().value("disp/lowLatency", false).toBool());
        emit enhanceChanged();   // QML has already read lowLatencyMethod (empty) when this arrives
    }
    bool lowLatency() const { return lowLatency_ && lowLatency_->enabled(); }
    void setLowLatencyOn(bool v) {
        QSettings().setValue("disp/lowLatency", v);
        if (lowLatency_) lowLatency_->setEnabled(v);
        emit enhanceChanged();
    }
    QString lowLatencyMethod() const { return lowLatency_ ? lowLatency_->method() : QString(); }
    void setLiveVulkan(LiveVulkan* l) {
        liveVk_ = l;
        if (l) { fsr4Dir_ = fsr4InstalledDir(); l->setFsr4Dir(fsr4Dir_); }
        engine_.setFsr4Dir(fsr4Dir_.toStdString());
        // QML has already read the properties that depend on the live path (FSR 4)
        emit fsr4Changed();
        if (l) {
            connect(l, &LiveVulkan::outputChanged, this, &PlayerBridge::frameReady);   // VideoItem re-syncs
            l->setSettings(s_);
            updateObsSource();
            updateRecordSource();
        }
    }
    bool obsEnabled() const { return obsEnabled_; }
    void setObsEnabled(bool v);
    int obsHeight() const { return obs_.maxHeight(); }
    void setObsHeight(int h);
    int obsViewers() const { return obs_.viewers(); }
    QString obsUrl() const;
    QString obsFile() const { return obsFile_; }
    QString obsError() const { return obsError_; }
    Q_INVOKABLE void saveObsFile();
    Q_INVOKABLE void copyObsUrl();
    LiveVulkan* liveVulkan() const { return liveVk_; }
    // Save settings and release the capture card/audio right away (called on quit, before the exit watchdog starts).
    void shutdown() {
        saveSettings(); QSettings().sync();
        if (liveVk_) { liveVk_->setStream(-1, nullptr); liveVk_->setRecord(-1, nullptr); }
        if (rec_ && rec_->recording()) rec_->stopRecording();
        obs_.stop();
        engine_.close();
        QSettings().remove("lsfg/launching");   // a normal quit is not a crash, however early
    }
    bool liveVulkanActive() const { return liveVk_ && liveVk_->active(); }

    bool replay() const { return replay_; }
    void setReplay(bool v);
    int replaySeconds() const { return replaySeconds_; }
    void setReplaySeconds(int s);
    int recHeight() const { return recHeight_; }
    void setRecHeight(int h);
    bool recording() const { return rec_ && rec_->recording(); }
    QString recInfo() const;
    QString recFolderPath() const { return recFolder(false); }
    QString shotFolderPath() const { return recFolder(true); }
    Q_INVOKABLE void chooseRecFolder(bool pictures);
    int recCodec() const { return QSettings().value("rec/codec", 0).toInt(); }
    int recQuality() const { return QSettings().value("rec/quality", 1).toInt(); }
    bool recMkv() const { return QSettings().value("rec/mkv", false).toBool(); }
    void applyRecPrefs() { rec_->setPreferences(recCodec(), recQuality(), recMkv()); emit recChanged(); }
    void setRecCodec(int v) { QSettings().setValue("rec/codec", std::clamp(v, 0, 2)); applyRecPrefs(); }
    void setRecQuality(int v) { QSettings().setValue("rec/quality", std::clamp(v, 0, 2)); applyRecPrefs(); }
    void setRecMkv(bool v) { QSettings().setValue("rec/mkv", v); applyRecPrefs(); }
    int recSeconds() const { return rec_ && rec_->recording() ? int(rec_->recordingSeconds()) : 0; }
    Q_INVOKABLE QVariantList setupCheck();          // [{id, kind, title, detail, fix}] (PlayerBridgeSetup.cpp)
    Q_INVOKABLE void applySetupFix(const QString& id);
    Q_INVOKABLE QString perfReport();
    Q_INVOKABLE void copyPerfReport();
    // --- VeyAmoox Debug ---
    QString buildInfo() const;
    Q_INVOKABLE QString saveReport(const QString& note);   // the full report as a Markdown file; returns its path
    // --- Find the best signal: plays each sensible mode of the card for a few seconds on this PC and measures what
    // arrives (frame rate, evenness, broken pictures), the delay, CPU and GPU, MJPEG on the graphics card and on the
    // CPU. The card's own list cannot say which mode this machine (AMD, Intel or NVIDIA, USB controller, CPU) handles best.
    Q_INVOKABLE bool startSignalTest(const QString& path, const QString& audioSource);
    Q_INVOKABLE void stopSignalTest();
    Q_INVOKABLE bool useSignalResult(int row);            // starts that mode (and its MJPEG decoding)
    Q_INVOKABLE bool toggleFavoriteSignal(int row);
    bool signalTestRunning() const { return sig_.running; }
    QString signalTestText() const { return sig_.text; }
    double signalTestProgress() const { return sig_.cands.empty() ? 0.0 : double(sig_.i) / double(sig_.cands.size()); }
    QVariantList signalTestResults() const;
    void sampleSignalTest();   // test hook: made-up results, to show the dialog without a card
    int fsr4State() const;
    QString fsr4Text() const { return fsr4Text_; }
    Q_INVOKABLE void installFsr4();
    static QString fsr4InstalledDir();
    Q_INVOKABLE QVariantList debugSwitches() const;        // [{env, title, detail, on}]
    Q_INVOKABLE void setDebugSwitch(const QString& env, bool on);
    bool debugRestartNeeded() const { return debugRestart_; }
    QString appVersion() const { return QCoreApplication::applicationVersion(); }
    Q_INVOKABLE void saveReplay();
    Q_INVOKABLE void toggleRecording();
    Q_INVOKABLE void screenshot();
    Q_INVOKABLE void openRecordingsFolder();
    bool overlay() const { return overlay_; }
    void setOverlay(bool v) { overlay_ = v; QSettings().setValue("ui/overlay", v); emit overlayChanged(); }
    QVariantList overlayGraph() const { return overlayGraph_; }
    QString overlayStats() const { return overlayStats_; }
    double overlayTarget() const { return overlayTarget_; }
    Q_PROPERTY(bool spacePause READ spacePause WRITE setSpacePause NOTIFY inputPrefsChanged)   // Space pauses
    Q_PROPERTY(bool rightPause READ rightPause WRITE setRightPause NOTIFY inputPrefsChanged)   // a right click pauses
    Q_PROPERTY(bool pauseDim READ pauseDim WRITE setPauseDim NOTIFY inputPrefsChanged)         // paused: dim and desaturate
    Q_PROPERTY(bool pauseSign READ pauseSign WRITE setPauseSign NOTIFY inputPrefsChanged)       // paused: the sign in the middle
    Q_PROPERTY(QString theme READ theme WRITE setTheme NOTIFY inputPrefsChanged)   // a palette name of Theme.qml
    Q_PROPERTY(QVariantMap customThemes READ customThemes CONSTANT)                       // ~/.config/VeyAmoox/themes/*.json
    Q_PROPERTY(bool opaqueUi READ opaqueUi WRITE setOpaqueUi NOTIFY inputPrefsChanged)    // no see-through menus
    Q_PROPERTY(int mouseWake READ mouseWake WRITE setMouseWake NOTIFY inputPrefsChanged)        // the bar on mouse movement: 0 never, 1 big, 2 any
    bool touchEnabled() const { return touchEnabled_; }
    bool spacePause() const { return QSettings().value("ui/spacePause", true).toBool(); }
    void setSpacePause(bool on) { QSettings().setValue("ui/spacePause", on); emit inputPrefsChanged(); }
    bool rightPause() const { return QSettings().value("ui/rightPause", true).toBool(); }
    void setRightPause(bool on) { QSettings().setValue("ui/rightPause", on); emit inputPrefsChanged(); }
    bool pauseDim() const { return QSettings().value("ui/pauseDim", true).toBool(); }
    void setPauseDim(bool on) { QSettings().setValue("ui/pauseDim", on); emit inputPrefsChanged(); }
    // an icon (white lines, qml/icons) drawn in another colour, as a data URL: stays sharp at any size
    Q_INVOKABLE QString tintedIcon(const QString& path, const QColor& color) const;
    QString theme() const { return QSettings().value("ui/colors", "Copper").toString(); }
    void setTheme(const QString& v) { QSettings().setValue("ui/colors", v); emit inputPrefsChanged(); }
    QVariantMap customThemes() const;
    bool opaqueUi() const { return QSettings().value("ui/opaque", false).toBool(); }
    void setOpaqueUi(bool v) { QSettings().setValue("ui/opaque", v); emit inputPrefsChanged(); }
    int mouseWake() const { return std::clamp(QSettings().value("ui/mouseWake", 1).toInt(), 0, 2); }
    void setMouseWake(int v) { QSettings().setValue("ui/mouseWake", std::clamp(v, 0, 2)); emit inputPrefsChanged(); }
    bool pauseSign() const { return QSettings().value("ui/pauseSign", true).toBool(); }
    void setPauseSign(bool on) { QSettings().setValue("ui/pauseSign", on); emit inputPrefsChanged(); }
    void setTouchEnabled(bool on) { touchEnabled_ = on; QSettings().setValue("ui/touch", on); emit inputPrefsChanged(); }

public slots:
    QVariantList captureDevices();
    // [{label, favorite, recommended}]: the user's favourite signals first (last used on top), then the built-in order
    QVariantList captureModes(const QString& path);
    // marks or unmarks a mode of the last list as a favourite; false when there are already maxFavoriteModes()
    bool toggleFavoriteMode(int modeIndex);
    int maxFavoriteModes() const;
    // A word on the chosen mode of the last captureModes() list: a compressed (MJPEG) mode where the card also has an
    // uncompressed one, and at which cost (after PushFPS 4.1). Empty when there is nothing to say.
    QString modeAdvice(int modeIndex) const;
    int betterModeIndex(int modeIndex) const;   // the uncompressed mode the advice points to, or -1
    QString captureHelp() const;   // why no capture card is listed (device files without access, another program), or empty
    QVariantList audioSources();
    Q_INVOKABLE QVariantList audioSinks();   // [{name, desc}] from pactl
    bool recWithFg() const { return QSettings().value("rec/withFg", true).toBool(); }
    void setRecWithFg(bool on) { QSettings().setValue("rec/withFg", on); if (liveVk_) liveVk_->setRecordFg(on); emit micChanged(); }
    bool micOn() const { return QSettings().value("rec/mic", false).toBool(); }
    void setMicOn(bool on) { QSettings().setValue("rec/mic", on); mic_.clearError(); updateMic(); emit micChanged(); }
    QString micDevice() const { return QSettings().value("rec/micDevice").toString(); }
    bool recDirect() const { return QSettings().value("rec/direct", false).toBool(); }
    void setRecDirect(bool v) { QSettings().setValue("rec/direct", v); updateRecordSource(); emit micChanged(); }
    void setMicDevice(const QString& d) { QSettings().setValue("rec/micDevice", d); mic_.stop(); mic_.clearError(); updateMic(); emit micChanged(); }
    bool micDenoise() const { return QSettings().value("rec/micDenoise", true).toBool(); }
    void setMicDenoise(bool on) { QSettings().setValue("rec/micDenoise", on); mic_.setDenoise(on); emit micChanged(); }
    double micGain() const { return std::clamp(QSettings().value("rec/micGain", 1.0).toDouble(), 0.0, 2.0); }
    void setMicGain(double g) { QSettings().setValue("rec/micGain", std::clamp(g, 0.0, 2.0)); mic_.setGain(float(micGain())); emit micChanged(); }
    double micLevel() const { return mic_.level(); }
    QString micStatus() const;
    void updateMic();   // runs the microphone exactly while it is on and something records (or keeps a replay, or streams)
    QString audioOutput() const { return QSettings().value("audio/sink").toString(); }
    void setAudioOutput(const QString& s) {
        QSettings().setValue("audio/sink", s); engine_.setAudioSink(s.toStdString());
        emit audioChanged();
    }
    bool normalize() const { return QSettings().value("audio/normalize", false).toBool(); }
    void setNormalize(bool v) { QSettings().setValue("audio/normalize", v); engine_.setNormalize(v); emit audioChanged(); }
    QString guessAudioSource(const QString& cardName);
    QString lastCaptureDevice() const;
    QString lastCaptureName() const { return QSettings().value("cap/name").toString(); }   // the card's name, for "continue"
    QString lastCaptureAudio() const;
    bool openCapture(const QString& path, int modeIndex, const QString& audioSource);
    bool openCaptureAuto(const QString& path);
    // A window or screen as the source: opens the compositor's share dialog; the capture starts when one is picked.
    // useLast: let the compositor reuse the previous choice without asking (start-up / --capture last).
    void openScreenCast(const QString& audioSource, bool useLast = false);
    bool screenCastAvailable() const { return veyamoox::ScreenCastStream::available(); }
    void closeMedia();                             // back to the start screen
    void togglePlay();
    void play();
    void pause();
    void resetEnhance();
    void restartApp();
    void retryLsfg();
    void refreshLsfg();
    void chooseLsfgFolder();
    void installLsfg();   // downloads lsfg-vk 2 from builds.lsfg-vk.dev into ~/.local (LsfgInstall.h)
    // gamescope: the pointer moved by VeyAmoox itself (ignored by the window), and hiding it all but invisibly
    bool syntheticMove() const;
    void setPointerHidden(bool hidden);

signals:
    void closing();                     // the video is about to be closed or replaced (its position is still there)
    void inputPrefsChanged();
    void micChanged();
    void micLevelChanged();
    void avSyncChanged();
    void languageChanged();
    void audioMeterChanged();
    void noticeChanged();
    void profilesChanged();
    void mediaChanged();
    void playingChanged();
    void positionChanged();
    void audioChanged();
    void statsChanged();
    void statusChanged();
    void enhanceChanged();
    void frameReady();
    void lsfgChanged();
    void obsChanged();
    void recChanged();
    void overlayChanged();
    void overlayTick();
    void debugChanged();
    void fsr4Changed();
    void signalTestChanged();
    void recTick();

private:
    QString delayText(double ms, bool live, QSize size);
    double delaySum_ = 0, delayShown_ = -1;
    int delayN_ = 0;
    QElapsedTimer delayClock_;
    QString timingText(float gpu, const std::array<float, veyamoox::GpuTimer::kStages>& st, double cpuMs, double pipeMs) const;
    void applyEnhance();
    void setStatus(const QString& s);
    void loadSettings();
    void saveSettings();

    veyamoox::MediaEngine engine_;
    veyamoox::EnhanceSettings s_;
    QTimer tick_;
    QMutex imgMutex_;
    QImage image_;
    bool framePending_ = false;
    double aspect_ = 16.0 / 9.0;
    double volume_ = 1.0;
    bool muted_ = false;
    QString gpuName_, status_, perf_;
    bool lastPlaying_ = false;
    bool touchEnabled_ = QSettings().value("ui/touch", true).toBool();
    std::vector<veyamoox::CaptureMode> lastModes_;
    veyamoox::AudioMeter meter_;
    veyamoox::AvSync avSync_;
    int avSyncState_ = 0, avSyncOffset_ = 0;
    bool recSinkRec_ = false;
    // measured game resolution for pixel-perfect "Measured": taken over once it has been the same for ~1.5 s
    int gridCandW_ = 0, gridCandH_ = 0, gridStable_ = 0;
    void updatePixelGrid();
    QVariantList bands_;
    bool audioActive_ = false;
    QVariantList audioBands() const { return bands_; }
    bool meterWanted() const { return meterWanted_; }
    void setMeterWanted(bool v) { meterWanted_ = v; }
    bool meterWanted_ = true;
    bool audioActive() const { return audioActive_; }
    veyamoox::ScreenCastPortal* portal_ = nullptr;
    QString scAudio_;
    bool startCapture(const QString& path, const veyamoox::CaptureMode& mode, const QString& audioSource);
    // Background threads (updates, the lsfg-vk download) hand their results to the UI through this. Once
    // VeyAmoox is closing nothing more is posted, and posting and closing never overlap (the lock), so a result can
    // never reach a PlayerBridge that is being destroyed.
    struct UiGate {
        std::atomic<bool> closing{false};
        std::mutex m;
        bool load() const { return closing.load(); }
        void close() { std::lock_guard l(m); closing = true; }
        template <class F> void post(QObject* to, F&& f) {
            std::lock_guard l(m);
            if (!closing) QMetaObject::invokeMethod(to, std::forward<F>(f), Qt::QueuedConnection);
        }
    };
    bool gamescope_ = false, pointerHidden_ = false;
    LowLatency* lowLatency_ = nullptr;
    bool fsr4Busy_ = false;
    QString fsr4Text_;
    QString fsr4Dir_;   // the installed add-on (empty: none)
    struct SigCand { veyamoox::CaptureMode mode; int decode = 0; };   // decode: 0 not MJPEG, 1 graphics card, 2 CPU
    struct SigRow {
        veyamoox::CaptureMode mode;
        int decode = 0;
        QString decodePath, flag;      // flag: why it was not measured / did not keep up
        double nominal = 0, fps = 0, content = 0, jitter = 0, delay = 0, cpu = 0, gpu = 0, decodeMs = 0, copyMs = 0, corruptPct = 0, score = 0;
        int drops = 0;
        bool measured = false, keepsUp = false;
        QStringList tags;              // Recommended, Least delay, Smoothest, Sharpest
    };
    struct SigTest {
        bool running = false;
        std::vector<SigCand> cands;
        size_t i = 0;
        int phase = 0;                 // 0 start the mode, 1 settle, 2 measure
        double t0 = 0;
        int tries = 0;
        QString path, audio, text;
        bool hadCapture = false;
        veyamoox::CaptureMode savedMode;
        QString savedDevice, savedAudio;
        std::vector<SigRow> rows;
        QTimer* timer = nullptr;
        long long cpu0 = 0;
        uint64_t del0 = 0, cor0 = 0;
        double delaySum = 0;
        int delayN = 0;
        double content = 0;            // the game's own frame rate during the test (0 = not measured)
        int decodeOverride = -1;       // while testing: the MJPEG decoding startCapture uses instead of the setting
    } sig_;
    void signalTick();
    void finishSignalTest(bool restore);
    static QString captureModeKey(const veyamoox::CaptureMode& m);
    bool debugRestart_ = false;
    QString paceSummary();
    QElapsedTimer nudgeUntil_;
    std::shared_ptr<UiGate> uiGate_ = std::make_shared<UiGate>();   // VeyAmoox is closing
    LiveVulkan* liveVk_ = nullptr;
    QPointer<QWindow> window_;
    bool lsfgOffPending_ = false;   // a restart without lsfg-vk is on its way
    bool lsfgHighNoticed_ = false;  // the 120 Hz hint for Lossless Scaling was shown
    int overRefreshTicks_ = 0;      // 100 ms ticks the output was above the screen's refresh rate (or back below it)
    QString fgOverRefresh_;
    QString recPath_;                 // the recording being written
    veyamoox::CaptureMode curMode_;   // the capture card mode in use (fourcc 0: none / not a card)
    QString curDevice_, curAudio_;
    QString lastCaptureError_;   // why the last capture did not start (report)
    QString gpuDevice_;              // the Vulkan device's name (performance report)
    bool overRefreshNoticed_ = false;
    void checkOverRefresh();
    // restarts VeyAmoox with the same source (and fullscreen) - used to take lsfg-vk off the window
    void restartWithSource();
    lsfg::Detection lsfg_;
    bool vulkanUi_ = false, lsfgActive_ = false, lsfgCrashed_ = false;
    QString lsfgInstall_, lsfgInstallText_;
    bool lsfgAutoTried_ = false;
    QString lang_ = "en";            // the language in use (en, da, de, es, fr, sv, nb, ru)
    QString langChoice_ = "auto";    // what the user picked (ui/lang): auto = follow the system
    int lsfgMultiplier_ = 2;
    bool fgPaused_ = false;
    int fgHighTicks_ = 0, fgLowTicks_ = 0;
    void checkHighRate();   // 100 ms tick: pause/resume frame generation for ~120 Hz signals
    bool lsfgPerformance_ = false;
    double lastFlow_ = -1;
    QString upError_;
    bool vrrAtStart_ = false;
    int hdrMode_ = QSettings().value("enh/hdrMode", 0).toInt() == 1 ? 1 : 0, hdrModeAtStart_ = 0;
    bool peakAuto_ = QSettings().value("enh/displayPeakAuto", true).toBool();
    int edidPeak_ = 0;
    void refreshEdidPeak();
    bool hdrOutWanted_ = false, hdrOutAtStart_ = false, hdrOutActive_ = false, hdrOutXwayland_ = false, hdrOutNoVulkan_ = false;
    int audioDelay_ = 0;
    QString activeProfile_;
    QString notice_;
    int noticeSeq_ = 0;
    void applySignalProfile();
    // displayed frame rate (with frame generation), measured over ~1 s windows
    double outFps_ = 0;
    QString lastMediaInfo_;
    ObsStream obs_;
    bool obsEnabled_ = false;
    quint16 obsPort_ = 47920;
    QString obsFile_, obsError_;
    int obsStreamH_ = -2;             // what the live path was last told (-1 = off)
    void updateObsSource();
    std::unique_ptr<veyamoox::Recorder> rec_;
    veyamoox::MicInput mic_;
    bool replay_ = false;
    int replaySeconds_ = 30, recHeight_ = 1080;
    int recStreamH_ = -2;
    void updateRecordSource();
    bool overlay_ = QSettings().value("ui/overlay", false).toBool();
    QVariantList overlayGraph_;
    QString overlayStats_;
    double overlayTarget_ = 0;
    void updateOverlay();
    QString recFolder(bool pictures) const;
    void onRecMessage(const QString& m, bool error);
    uint64_t fpsCount_ = 0;
    qint64 fpsT0_ = 0;
    QElapsedTimer fpsClock_;
    QString lsfgLog_;
    QElapsedTimer runClock_;
    void updateLsfgLog();
    void updateOutputFps(uint64_t shownTotal);
    void updateLsfgMultiplier();
    // a text in the UI language: Danish inline, English as the key into i18n/messages.json for the others
    QString L(const char* en, const char* da) const;
};
