#include "PlayerBridge.h"
#include <QPixmap>
#include <QCursor>
#include "Sandbox.h"
#include "PulseDevices.h"
#include <cstring>
#include <QLocale>
#include <QJsonObject>
#include <QJsonDocument>
#include <QUrl>
#include <QTimer>
#include <QCoreApplication>
#include <QClipboard>
#include <QFile>
#include <QFileDialog>
#include <QGuiApplication>
#include <QScreen>
#include <QDir>
#include <QFileInfo>
#include <algorithm>
#include <QMetaObject>
#include <QProcess>
#include <QRegularExpression>
#include <QVariantMap>
#include <QSettings>
#include <QIcon>
#include <QLinearGradient>
#include <QFontMetrics>
#include <QPainter>
#include <linux/videodev2.h>
#include <unistd.h>
#include "DisplayVrr.h"
#include "LsfgInstall.h"
#include "Fsr4Addon.h"
#include "CardName.h"
#include <QDateTime>
#include <QDesktopServices>
#include <QStandardPaths>
#include <QSaveFile>
#include "Diagnostics.h"

using veyamoox::MediaEngine;

PlayerBridge::PlayerBridge(const QString& shaderDir, QObject* parent)
    : QObject(parent), engine_(shaderDir.toStdString()), rec_(std::make_unique<veyamoox::Recorder>()) {
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/qml/icons/logo.svg")));
    setLanguageChoice(QStringLiteral("auto"));   // follows the system (no language picker)
    rec_->onMessage = [this](const std::string& m, bool error) {
        const QString q = QString::fromStdString(m);
        QMetaObject::invokeMethod(this, [this, q, error] { onRecMessage(q, error); }, Qt::QueuedConnection);
    };
    // a recording cut off last time (VeyAmoox closed or crashed): its fragments get a full index now, in the background
    if (const QString cut = QSettings().value("rec/unfinished").toString(); !cut.isEmpty()) {
        QSettings().remove("rec/unfinished");
        if (QFile::exists(cut)) rec_->finishFile(cut.toStdString());
    }
    loadSettings();
    connect(&obs_, &ObsStream::viewersChanged, this, [this] { updateObsSource(); emit obsChanged(); });
    if (QSettings().value("obs/enabled", false).toBool()) setObsEnabled(true);
    MediaEngine::Callbacks cb;
    cb.onFrame = [this](const uint8_t* rgba, int w, int h, double aspect) {
        QImage img = QImage(rgba, w, h, w * 4, QImage::Format_RGBA8888).copy();   // detach from engine buffer
        if (!liveVulkanActive() && (obs_.wantsFrames() || rec_->active())) {
            const QImage sdr = s_.hdrOut ? sdrCopy(img) : img;
            if (obs_.wantsFrames()) obs_.pushFrame(sdr);        // shared, not copied
            if (rec_->active()) rec_->pushRgba(sdr.constBits(), w, h, int(sdr.bytesPerLine()), recHeight_, std::chrono::steady_clock::now());
        }
        bool post = false;
        {
            QMutexLocker l(&imgMutex_);
            image_ = std::move(img);
            aspect_ = aspect;
            post = !framePending_;
            framePending_ = true;
        }
        if (post) QMetaObject::invokeMethod(this, [this] {
            { QMutexLocker l(&imgMutex_); framePending_ = false; }
            emit frameReady();
        }, Qt::QueuedConnection);
    };
    cb.onError = [this](const std::string& m) {
        const QString q = QString::fromStdString(m);
        QMetaObject::invokeMethod(this, [this, q] {
            setStatus(translateMessage(q));
        }, Qt::QueuedConnection);
    };
    cb.onGpuMessage = [this](const std::string& m) {
        const QString q = QString::fromStdString(m);
        QMetaObject::invokeMethod(this, [this, q] {
            if (q.startsWith("GPU:")) gpuName_ = q.mid(5); else setStatus(translateMessage(q));
            emit statsChanged();
        }, Qt::QueuedConnection);
    };
    cb.onLiveFrame = [this](veyamoox::RawFrame& f) { if (liveVk_) liveVk_->submit(f); };
    cb.onReleaseLive = [this] { if (liveVk_) liveVk_->dropPending(); };
    cb.onAudio = [this](const int16_t* pcm, int frames, std::chrono::steady_clock::time_point t) {
        meter_.push(pcm, frames);   // the source's sound, before volume and mute (also what recordings get)
        avSync_.pushAudio(pcm, frames, t);
        rec_->pushAudio(pcm, frames, t);
    };
    {   // spectrum meter for the menu, ~30 updates per second while something moves
        auto* mt = new QTimer(this);
        connect(mt, &QTimer::timeout, this, [this] {
            if (!meterWanted_) return;   // menu closed: the spectrum is not on screen
            const auto b = meter_.bands();
            const bool act = meter_.active();
            bool any = false;
            for (float v : b) any = any || v > 0.001f;
            if (!any && bands_.size() == int(b.size()) && !audioActive_ && !act) {
                bool allZero = true;
                for (const QVariant& v : bands_) allZero = allZero && v.toDouble() <= 0.001;
                if (allZero) return;   // silent and already drawn as silent
            }
            QVariantList l;
            l.reserve(int(b.size()));
            for (float v : b) l << double(v);
            bands_ = l;
            audioActive_ = act;
            emit audioMeterChanged();
        });
        mt->start(33);
    }
    engine_.setCallbacks(cb);
    engine_.setAudioSink(audioOutput().toStdString());
    engine_.setNormalize(normalize());
    applyEnhance();
    {
        QSettings q;
        replaySeconds_ = std::clamp(q.value("rec/replaySeconds", 30).toInt(), 10, 300);
        recHeight_ = std::clamp(q.value("rec/height", 1080).toInt(), 0, 4320);
        rec_->setPreferences(recCodec(), recQuality(), recMkv());
        if (q.value("rec/replay", false).toBool()) setReplay(true);
    }
    tick_.setInterval(100);
    connect(&tick_, &QTimer::timeout, this, [this] {
        if (rec_->recording()) emit recTick();
        if (micOn()) { updateMic(); emit micLevelChanged(); }
        if (overlay_) updateOverlay();
        checkHighRate();
        checkOverRefresh();
        updatePixelGrid();
        if (!engine_.isOpen()) return;
        emit positionChanged();
        if (engine_.playing() != lastPlaying_) { lastPlaying_ = engine_.playing(); emit playingChanged(); }
        const auto st = engine_.stats();
        updateOutputFps(liveVulkanActive() ? liveVk_->framesShown() : st.rendered);
        updateObsSource();
        if (engine_.isLive()) {   // measured content values change continuously: refresh the media line when its text does
            const QString m = mediaInfo();
            if (m != lastMediaInfo_) { lastMediaInfo_ = m; emit mediaChanged(); }
        }
        if (liveVulkanActive()) {
            const QSize sz = liveVk_->imageSize();
            const double pipe = liveVk_->pipelineMs();
            perf_ = delayText(pipe > 0 ? pipe : std::max(0.0, double(liveVk_->gpuMs())) + liveVk_->lastMs(), pipe > 0, sz);
            if (qEnvironmentVariableIsSet("VEYAMOOX_DEBUG_FG"))
                qInfo("timing:%s", qPrintable(timingText(liveVk_->gpuMs(), liveVk_->gpuStageMs(), liveVk_->lastMs(), pipe)));
            gpuName_ = L("Vulkan (shared with the UI)", "Vulkan (delt med brugerfladen)");
            upError_ = (s_.upscaler == veyamoox::Upscaler::AmdFsr3 || s_.upscaler == veyamoox::Upscaler::AmdFsr4) ? translateMessage(liveVk_->lastUpError()) : QString();
            updateLsfgMultiplier();
            emit statsChanged();
            return;
        }
        upError_ = (s_.upscaler == veyamoox::Upscaler::AmdFsr3 || s_.upscaler == veyamoox::Upscaler::AmdFsr4) ? translateMessage(QString::fromStdString(st.upError)) : QString();
        updateLsfgMultiplier();
        perf_ = delayText(st.gpuActive ? std::max(0.0, double(st.gpuMs)) + st.processMs : st.processMs, false, QSize(st.outW, st.outH))
                + (st.dropped ? QString(" · %1 %2").arg(st.dropped).arg(L("dropped", "tabt")) : QString());
        if (!engine_.gpuName().empty()) gpuName_ = QString::fromStdString(engine_.gpuName());
        emit statsChanged();
    });
    tick_.start();
    // Steam's gamescope session (SteamOS, Big Picture as a session): frame generation was reported to stop a few
    // seconds after the mouse stops, and to come back when it moves. When the pointer is hidden and still, gamescope
    // changes how it puts the window on screen. So while frame generation runs there, the pointer is never fully
    // hidden (an all-but-transparent one, see setPointerHidden) and it is moved one pixel and back every two seconds,
    // which VeyAmoox itself ignores (syntheticMove). VEYAMOOX_GAMESCOPE_KEEPALIVE=0 turns it off.
    gamescope_ = inGamescope() || qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains("gamescope", Qt::CaseInsensitive);
    if (gamescope_ && qEnvironmentVariable("VEYAMOOX_GAMESCOPE_KEEPALIVE") != "0") {
        auto* keep = new QTimer(this);
        connect(keep, &QTimer::timeout, this, [this] {
            if (s_.frameGen == veyamoox::FrameGenMode::Off || !hasMedia()) return;
            const QPoint p = QCursor::pos();
            nudgeUntil_.start();
            QCursor::setPos(p + QPoint(p.x() > 0 ? -1 : 1, 0));
            QCursor::setPos(p);
        });
        keep->start(2000);
    }
}

bool PlayerBridge::syntheticMove() const { return nudgeUntil_.isValid() && nudgeUntil_.elapsed() < 250; }

void PlayerBridge::setPointerHidden(bool hidden) {
    if (hidden == pointerHidden_) return;
    pointerHidden_ = hidden;
    // outside gamescope: a blank pointer over the whole window (also over the hidden bottom bar's buttons, whose own
    // pointer shape would otherwise show it)
    if (!gamescope_ || qEnvironmentVariable("VEYAMOOX_GAMESCOPE_KEEPALIVE") == "0") {
        if (hidden) QGuiApplication::setOverrideCursor(QCursor(Qt::BlankCursor));
        else QGuiApplication::restoreOverrideCursor();
        return;
    }
    if (hidden) {
        // one pixel at the lowest alpha: nothing to see, but gamescope still has a pointer to draw
        QImage img(1, 1, QImage::Format_ARGB32);
        img.fill(qRgba(0, 0, 0, 1));
        QGuiApplication::setOverrideCursor(QCursor(QPixmap::fromImage(img), 0, 0));
    } else {
        QGuiApplication::restoreOverrideCursor();
    }
}

PlayerBridge::~PlayerBridge() {
    saveSettings();
    uiGate_->close();
    if (liveVk_) { liveVk_->setStream(-1, nullptr); liveVk_->setRecord(-1, nullptr); }
    obs_.stop();
    engine_.close();
}

// ---------------------------------------------------------------- OBS browser source

QString PlayerBridge::obsUrl() const { return QString("http://127.0.0.1:%1/").arg(obsPort_); }

void PlayerBridge::setObsEnabled(bool v) {
    obsError_.clear();
    if (v) {
        QString e;
        if (!obs_.start(obsPort_, &e)) {
            obsError_ = L("Could not open port %1: ", "Kunne ikke åbne port %1: ").arg(obsPort_) + e;
            v = false;
        }
    } else {
        obs_.stop();
    }
    obsEnabled_ = v;
    QSettings().setValue("obs/enabled", v);
    updateObsSource();
    emit obsChanged();
}

void PlayerBridge::setObsHeight(int h) {
    h = std::clamp(h, 0, 4320);
    obs_.setMaxHeight(h);
    QSettings().setValue("obs/height", h);
    updateObsSource();
    emit obsChanged();
}

// The live (GPU-direct) path copies frames back from the GPU only while OBS is actually watching.
void PlayerBridge::updateObsSource() {
    if (!liveVk_) return;
    const int want = obs_.wantsFrames() ? obs_.maxHeight() : -1;
    if (want == obsStreamH_) return;
    obsStreamH_ = want;
    liveVk_->setStream(want, want < 0 ? std::function<void(QImage, int)>() : [this](QImage img, int delayMs) {
        obs_.pushFrame(std::move(img), delayMs);
    });
}

void PlayerBridge::chooseRecFolder(bool pictures) {
    const QString d = QFileDialog::getExistingDirectory(nullptr, pictures ? L("Screenshots folder", "Mappe til skærmbilleder") : L("Recordings folder", "Mappe til optagelser"), recFolder(pictures));
    if (d.isEmpty()) return;
    QSettings().setValue(pictures ? "rec/shotFolder" : "rec/folder", d);
    emit recChanged();
}

QString PlayerBridge::recFolder(bool pictures) const {
    QString base = QStandardPaths::writableLocation(pictures ? QStandardPaths::PicturesLocation : QStandardPaths::MoviesLocation);
    if (base.isEmpty()) base = QDir::homePath();
    const QString dir = QSettings().value(pictures ? "rec/shotFolder" : "rec/folder", base + "/VeyAmoox").toString();
    QDir().mkpath(dir);
    return dir;
}

static QString stamp() { return QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss"); }

void PlayerBridge::updateRecordSource() {
    if (!liveVk_) return;
    liveVk_->setRecordFg(recWithFg());
    liveVk_->setRecordDmabuf(recDirect());
    const bool recording = rec_->active();
    // (the A/V sync measurement looks at the shown pictures' brightness the same way; nothing is kept)
    const int want = recording ? recHeight_ : avSync_.running() ? 360 : -1;
    if (want == recStreamH_ && recording == recSinkRec_) return;
    recStreamH_ = want;
    recSinkRec_ = recording;
    liveVk_->setRecord(want, want < 0 ? std::function<void(veyamoox::EnhanceChain::RecFrame&&)>()
                                      : [this, recording](veyamoox::EnhanceChain::RecFrame&& f) {
                                            uint8_t* px = f.map ? f.map : f.nv12.data();
                                            const int pitch = f.map ? f.pitch : f.w;
                                            avSync_.pushVideo(px, f.w, f.h, pitch, f.t);
                                            if (!recording) return;
                                            if (f.map) rec_->pushVideoDirect(f.map, f.pitch, f.fd, f.size, f.w, f.h, f.t, std::move(f.hold));
                                            else rec_->pushVideo(std::move(f.nv12), f.w, f.h, f.t);
                                        });
}

void PlayerBridge::avSyncMeasure() {
    if (avSyncState_ == 1 || !liveVulkanActive()) return;
    avSync_.start();
    avSyncState_ = 1;
    emit avSyncChanged();
    updateRecordSource();
    QTimer::singleShot(12000, this, [this] {
        const auto r = avSync_.finish();
        updateRecordSource();
        avSyncOffset_ = int(std::lround(r.offsetMs));
        avSyncState_ = r.ok ? 2 : 3;
        qInfo("A/V sync: %d flashes, %d beeps, %d pairs, offset %.1f ms, spread %.1f ms", r.flashes, r.beeps, r.pairs,
              r.offsetMs, r.spreadMs);
        emit avSyncChanged();
    });
}

void PlayerBridge::setReplay(bool v) {
    replay_ = v;
    rec_->setReplay(v, replaySeconds_);
    QSettings().setValue("rec/replay", v);
    updateRecordSource();
    emit recChanged();
}

void PlayerBridge::setReplaySeconds(int s) {
    replaySeconds_ = std::clamp(s, 10, 300);
    QSettings().setValue("rec/replaySeconds", replaySeconds_);
    if (replay_) rec_->setReplay(true, replaySeconds_);
    emit recChanged();
}

void PlayerBridge::setRecHeight(int h) {
    recHeight_ = std::clamp(h, 0, 4320);
    QSettings().setValue("rec/height", recHeight_);
    recStreamH_ = -2;
    updateRecordSource();
    emit recChanged();
}

QString PlayerBridge::recInfo() const {
    const QString enc = QString::fromStdString(rec_->encoderName());
    const QString e = enc.isEmpty() ? QString() : enc.contains("vaapi") ? enc.section('_', 0, 0).toUpper() + L(" (GPU, VA-API)", " (GPU, VA-API)")
                    : enc.contains("nvenc") ? enc.section('_', 0, 0).toUpper() + L(" (GPU, NVENC)", " (GPU, NVENC)")
                                            : enc + L(" (CPU)", " (CPU)");
    QStringList parts;
    if (rec_->recording()) {
        const int s = int(rec_->recordingSeconds());
        parts << L("● REC %1:%2", "● OPTAGER %1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
    }
    if (!e.isEmpty()) parts << e;
    return parts.join("  ·  ");
}

void PlayerBridge::saveReplay() {
    if (!replay_) { showNotice(L("Instant replay is off", "Instant replay er slået fra")); return; }
    const QString path = recFolder(false) + "/VeyAmoox-replay_" + stamp() + (recMkv() ? ".mkv" : ".mp4");
    if (!rec_->saveReplay(path.toStdString())) showNotice(L("Nothing to save yet", "Intet at gemme endnu"));
    else showNotice(L("Saving replay…", "Gemmer replay…"));
}

void PlayerBridge::toggleRecording() {
    if (rec_->recording()) {
        rec_->stopRecording();
    } else {
        if (!engine_.isOpen() && !liveVulkanActive()) { showNotice(L("Nothing is playing", "Der afspilles ikke noget")); return; }
        recPath_ = recFolder(false) + "/VeyAmoox_" + stamp() + ".mp4";
        rec_->startRecording(recPath_.toStdString());
    }
    updateRecordSource();
    emit recChanged();
    emit recTick();
}

void PlayerBridge::updateOverlay() {
    std::vector<double> t;
    if (liveVulkanActive()) t = liveVk_->shownTimes();
    const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::vector<double> iv;
    for (size_t i = 1; i < t.size(); ++i)
        if (now - t[i] < 2000.0) iv.push_back(t[i] - t[i - 1]);
    if (iv.size() > 240) iv.erase(iv.begin(), iv.end() - 240);
    overlayGraph_.clear();
    for (double v : iv) overlayGraph_ << v;
    if (iv.size() < 4) {
        overlayStats_ = L("Frame times: waiting for pictures", "Billedtider: venter på billeder");
        overlayTarget_ = 0;
    } else {
        double sum = 0;
        for (double v : iv) sum += v;
        const double mean = sum / iv.size();
        double var = 0;
        for (double v : iv) var += (v - mean) * (v - mean);
        std::vector<double> sorted = iv;
        std::sort(sorted.begin(), sorted.end());
        const double p99 = sorted[std::min(sorted.size() - 1, size_t(sorted.size() * 0.99))];
        overlayTarget_ = mean;
        QString s = QString("%1 fps · %2 ms · 1%-low %3 fps · jitter %4 ms")
                        .arg(1000.0 / mean, 0, 'f', 1).arg(mean, 0, 'f', 2).arg(1000.0 / p99, 0, 'f', 0).arg(std::sqrt(var / iv.size()), 0, 'f', 2);
        if (liveVulkanActive() && liveVk_->pipelineMs() > 0) s += L(" · delay %1 ms", " · forsinkelse %1 ms").arg(liveVk_->pipelineMs(), 0, 'f', 1);
        const auto st = engine_.stats();
        if (st.dropped) s += L(" · %1 dropped", " · %1 tabt").arg(st.dropped);
        if (const auto cs = engine_.captureStats(); !cs.decodePath.empty()) {
            // MJPEG: where it is decoded and what one picture costs (the card's own compressing is not measurable)
            s += L("\nMJPEG decoded on: %1 · %2 ms per picture", "\nMJPEG afkodet på: %1 · %2 ms pr. billede")
                     .arg(QString::fromStdString(cs.decodePath)).arg(cs.decodeMs, 0, 'f', 1);
            if (cs.copyMs > 0.05) s += L(" (fetching %1 ms)", " (hentning %1 ms)").arg(cs.copyMs, 0, 'f', 1);
            if (cs.corrupt) s += L(" · %1 broken", " · %1 i stykker").arg(cs.corrupt);
        }
        if (engine_.isLive() && s_.pacingRepair && s_.frameGen != veyamoox::FrameGenMode::Off) {
            if (!pacingClock_.isValid() || pacingClock_.elapsed() >= 1000) {
                pacingShown_ = engine_.pacingRepairShare();
                pacingClock_.start();
            }
            if (pacingShown_ >= 0)
                s += L("\nFrame pacing repair: %1 % of the pictures moved to an even rhythm (held %2 ms)",
                       "\nRetter billedrytme: %1 % af billederne flyttet til en jævn rytme (holdt %2 ms)")
                         .arg(int(std::lround(pacingShown_ * 100))).arg(engine_.pacingHoldMs(), 0, 'f', 1);
        }
        overlayStats_ = s;
    }
    emit overlayTick();
}

int PlayerBridge::edidPeakFromBytes(const QByteArray& e) {
    if (e.size() < 256) return 0;
    const int exts = uint8_t(e[126]);
    for (int x = 1; x <= exts && (x + 1) * 128 <= e.size(); ++x) {
        const int b = x * 128;
        if (uint8_t(e[b]) != 0x02) continue;              // CTA-861 extension
        const int end = b + uint8_t(e[b + 2]);
        for (int p = b + 4; p < end && p < b + 127;) {
            const int tag = uint8_t(e[p]) >> 5, len = uint8_t(e[p]) & 31;
            // extended tag 6 = HDR static metadata: [6, EOTFs, descriptors, max luminance, max frame-average, min]
            if (tag == 7 && len >= 4 && uint8_t(e[p + 1]) == 6) {
                const int cv = uint8_t(e[p + 4]);
                if (cv > 0) return int(std::lround(50.0 * std::pow(2.0, cv / 32.0)));
            }
            p += 1 + len;
        }
    }
    return 0;
}

int PlayerBridge::edidPeakNits(const QString& connector) {
    if (connector.isEmpty()) return 0;
    for (const QString& d : QDir("/sys/class/drm").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!d.endsWith("-" + connector)) continue;
        QFile f("/sys/class/drm/" + d + "/edid");
        if (!f.open(QIODevice::ReadOnly)) continue;
        if (const int n = edidPeakFromBytes(f.readAll())) return n;
    }
    return 0;
}

void PlayerBridge::refreshEdidPeak() {
    QScreen* sc = window_ ? window_->screen() : QGuiApplication::primaryScreen();
    edidPeak_ = sc ? edidPeakNits(sc->name()) : 0;
    if (peakAuto_) s_.displayPeak = float(edidPeak_ > 0 ? std::clamp(edidPeak_, 203, 10000) : 1000);
}

void PlayerBridge::setDisplayPeak(int v) {
    peakAuto_ = v <= 0;
    QSettings().setValue("enh/displayPeakAuto", peakAuto_);
    if (peakAuto_) refreshEdidPeak();
    else { s_.displayPeak = float(std::clamp(v, 203, 10000)); QSettings().setValue("enh/displayPeak", int(std::lround(s_.displayPeak))); }
    applyEnhance();
}

void PlayerBridge::screenshot() {
    const QString path = recFolder(true) + "/VeyAmoox_" + stamp() + ".png";
    auto save = [this, path](QImage img) {
        if (s_.hdrOut) img = sdrCopy(img);
        const bool ok = !img.isNull() && img.convertToFormat(QImage::Format_RGB888).save(path, "PNG");
        QMetaObject::invokeMethod(this, [this, ok, path] {
            showNotice(ok ? L("Screenshot saved: %1", "Skærmbillede gemt: %1").arg(QFileInfo(path).fileName())
                          : L("Could not save the screenshot", "Kunne ikke gemme skærmbilledet"));
        }, Qt::QueuedConnection);
    };
    if (liveVulkanActive()) { liveVk_->requestScreenshot(save); return; }
    QImage img;
    { QMutexLocker l(&imgMutex_); img = image_; }
    save(img);
}

QImage PlayerBridge::sdrCopy(QImage img) const {
    // The same as PqCodedToSdr() in shaders/PqCode.hlsli: PQ BT.2020 -> nits -> BT.709 relative to 203 nits, soft
    // shoulder on the luminance, Veyra's hue-preserving gamut compression (ToneGamut), sRGB.
    static const std::array<float, 256> nits = [] {
        std::array<float, 256> t{};
        const double m1 = 2610.0 / 16384, m2 = 2523.0 / 32, c1 = 3424.0 / 4096, c2 = 2413.0 / 128, c3 = 2392.0 / 128;
        for (int i = 0; i < 256; ++i) {
            const double e = std::pow(i / 255.0, 1.0 / m2);
            t[size_t(i)] = float(10000.0 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1.0 / m1) / 203.0);
        }
        return t;
    }();
    static const std::array<uint8_t, 4096> enc = [] {   // linear [0,1] -> sRGB byte
        std::array<uint8_t, 4096> t{};
        for (int i = 0; i < 4096; ++i) {
            const double y = i / 4095.0;
            t[size_t(i)] = uint8_t(std::lround(255.0 * (y <= 0.0031308 ? y * 12.92 : 1.055 * std::pow(y, 1 / 2.4) - 0.055)));
        }
        return t;
    }();
    img = img.convertToFormat(QImage::Format_RGBA8888);
    for (int yy = 0; yy < img.height(); ++yy) {
        uint8_t* p = img.scanLine(yy);
        for (int x = 0; x < img.width(); ++x, p += 4) {
            const float R = nits[p[0]], G = nits[p[1]], B = nits[p[2]];
            float r = 1.660491f * R - 0.587641f * G - 0.072850f * B;
            float g = -0.124550f * R + 1.132900f * G - 0.008349f * B;
            float b = -0.018151f * R - 0.100579f * G + 1.118730f * B;
            const float y = 0.212639f * r + 0.715169f * g + 0.072192f * b;
            if (y <= 0) { p[0] = p[1] = p[2] = 0; continue; }
            const float m = y <= 0.75f ? y : 0.75f + 0.25f * (1.0f - std::exp(-(y - 0.75f) / 0.25f));
            r *= m / y; g *= m / y; b *= m / y;
            // ToneGamut: move along the chroma ray toward grey until every channel fits
            float cr = r - m, cg = g - m, cb = b - m;
            auto occ = [m](float c) { return c >= 0 ? c / std::max(1.0f - m, 1e-7f) : -c / std::max(m, 1e-7f); };
            const float ext = std::max({occ(cr), occ(cg), occ(cb)});
            if (ext > 0.9f) { const float k = (0.9f + 0.1f * (1.0f - std::exp(-(ext - 0.9f) / 0.1f))) / ext; cr *= k; cg *= k; cb *= k; }
            auto e = [](float v) { return enc[size_t(std::clamp(v, 0.0f, 1.0f) * 4095.0f + 0.5f)]; };
            p[0] = e(m + cr); p[1] = e(m + cg); p[2] = e(m + cb);
        }
    }
    return img;
}

void PlayerBridge::openRecordingsFolder() { QDesktopServices::openUrl(QUrl::fromLocalFile(recFolder(false))); }

void PlayerBridge::onRecMessage(const QString& m, bool error) {
    if (m == "recording-started") {
        showNotice(L("Recording started", "Optagelse startet"));
        QSettings().setValue("rec/unfinished", recPath_);   // (cut off before it is saved: finished at the next start)
    }
    else if (m == "recording-saved") { QSettings().remove("rec/unfinished"); showNotice(L("Recording saved", "Optagelse gemt")); updateRecordSource(); }
    else if (m.startsWith("recording-repaired:"))
        showNotice(L("A recording that was cut off was saved: %1", "En afbrudt optagelse blev gemt: %1").arg(QFileInfo(m.mid(19)).fileName()));
    else if (m.startsWith("replay-saved:")) showNotice(L("Replay saved: %1", "Replay gemt: %1").arg(QFileInfo(m.mid(13)).fileName()));
    else showNotice((error ? L("Recording error: ", "Optagefejl: ") : QString()) + m);
    emit recChanged();
    emit recTick();
}

void PlayerBridge::saveObsFile() {
    const QString start = obsFile_.isEmpty() ? QDir::homePath() + "/VeyAmoox-OBS.html" : obsFile_;
    QString path = QFileDialog::getSaveFileName(nullptr, L("Save the OBS browser file", "Gem browserfilen til OBS"), start,
                                                L("Web page (*.html)", "Webside (*.html)"));
    if (path.isEmpty()) return;
    if (!path.endsWith(".html", Qt::CaseInsensitive)) path += ".html";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        obsError_ = L("Could not save %1: ", "Kunne ikke gemme %1: ").arg(path) + f.errorString();
        emit obsChanged();
        return;
    }
    f.write(ObsStream::pageHtml(QString("http://127.0.0.1:%1/stream.mjpg").arg(obsPort_), "VeyAmoox"));
    f.close();
    obsFile_ = path;
    QSettings().setValue("obs/file", path);
    if (!obsEnabled_) setObsEnabled(true);   // the file is only useful while the stream runs
    emit obsChanged();
}

void PlayerBridge::copyObsUrl() { QGuiApplication::clipboard()->setText(obsUrl()); }

void PlayerBridge::loadSettings() {
    QSettings q;
    obsPort_ = quint16(std::clamp(q.value("obs/port", 47920).toInt(), 1024, 65535));
    obs_.setMaxHeight(std::clamp(q.value("obs/height", 1080).toInt(), 0, 4320));
    obsFile_ = q.value("obs/file").toString();
    s_.enabled = q.value("enh/enabled", true).toBool();
    s_.scale = float(q.value("enh/scale", 1.0).toDouble());
    s_.upscaler = veyamoox::upscalerFromSetting(q.value("enh/upscaler", 0).toInt());
    s_.fxaa = q.value("enh/fxaa", false).toBool();
    s_.deflicker = q.value("enh/deflicker", false).toBool();
    s_.retroTv = q.value("enh/retroTv", false).toBool();
    { const int l = q.value("enh/retroLines", 240).toInt(); s_.retroLines = (l == 0 || l == 480) ? l : 240; }
    s_.retroLook = std::clamp(q.value("enh/retroLook", 0).toInt(), 0, 4);
    s_.pixelPerfect = q.value("enh/pixelPerfect", false).toBool();
    s_.pixelGrid = std::clamp(q.value("enh/pixelGrid", 0).toInt(), 0, 1);
    s_.denoise = veyamoox::Denoise(std::clamp(q.value("enh/denoise", 0).toInt(), 0, 3));
    s_.denoiseStrength = std::clamp(q.value("enh/denoiseStrength", 1).toInt(), 0, 2);
    s_.hdrPeak = float(std::clamp(q.value("enh/hdrPeak", 1000).toInt(), 203, 10000));
    s_.displayPeak = float(std::clamp(q.value("enh/displayPeak", 1000).toInt(), 203, 10000));
    hdrOutWanted_ = q.value("enh/hdrOut", false).toBool();
    s_.vrr = q.value("enh/vrr", false).toBool();
    s_.pacingRepair = q.value("enh/pacingRepair", false).toBool();
    s_.hudLock = q.value("enh/hudLock", false).toBool();
    s_.fgInterp = veyamoox::diag::kDebugBuild ? std::clamp(q.value("enh/fgInterp", 0).toInt(), 0, 2) : 0;   // (test builds only)
    s_.fgMult = std::clamp(q.value("enh/fgMult", 2).toInt(), 2, 4);
    s_.fgNeural = std::clamp(q.value("enh/fgNeural", 1).toInt(), 0, 2);   // (2.5.1: VeyAmoox + MihawkGen by default, the least noise)
    // Default since 2.5: VeyAmoox's own frame generation (7). The old in-app modes (1 AMD FSR / RIFE, 4 RIFE + Lossless
    // Scaling) become Lossless Scaling 2x; AMD FSR 3.1.6 frame generation (5, removed in 2.5) becomes VeyAmoox's own.
    {
        int fg = std::clamp(q.value("enh/frameGenMode", 7).toInt(), 0, 7);
        if (fg == 1 || fg == 4) fg = 2;
        if (fg == 5) fg = 7;
        if (fg == 6) fg = 0;   // afmf-linux (upstream test builds)
        s_.frameGen = veyamoox::FrameGenMode(fg);
    }
    lsfgPerformance_ = q.value("lsfg/performance", false).toBool();
    s_.fxaaQuality = q.value("enh/fxaaQuality", 1).toInt();
    s_.sharpen = float(q.value("enh/sharpen", 0.0).toDouble());
    s_.exposure = float(q.value("enh/exposure", 0.0).toDouble());
    s_.contrast = float(q.value("enh/contrast", 1.0).toDouble());
    s_.saturation = float(q.value("enh/saturation", 1.0).toDouble());
    s_.smaa = q.value("enh/smaa", false).toBool();
    s_.texture = float(std::clamp(q.value("enh/texture", 0.0).toDouble(), -1.0, 1.0));
    s_.clarity = float(std::clamp(q.value("enh/clarity", 0.0).toDouble(), -1.0, 1.0));
    s_.dehaze = float(std::clamp(q.value("enh/dehaze", 0.0).toDouble(), -1.0, 1.0));
    volume_ = q.value("audio/volume", 1.0).toDouble();
    audioDelay_ = std::clamp(q.value("audio/delayMs", 0).toInt(), -300, 300);
    muted_ = q.value("audio/muted", false).toBool();
}

void PlayerBridge::saveSettings() {
    QSettings q;
    q.setValue("enh/enabled", s_.enabled); q.setValue("enh/scale", double(s_.scale)); q.setValue("enh/upscaler", int(s_.upscaler));
    q.setValue("enh/retroTv", s_.retroTv); q.setValue("enh/retroLines", s_.retroLines); q.setValue("enh/retroLook", s_.retroLook);
    q.setValue("enh/pixelPerfect", s_.pixelPerfect); q.setValue("enh/pixelGrid", s_.pixelGrid);
    q.setValue("enh/fxaa", s_.fxaa); q.setValue("enh/deflicker", s_.deflicker); q.setValue("enh/denoise", int(s_.denoise)); q.setValue("enh/denoiseStrength", s_.denoiseStrength); q.setValue("enh/hdrPeak", hdrPeak()); q.setValue("enh/vrr", s_.vrr); q.setValue("enh/frameGenMode", int(s_.frameGen)); q.setValue("enh/fxaaQuality", s_.fxaaQuality);
    q.setValue("enh/sharpen", double(s_.sharpen)); q.setValue("enh/exposure", double(s_.exposure));
    q.setValue("enh/contrast", double(s_.contrast)); q.setValue("enh/saturation", double(s_.saturation));
    q.setValue("enh/smaa", s_.smaa); q.setValue("enh/texture", double(s_.texture)); q.setValue("enh/clarity", double(s_.clarity)); q.setValue("enh/dehaze", double(s_.dehaze));
    q.setValue("audio/volume", volume_); q.setValue("audio/muted", muted_);
}

// The rate frame generation starts from: for capture with frame generation on, repeated pictures are dropped, so it
// is the game's measured frame rate; otherwise the source frame rate.
double PlayerBridge::frameGenBaseFps() const {
    if (!engine_.isOpen()) return 60.0;
    if (engine_.isLive() && s_.frameGen != veyamoox::FrameGenMode::Off) {
        const auto c = engine_.liveContent();
        if (c.contentFps > 1.0) return c.contentFps;
    }
    return engine_.info().fps > 0 ? engine_.info().fps : 60.0;
}

void PlayerBridge::updateOutputFps(uint64_t shownTotal) {
    if (!fpsClock_.isValid()) fpsClock_.start();
    const qint64 now = fpsClock_.elapsed();
    if (fpsT0_ == 0 || shownTotal < fpsCount_) { fpsT0_ = now; fpsCount_ = shownTotal; return; }
    const qint64 dt = now - fpsT0_;
    if (dt < 1000) return;
    const double fps = double(shownTotal - fpsCount_) * 1000.0 / double(dt);
    fpsT0_ = now; fpsCount_ = shownTotal;
    const double old = outFps_;
    outFps_ = engine_.playing() ? fps : 0.0;
    if (qEnvironmentVariableIsSet("VEYAMOOX_DEBUG_FPS")) qInfo("output fps %.1f (playing %d)", fps, int(engine_.playing()));
    if (std::lround(old) != std::lround(outFps_)) emit mediaChanged();
}

// Timing lines under the menu: measured GPU time (Vulkan timestamps) per stage, the CPU time to record the work and,
// live, VeyAmoox's share of the latency (capture driver timestamp -> GPU work done).
// One number for the menu: live = capture driver timestamp -> picture finished on the GPU (what VeyAmoox adds before the
// display), files = processing time per picture. Averaged and refreshed once a second, so it is readable (and frame
// generation does not blend two different numbers into each other).
QString PlayerBridge::delayText(double ms, bool live, QSize size) {
    delaySum_ += ms; ++delayN_;
    if (delayShown_ < 0 || delayClock_.elapsed() >= 1000 || !delayClock_.isValid()) {
        delayShown_ = delaySum_ / std::max(1, delayN_);
        delaySum_ = 0; delayN_ = 0;
        delayClock_.start();
    }
    // A picture that hardly moves (a console's dashboard): the few new pictures say little about the delay in a game
    QString still;
    if (live) {
        const auto c = engine_.liveContent();
        if (c.staticPicture || (c.contentFps > 0.5 && c.contentFps < 12.0))
            still = L(" · still picture, the figure is from a few pictures", " · stillestående billede, tallet bygger på få billeder");
    }
    return (live ? L("Delay in VeyAmoox: %1 ms", "Forsinkelse i VeyAmoox: %1 ms") : L("Processing: %1 ms per picture", "Behandling: %1 ms pr. billede"))
               .arg(delayShown_, 0, 'f', 1)
           + QString("  (%1×%2)").arg(size.width()).arg(size.height()) + still;
}

QString PlayerBridge::timingText(float gpu, const std::array<float, veyamoox::GpuTimer::kStages>& st, double cpuMs, double pipeMs) const {
    QString t;
    if (gpu >= 0) t += QString(" · GPU %1 ms").arg(double(gpu), 0, 'f', 2);
    t += QString(" · CPU %1 ms").arg(cpuMs, 0, 'f', 2);
    if (pipeMs > 0) t += L(" · in VeyAmoox %1 ms", " · i VeyAmoox %1 ms").arg(pipeMs, 0, 'f', 1);
    if (gpu >= 0) {
        static const char* en[] = {"input", "noise red.", "FXAA", "upscale", "finish", "OBS", "frame gen."};
        static const char* da[] = {"ind", "støjred.", "FXAA", "opskal.", "afslut.", "OBS", "frame gen."};
        QStringList parts;
        for (int i = 0; i < veyamoox::GpuTimer::kStages; ++i)
            if (st[size_t(i)] >= 0) parts << QString("%1 %2").arg(L(en[i], da[i])).arg(double(st[size_t(i)]), 0, 'f', 2);
        if (!parts.isEmpty()) t += "\n" + parts.join(" · ");
    }
    return t;
}

// A game that is already about as fast as the screen needs no generated frames: 120 fps × 2 on a 120 Hz screen asks for
// 240 pictures it cannot show, and only adds latency and GPU load. On a 240 Hz screen the same 120 fps signal doubled
// is exactly what it shows, so it keeps going. Frame generation is paused (multiplier 1, the setting itself is kept)
// after 1 s with the generated rate above 1.5 × the screen's refresh, and resumes after 2 s below 1.3 × (on a 120 Hz
// screen with 2×: pause above 90 fps, resume below 78 fps, as the old fixed 95/80).

void PlayerBridge::updatePixelGrid() {
    if (!s_.pixelActive() || s_.pixelGrid != 1 || !engine_.isOpen() || !engine_.isLive()) { gridStable_ = 0; return; }
    const auto c = engine_.liveContent();
    const int w = c.estW, h = c.estH;
    if (w <= 0 || h <= 0) return;
    if (w != gridCandW_ || h != gridCandH_) { gridCandW_ = w; gridCandH_ = h; gridStable_ = 0; return; }
    if (++gridStable_ < 15 || (w == s_.gridW && h == s_.gridH)) return;   // 15 x 100 ms
    s_.gridW = w;
    s_.gridH = h;
    applyEnhance();
}

// frames shown per real one by frame generation inside VeyAmoox right now: VeyAmoox's 3x / 4x come down to what the
// display shows (as LiveVulkan does it)
int PlayerBridge::inAppMultNow() const {
    const int want = s_.inAppMult();
    if (want <= 2) return want;
    const double base = frameGenBaseFps(), hz = displayHz();
    if (base <= 1.0 || hz <= 1.0) return want;
    return std::clamp(int(hz / base + 0.2), 2, want);
}

void PlayerBridge::checkHighRate() {
    const bool live = engine_.isOpen() && engine_.isLive();
    double rate = 0;
    if (live) {
        const auto c = engine_.liveContent();
        // a shared window/screen announces the display's maximum rate (144, 240 ...): only its measured rate counts
        const bool share = engine_.info().videoCodec == "PipeWire";
        rate = std::max(share ? 0.0 : engine_.info().fps, c.staticPicture ? 0.0 : c.contentFps);
        // frame generation inside VeyAmoox makes its frames from the new pictures only (repeats are skipped): a 30 fps
        // game on a 60 Hz capture is 30
        if (s_.frameGen == veyamoox::FrameGenMode::FsrFree || s_.frameGen == veyamoox::FrameGenMode::VeyAmoox)
            if (!c.staticPicture && c.contentFps > 5.0) rate = share ? c.contentFps : std::min(rate, c.contentFps);
    }
    // (VeyAmoox's 3x / 4x lower themselves to what the display shows, so only 2x can be too much)
    const double mult = s_.frameGen == veyamoox::FrameGenMode::LsfgFixed3 ? 3.0 : 2.0;
    const double hz = std::max(30.0, displayHz());
    const bool high = live && rate * mult > 1.5 * hz;
    const bool low = !live || rate * mult < 1.3 * hz;
    fgHighTicks_ = high ? fgHighTicks_ + 1 : 0;
    fgLowTicks_ = low ? fgLowTicks_ + 1 : 0;
    bool change = false;
    if (!fgPaused_ && fgHighTicks_ >= 10) { fgPaused_ = true; change = true; }
    if (fgPaused_ && fgLowTicks_ >= 20) { fgPaused_ = false; change = true; }
    if (!change) return;
    s_.fgPaused = fgPaused_;
    applyEnhance();
    if (s_.lsfgFg() && lsfgActive_) {
        // lsfg-vk cannot pause: say once that it keeps going and how to stop it
        if (fgPaused_ && !lsfgHighNoticed_) {
            lsfgHighNoticed_ = true;
            showNotice(L("The game is already as fast as the screen: Lossless Scaling keeps generating frames. Set frame generation to Off to stop it",
                         "Spillet er allerede lige så hurtigt som skærmen: Lossless Scaling laver stadig billeder. Sæt frame generation til Fra for at stoppe den"));
        }
    } else if (s_.frameGen == veyamoox::FrameGenMode::FsrFree || s_.frameGen == veyamoox::FrameGenMode::VeyAmoox) {
        showNotice(fgPaused_ ? L("The game is already as fast as the screen: frame generation paused",
                                 "Spillet er allerede lige så hurtigt som skærmen: frame generation sat på pause")
                             : L("Frame generation resumed", "Frame generation kører igen"));
    }
    updateLsfgMultiplier();
    emit lsfgChanged();
    emit mediaChanged();
}

// Frame generation that asks for more pictures than the screen can show (a 40 fps game x 2 = 80 on a 60 Hz screen, or
// 30 x 3 on 60 Hz): lsfg-vk presents in FIFO, so its frames queue up behind the refresh, the delay grows and frames are
// thrown away unevenly; FSR's are dropped. After PushFPS 4.1's display cap. Shown after 3 s, cleared after 3 s below.
void PlayerBridge::checkOverRefresh() {
    int mult = 1;
    if (engine_.isOpen() && engine_.isLive() && !fgPaused_) {
        if (s_.lsfgFg() && lsfgActive_) mult = lsfgMultiplier_;
        else if (s_.fsrFg() && liveVulkanActive()) mult = inAppMultNow();
    }
    const double hz = displayHz();
    const double base = mult > 1 ? frameGenBaseFps() : 0.0;
    const bool over = mult > 1 && hz > 1 && base * mult > hz * 1.05;
    const bool shown = !fgOverRefresh_.isEmpty();
    overRefreshTicks_ = over != shown ? overRefreshTicks_ + 1 : 0;
    if (overRefreshTicks_ < 30) return;
    overRefreshTicks_ = 0;
    if (over) {
        const int out = int(std::lround(base * mult)), screen = int(std::lround(hz));
        // the multiplier that fits, if any
        const int fit = int(std::floor(hz * 1.05 / std::max(1.0, base)));
        QString tip;
        if (s_.lsfgFg() && mult == 3 && fit >= 2) tip = L(" Use Fixed 2×, or a screen with a higher refresh rate.", " Brug Fast 2×, eller en skærm med højere opdateringsfrekvens.");
        else tip = L(" Set the screen to a higher refresh rate, or turn frame generation off for this game.",
                     " Sæt skærmen til en højere opdateringsfrekvens, eller slå frame generation fra til dette spil.");
        fgOverRefresh_ = L("%1 fps × %2 = %3 fps, but the screen shows %4 Hz: frames queue up and are dropped.",
                           "%1 fps × %2 = %3 fps, men skærmen viser %4 Hz: billederne hober sig op og smides væk.")
                             .arg(std::lround(base)).arg(mult).arg(out).arg(screen) + tip;
        if (!overRefreshNoticed_) { overRefreshNoticed_ = true; showNotice(fgOverRefresh_); }
    } else {
        fgOverRefresh_.clear();
    }
    emit lsfgChanged();
}

// "→ 120 fps" after the source rate when frame generation raises it: source rate x multiplier for Lossless Scaling
// (lsfg-vk generates its frames after VeyAmoox, in the driver layer).
QString PlayerBridge::outputFpsText(double srcFps) const {
    const bool ls = s_.lsfgFg();
    if (ls && lsfgActive_ && lsfgMultiplier_ > 1 && srcFps > 0)
        return QString(" → %1 fps (Lossless Scaling %2×)").arg(std::lround(frameGenBaseFps() * lsfgMultiplier_)).arg(lsfgMultiplier_);
    if (s_.fsrFg() && liveVulkanActive() && srcFps > 0) {
        const int m = inAppMultNow();
        return s_.frameGen == veyamoox::FrameGenMode::VeyAmoox ? QString(" → %1 fps (VeyAmoox %2×)").arg(std::lround(frameGenBaseFps() * m)).arg(m)
                                                             : QString(" → %1 fps (AMD FSR 3.1 2×)").arg(std::lround(frameGenBaseFps() * 2));
    }
    return {};
}

QString PlayerBridge::mediaInfo() const {
    const auto& i = engine_.info();
    if (!engine_.isOpen()) return {};
    QStringList p;
    if (i.hasVideo && engine_.isLive()) {
        // A capture card always sends its fixed signal (e.g. 3840x2160 @ 60): lead with what the game actually renders
        // (measured frame rate, estimated resolution with "~"), the signal after it.
        const auto c = engine_.liveContent();
        const QString signal = QString("signal %1×%2 %3%4").arg(i.width).arg(i.height).arg(QString::fromStdString(i.videoCodec))
                                   .arg(i.fps > 0 ? QString(" @ %1 fps").arg(i.fps, 0, 'f', 2) : QString());
        if (c.contentFps > 0 || c.estW > 0) {
            QString res;
            if (c.estW > 0 && c.estW != i.width) res = QString("≈%1×%2").arg(c.estW).arg(c.estH);
            else res = QString("%1×%2").arg(i.width).arg(i.height);
            QString fps;
            if (c.contentFps > 0) fps = QString(" @ %1 fps").arg(std::lround(c.contentFps));
            if (c.staticPicture) fps += L(" (still picture)", " (stillestående billede)");
            p << res + fps + outputFpsText(i.fps) << signal;
        } else {
            p << QString("%1×%2 %3%4").arg(i.width).arg(i.height).arg(QString::fromStdString(i.videoCodec))
                     .arg(i.fps > 0 ? QString(" @ %1 fps").arg(i.fps, 0, 'f', 2) + outputFpsText(i.fps) : QString());
        }
    }
    if (i.hasAudio) p << QString::fromStdString(i.audioCodec);
    return p.join(" · ");
}

QImage PlayerBridge::currentImage() { QMutexLocker l(&imgMutex_); return image_; }

void PlayerBridge::setStatus(const QString& s) { status_ = s; emit statusChanged(); }
void PlayerBridge::showNotice(const QString& s) {
    notice_ = s;
    ++noticeSeq_;
    emit noticeChanged();
    const int seq = noticeSeq_;
    QTimer::singleShot(2500, this, [this, seq] { if (seq == noticeSeq_) { notice_.clear(); emit noticeChanged(); } });
}

// Each ~/.config/VeyAmoox/themes/<name>.json: an object of Theme.qml palette colours, plus "light": true/false.
QVariantMap PlayerBridge::customThemes() const {
    static const QStringList keys{"deep", "bg", "alt", "surface", "fg", "bright", "muted", "accent", "onAccent", "red", "orange", "green", "icon"};
    QVariantMap out;
    const QDir dir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/VeyAmoox/themes");
    for (const QFileInfo& fi : dir.entryInfoList({"*.json"}, QDir::Files, QDir::Name)) {
        QFile f(fi.filePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        QJsonParseError err;
        const QJsonObject o = QJsonDocument::fromJson(f.readAll(), &err).object();
        if (err.error != QJsonParseError::NoError) { std::fprintf(stderr, "Theme %s: %s\n", qPrintable(fi.fileName()), qPrintable(err.errorString())); continue; }
        QVariantMap p;
        for (const QString& k : keys)
            if (const QString v = o.value(k).toString(); QColor::isValidColorName(v)) p[k] = v;
        p["light"] = o.value("light").toBool();
        out[fi.completeBaseName()] = p;
    }
    return out;
}

QString PlayerBridge::tintedIcon(const QString& path, const QColor& color) const {
    static QHash<QString, QString> cache;
    const QString key = path + color.name(QColor::HexArgb);
    if (const auto it = cache.constFind(key); it != cache.cend()) return *it;
    QString file = path;
    file.remove(QRegularExpression("^qrc:/*"));
    if (!file.startsWith("qml/")) file.prepend("qml/");
    QFile f(":/" + file);
    if (!f.open(QIODevice::ReadOnly)) return path;
    QByteArray svg = f.readAll();
    svg.replace("#ffffff", color.name(QColor::HexRgb).toLatin1());
    if (color.alpha() < 255) svg.replace("<svg ", QByteArray("<svg opacity=\"") + QByteArray::number(color.alphaF(), 'f', 3) + "\" ");
    return cache[key] = "data:image/svg+xml;base64," + QString::fromLatin1(svg.toBase64());
}

void PlayerBridge::closeMedia() {
    if (engine_.isOpen()) emit closing();
    if (liveVk_) liveVk_->setActive(false);
    if (portal_) portal_->closeSession();
    engine_.close();
    { QMutexLocker l(&imgMutex_); image_ = QImage(); }
    setStatus({});
    emit mediaChanged();
    lastPlaying_ = false;
    emit playingChanged();
}

void PlayerBridge::togglePlay() { engine_.playing() ? pause() : play(); }
void PlayerBridge::play() { engine_.play(); lastPlaying_ = engine_.playing(); emit playingChanged(); }
void PlayerBridge::pause() { engine_.pause(); lastPlaying_ = false; emit playingChanged(); }

void PlayerBridge::setVolume(double v) { volume_ = qBound(0.0, v, 1.5); engine_.setVolume(float(volume_)); emit audioChanged(); }
void PlayerBridge::setMuted(bool m) { muted_ = m; engine_.setMuted(m); emit audioChanged(); }

void PlayerBridge::applyEnhance() { engine_.setEnhance(s_); if (liveVk_) liveVk_->setSettings(s_); emit enhanceChanged(); }
void PlayerBridge::setEnhance(bool v) { s_.enabled = v; applyEnhance(); }
void PlayerBridge::setScale(double v) { s_.scale = float(qBound(1.0, v, 4.0)); applyEnhance(); }
void PlayerBridge::setUpscaler(int v) {
    const auto u = veyamoox::upscalerFromSetting(v);
    if (s_.upscaler == u) return;
    s_.upscaler = u;
    applyEnhance();
}
void PlayerBridge::setFxaa(bool v) { s_.fxaa = v; applyEnhance(); }
void PlayerBridge::setDeflicker(bool v) { s_.deflicker = v; applyEnhance(); }
void PlayerBridge::setFrameGenMode(int v) {
    v = std::clamp(v, 0, 7);
    if (v == 1 || v == 4) v = 2;
    if (v == 5) v = 7;   // (AMD FSR 3.1.6 frame generation was removed in 2.5)
    const bool wasLs = s_.lsfgFg();
    s_.frameGen = veyamoox::FrameGenMode(v);
    const bool isLs = v == 2 || v == 3;
    { QSettings q; q.setValue("enh/frameGenMode", v); }
    if (lsfgActive_ && isLs) {
        // lsfg-vk hot-reloads its config: 2x <-> 3x changes while it runs
        lsfgMultiplier_ = v == 3 ? 3 : 2;
        lsfg::writeConfig(lsfg_, lsfgMultiplier_, lsfgPerformance_, lsfgFlowScale());
    }
    applyEnhance();
    if (isLs && !wasLs) { vrrNoticed_ = false; checkDesktopVrr(); }   // the desktop's VRR may have changed meanwhile
    else emit lsfgChanged();   // lsfgVrrWarning follows the mode
    // lsfg-vk 2 cannot be switched off while it runs (a multiplier of 1 is refused and the old config stays; without
    // a matching profile the window stops presenting): VeyAmoox starts again without it, on the same source.
    if (lsfgActive_ && !isLs && !lsfgOffPending_) {
        lsfgOffPending_ = true;
        saveSettings();
        showNotice(L("Turning Lossless Scaling off: VeyAmoox restarts…", "Slår Lossless Scaling fra: VeyAmoox genstarter…"));
        QTimer::singleShot(700, this, [this] { restartWithSource(); });
    }
    emit mediaChanged();   // the "→ N fps" part of the media line
    if (wasLs != isLs) emit lsfgChanged();
    emit lsfgChanged();
}
void PlayerBridge::setFxaaQuality(int v) { s_.fxaaQuality = qBound(0, v, 2); applyEnhance(); }
void PlayerBridge::setSharpen(double v) { s_.sharpen = float(qBound(0.0, v, 1.0)); applyEnhance(); }
void PlayerBridge::setExposure(double v) { s_.exposure = float(qBound(-3.0, v, 3.0)); applyEnhance(); }
void PlayerBridge::setContrast(double v) { s_.contrast = float(qBound(0.6, v, 1.4)); applyEnhance(); }
void PlayerBridge::setSaturation(double v) { s_.saturation = float(qBound(0.0, v, 2.0)); applyEnhance(); }
void PlayerBridge::resetEnhance() {
    // picture settings only: frame generation and VRR (which may need a restart) are kept
    const auto keep = s_;
    s_ = veyamoox::EnhanceSettings{};
    s_.enabled = keep.enabled; s_.frameGen = keep.frameGen; s_.vrr = keep.vrr; s_.hdrPeak = keep.hdrPeak; s_.hdrOut = keep.hdrOut; s_.displayPeak = keep.displayPeak; s_.fgPaused = keep.fgPaused;
    s_.pacingRepair = keep.pacingRepair; s_.hudLock = keep.hudLock; s_.fitW = keep.fitW; s_.fitH = keep.fitH;
    activeProfile_.clear();
    emit profilesChanged();
    applyEnhance();
}

// ------------------------------------------------------------------ profiles

QStringList PlayerBridge::profiles() const {
    QSettings q;
    QStringList order = q.value("profiles/order").toStringList();
    q.beginGroup("profiles");
    const QStringList groups = q.childGroups();
    q.endGroup();
    QStringList out;
    for (const auto& n : order) if (groups.contains(QString(QUrl::toPercentEncoding(n)))) out << n;
    return out;
}

QString PlayerBridge::signalKey() const {
    if (!engine_.isLive()) return {};
    const auto& i = engine_.info();
    return QString("%1x%2@%3 %4").arg(i.width).arg(i.height).arg(std::lround(i.fps)).arg(QString::fromStdString(i.videoCodec));
}

QString PlayerBridge::profileSignal(const QString& name) const {
    return QSettings().value("profiles/" + QString(QUrl::toPercentEncoding(name)) + "/signal").toString();
}

void PlayerBridge::saveProfile(const QString& rawName, bool bindToSignal) {
    const QString name = rawName.trimmed().left(24);
    if (name.isEmpty()) return;
    QSettings q;
    const QString g = "profiles/" + QString(QUrl::toPercentEncoding(name)) + "/";
    q.setValue(g + "enabled", s_.enabled); q.setValue(g + "scale", double(s_.scale)); q.setValue(g + "upscaler", int(s_.upscaler));
    q.setValue(g + "fxaa", s_.fxaa); q.setValue(g + "fxaaQuality", s_.fxaaQuality); q.setValue(g + "deflicker", s_.deflicker);
    q.setValue(g + "retroTv", s_.retroTv); q.setValue(g + "retroLines", s_.retroLines); q.setValue(g + "retroLook", s_.retroLook);
    q.setValue(g + "pixelPerfect", s_.pixelPerfect); q.setValue(g + "pixelGrid", s_.pixelGrid);
    q.setValue(g + "denoise", int(s_.denoise)); q.setValue(g + "denoiseStrength", s_.denoiseStrength);
    q.setValue(g + "hdrPeak", hdrPeak());
    q.setValue(g + "sharpen", double(s_.sharpen)); q.setValue(g + "exposure", double(s_.exposure));
    q.setValue(g + "contrast", double(s_.contrast)); q.setValue(g + "saturation", double(s_.saturation));
    q.setValue(g + "smaa", s_.smaa); q.setValue(g + "texture", double(s_.texture)); q.setValue(g + "clarity", double(s_.clarity)); q.setValue(g + "dehaze", double(s_.dehaze));
    q.setValue(g + "audioDelay", audioDelay_);
    const QString sig = bindToSignal ? signalKey() : QString();
    if (!sig.isEmpty()) {   // one profile per signal: unbind the others
        for (const auto& other : profiles())
            if (other != name && profileSignal(other) == sig) q.remove("profiles/" + QString(QUrl::toPercentEncoding(other)) + "/signal");
        q.setValue(g + "signal", sig);
    } else {
        q.remove(g + "signal");
    }
    QStringList order = q.value("profiles/order").toStringList();
    if (!order.contains(name)) order << name;
    q.setValue("profiles/order", order);
    activeProfile_ = name;
    emit profilesChanged();
}

bool PlayerBridge::loadProfile(const QString& name) {
    QSettings q;
    const QString g = "profiles/" + QString(QUrl::toPercentEncoding(name)) + "/";
    if (!q.contains(g + "scale")) return false;
    s_.enabled = q.value(g + "enabled", true).toBool();
    s_.scale = float(q.value(g + "scale", 1.0).toDouble());
    s_.upscaler = veyamoox::upscalerFromSetting(q.value(g + "upscaler", 0).toInt());
    s_.fxaa = q.value(g + "fxaa", false).toBool();
    s_.deflicker = q.value(g + "deflicker", false).toBool();
    s_.fxaaQuality = std::clamp(q.value(g + "fxaaQuality", 1).toInt(), 0, 2);
    s_.retroTv = q.value(g + "retroTv", false).toBool();
    { const int l = q.value(g + "retroLines", 240).toInt(); s_.retroLines = (l == 0 || l == 480) ? l : 240; }
    s_.retroLook = std::clamp(q.value(g + "retroLook", 0).toInt(), 0, 4);
    s_.pixelPerfect = q.value(g + "pixelPerfect", false).toBool();
    s_.pixelGrid = std::clamp(q.value(g + "pixelGrid", 0).toInt(), 0, 1);
    s_.denoise = veyamoox::Denoise(std::clamp(q.value(g + "denoise", 0).toInt(), 0, 3));
    s_.denoiseStrength = std::clamp(q.value(g + "denoiseStrength", 1).toInt(), 0, 2);
    s_.hdrPeak = float(std::clamp(q.value(g + "hdrPeak", 1000).toInt(), 203, 10000));
    s_.sharpen = float(q.value(g + "sharpen", 0.0).toDouble());
    s_.smaa = q.value(g + "smaa", false).toBool();
    s_.texture = float(std::clamp(q.value(g + "texture", 0.0).toDouble(), -1.0, 1.0));
    s_.clarity = float(std::clamp(q.value(g + "clarity", 0.0).toDouble(), -1.0, 1.0));
    s_.dehaze = float(std::clamp(q.value(g + "dehaze", 0.0).toDouble(), -1.0, 1.0));
    s_.exposure = float(q.value(g + "exposure", 0.0).toDouble());
    s_.contrast = float(q.value(g + "contrast", 1.0).toDouble());
    s_.saturation = float(q.value(g + "saturation", 1.0).toDouble());
    setAudioDelay(q.value(g + "audioDelay", 0).toInt());
    activeProfile_ = name;
    emit profilesChanged();
    applyEnhance();
    showNotice(L("Profile: %1", "Profil: %1").arg(name));
    return true;
}

void PlayerBridge::deleteProfile(const QString& name) {
    QSettings q;
    q.remove("profiles/" + QString(QUrl::toPercentEncoding(name)));
    QStringList order = q.value("profiles/order").toStringList();
    order.removeAll(name);
    q.setValue("profiles/order", order);
    if (activeProfile_ == name) activeProfile_.clear();
    emit profilesChanged();
}

// A capture signal with a bound profile gets it applied when it is opened.
void PlayerBridge::applySignalProfile() {
    const QString sig = signalKey();
    if (sig.isEmpty()) return;
    for (const auto& n : profiles())
        if (profileSignal(n) == sig) { loadProfile(n); return; }
}

// ------------------------------------------------------------------ capture card support

QVariantList PlayerBridge::captureDevices() {
    QVariantList out;
    for (const auto& d : veyamoox::listCaptureDevices()) {
        QVariantMap m;
        m["path"] = QString::fromStdString(d.path);
        m["name"] = QString::fromStdString(d.name);
        out << m;
    }
    return out;
}

namespace {
bool compressedFourcc(uint32_t f) { return f == V4L2_PIX_FMT_MJPEG || f == V4L2_PIX_FMT_JPEG || f == V4L2_PIX_FMT_H264; }
}

int PlayerBridge::betterModeIndex(int modeIndex) const {
    if (modeIndex < 0 || modeIndex >= int(lastModes_.size())) return -1;
    const auto& m = lastModes_[size_t(modeIndex)];
    if (!compressedFourcc(m.fourcc)) return -1;
    int best = -1;
    for (int i = 0; i < int(lastModes_.size()); ++i) {
        const auto& o = lastModes_[size_t(i)];
        if (compressedFourcc(o.fourcc) || o.w != m.w || o.h != m.h) continue;
        if (best < 0 || o.fps > lastModes_[size_t(best)].fps + 0.5) best = i;
    }
    return best;
}

QString PlayerBridge::modeAdvice(int modeIndex) const {
    const int b = betterModeIndex(modeIndex);
    if (b < 0) return {};
    const auto& m = lastModes_[size_t(modeIndex)];
    const auto& o = lastModes_[size_t(b)];
    const QString name = QString::fromStdString(veyamoox::fourccName(o.fourcc));
    if (o.fps + 0.5 >= m.fps)
        return L("The card also sends this size uncompressed (%1) at the same rate: a sharper picture, without the "
                 "compression's blocks and no decoding. Choose \"%2\".",
                 "Kortet sender også denne størrelse ukomprimeret (%1) med samme hastighed: et skarpere billede uden "
                 "komprimeringens blokke og uden afkodning. Vælg \"%2\".")
            .arg(name, QString::fromStdString(o.label));
    return L("MJPEG is compressed and softer. Uncompressed (%1) is only offered at %2 fps at this size: sharper, but a "
             "60 fps game then reaches VeyAmoox with half its frames.",
             "MJPEG er komprimeret og blødere. Ukomprimeret (%1) findes kun ved %2 fps i denne størrelse: skarpere, men et "
             "spil i 60 fps når så VeyAmoox med halvdelen af sine billeder.")
        .arg(name).arg(std::lround(o.fps));
}

QString PlayerBridge::captureHelp() const {
    const QStringList devs = QDir("/dev").entryList({"video*"}, QDir::System);
    if (devs.isEmpty())
        return L("No /dev/video* at all: plug the card into a USB 3 port (blue or marked SS) directly on the PC, not a hub, "
                 "and give it a few seconds.",
                 "Slet ingen /dev/video*: sæt kortet i en USB 3-port (blå eller mærket SS) direkte på pc'en, ikke en hub, "
                 "og giv det et par sekunder.");
    int noAccess = 0;
    for (const QString& d : devs) if (::access(("/dev/" + d).toLocal8Bit().constData(), R_OK | W_OK) != 0) ++noAccess;
    if (noAccess == devs.size())
        return L("%1 exists, but your user may not open it. Add yourself to the \"video\" group "
                 "(sudo usermod -aG video $USER) and log in again.",
                 "%1 findes, men din bruger må ikke åbne den. Føj dig selv til gruppen \"video\" "
                 "(sudo usermod -aG video $USER) og log ind igen.").arg("/dev/" + devs.first());
    return {};
}

// Favourite signals: up to three modes the user marked, kept in "cap/favorites" with the most recently used first.
// They head the mode list in that order (so the first is the one used last); the rest follow in the built-in order.
namespace {
QString modeKey(const veyamoox::CaptureMode& m) {
    return QStringLiteral("%1:%2x%3@%4").arg(m.fourcc).arg(m.w).arg(m.h).arg(std::lround(m.fps * 100));
}
constexpr int kMaxFavorites = 3;
}

QString PlayerBridge::captureModeKey(const veyamoox::CaptureMode& m) { return modeKey(m); }

QVariantList PlayerBridge::captureModes(const QString& path) {
    lastModes_ = veyamoox::listCaptureModes(path.toStdString());
    const QStringList favs = QSettings().value("cap/favorites").toStringList();
    std::vector<veyamoox::CaptureMode> front;
    for (const QString& f : favs)
        for (auto it = lastModes_.begin(); it != lastModes_.end(); ++it)
            if (modeKey(*it) == f) { front.push_back(*it); lastModes_.erase(it); break; }
    const bool recommendedFirst = front.empty();
    lastModes_.insert(lastModes_.begin(), front.begin(), front.end());
    QVariantList out;
    for (size_t i = 0; i < lastModes_.size(); ++i) {
        QVariantMap e;
        e["label"] = QString::fromStdString(lastModes_[i].label);
        e["favorite"] = i < front.size();
        e["recommended"] = recommendedFirst && i == 0;
        out << e;
    }
    return out;
}

bool PlayerBridge::toggleFavoriteMode(int modeIndex) {
    if (modeIndex < 0 || modeIndex >= int(lastModes_.size())) return false;
    QStringList favs = QSettings().value("cap/favorites").toStringList();
    const QString k = modeKey(lastModes_[size_t(modeIndex)]);
    if (favs.contains(k)) favs.removeAll(k);
    else if (favs.size() >= kMaxFavorites) return false;   // full: the user removes one first
    else favs.prepend(k);
    QSettings().setValue("cap/favorites", favs);
    return true;
}

int PlayerBridge::maxFavoriteModes() const { return kMaxFavorites; }

namespace {
// i18n/messages.json: { "<language>": { "<English text>": "<translation>" } }
const QJsonObject& messageTable() {
    static const QJsonObject t = [] {
        QFile f(QStringLiteral(":/i18n/messages.json"));
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    }();
    return t;
}
const QStringList kLanguages{"en", "da", "de", "es", "fr", "sv", "nb", "ru"};
}

QString PlayerBridge::L(const char* en, const char* da) const {
    if (lang_ == "en") return QString::fromUtf8(en);
    if (lang_ == "da" && std::strcmp(en, da) != 0) return QString::fromUtf8(da);
    const QJsonValue v = messageTable().value(lang_).toObject().value(QString::fromUtf8(en));
    return v.isString() ? v.toString() : QString::fromUtf8(lang_ == "da" ? da : en);
}

QString PlayerBridge::systemLanguage() {
    // the system's language if VeyAmoox has it, else English (Norwegian Nynorsk / "no" use Bokmål)
    QStringList cands;
    for (const char* var : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"}) {
        const QString v = qEnvironmentVariable(var);
        if (!v.isEmpty()) for (const QString& part : v.split(':')) cands << part;
    }
    cands << QLocale::system().name();
    for (QString c : cands) {
        c = c.left(c.indexOf(QRegularExpression("[_.@-]")) < 0 ? c.size() : c.indexOf(QRegularExpression("[_.@-]"))).toLower();
        if (c == "no" || c == "nn") c = "nb";
        if (kLanguages.contains(c)) return c;
        if (!c.isEmpty() && c != "c" && c != "posix") return "en";
    }
    return "en";
}

void PlayerBridge::setLanguageChoice(const QString& c) {
    const QString choice = (c == "auto" || kLanguages.contains(c)) ? c : QStringLiteral("auto");
    const QString use = choice == "auto" ? systemLanguage() : choice;
    QSettings().setValue("ui/lang", choice);
    if (choice == langChoice_ && use == lang_) return;
    langChoice_ = choice;
    lang_ = use;
    emit languageChanged();
}

QVariantList PlayerBridge::audioSources() {
    // PulseAudio/PipeWire input sources (capture cards expose their HDMI audio as one); the "monitors" of outputs are
    // left out (they would record VeyAmoox's own sound).
    QVariantList out;
    for (const auto& d : veyamoox::pulse::sources())
        if (!d.monitor) { QVariantMap m; m["name"] = QString::fromStdString(d.name); m["desc"] = QString::fromStdString(d.description); out << m; }
    return out;
}

QVariantList PlayerBridge::audioSinks() {
    QVariantList out;
    for (const auto& d : veyamoox::pulse::sinks()) {
        QVariantMap m; m["name"] = QString::fromStdString(d.name); m["desc"] = QString::fromStdString(d.description); out << m;
    }
    return out;
}

void PlayerBridge::updateMic() {
    const bool want = micOn() && (rec_->recording() || rec_->replayOn());
    if (want && !mic_.running() && mic_.error().empty()) {
        mic_.setDenoise(micDenoise());
        mic_.setGain(float(micGain()));
        veyamoox::Recorder* r = rec_.get();
        mic_.start(micDevice().toStdString(), [r](const float* s, int n, veyamoox::MicInput::Clock::time_point t) { r->pushMic(s, n, t); });
    } else if (!want && mic_.running()) {
        mic_.stop();
    }
}

QString PlayerBridge::micStatus() const {
    if (!mic_.error().empty()) return QString::fromStdString(mic_.error());
    return mic_.running() ? QStringLiteral("on") : QStringLiteral("waiting");
}

QString PlayerBridge::guessAudioSource(const QString& cardName) {
    static const QStringList skip = {"usb", "video", "capture", "hdmi", "audio", "device", "card", "the"};
    QStringList toks;
    for (const QString& t : cardName.toLower().split(QRegularExpression("[^a-z0-9]+"), Qt::SkipEmptyParts))
        if (t.size() >= 3 && !skip.contains(t)) toks << t;
    if (toks.isEmpty()) return {};
    int best = 0; QString bestName;
    for (const QVariant& v : audioSources()) {
        const QVariantMap m = v.toMap();
        const QString hay = (m["name"].toString() + " " + m["desc"].toString()).toLower();
        int score = 0;
        for (const QString& t : toks) if (hay.contains(t)) ++score;
        if (score > best) { best = score; bestName = m["name"].toString(); }
    }
    return bestName;
}

QString PlayerBridge::lastCaptureDevice() const {
    // the same card may come back under another /dev/videoN after being re-plugged
    QSettings q;
    const QString dev = q.value("cap/device").toString(), name = q.value("cap/name").toString();
    if (dev.contains(QLatin1Char(':'))) return {};   // a non-capture source saved by upstream VeyAmux
    if (!name.isEmpty() && veyamoox::card::cardName(dev) != name)
        if (const QString d = veyamoox::card::findDeviceByName(name); !d.isEmpty()) return d;
    // a capture card that is not plugged in (a handheld away from the desk): the start screen, not an error
    if (dev.startsWith("/dev/") && !QFileInfo::exists(dev)) return {};
    return dev;
}

QString PlayerBridge::lastCaptureAudio() const { return QSettings().value("cap/audio").toString(); }

bool PlayerBridge::openCapture(const QString& path, int modeIndex, const QString& audioSource) {
    if (modeIndex < 0 || modeIndex >= int(lastModes_.size())) { setStatus(L("No capture mode selected", "Ingen capture-tilstand valgt")); return false; }
    // a favourite that is used moves to the top of the favourites
    QStringList favs = QSettings().value("cap/favorites").toStringList();
    const QString k = modeKey(lastModes_[size_t(modeIndex)]);
    if (favs.contains(k) && favs.first() != k) { favs.removeAll(k); favs.prepend(k); QSettings().setValue("cap/favorites", favs); }
    return startCapture(path, lastModes_[size_t(modeIndex)], audioSource);
}

void PlayerBridge::openScreenCast(const QString& audioSource, bool useLast) {
    std::string why;
    if (!veyamoox::ScreenCastStream::available(&why)) { setStatus(translateMessage(QString::fromStdString(why))); return; }
    if (!portal_) {
        portal_ = new veyamoox::ScreenCastPortal(this);
        connect(portal_, &veyamoox::ScreenCastPortal::ready, this, [this](int fd, uint node, int, int, const QString& token) {
            if (!token.isEmpty()) QSettings().setValue("cap/scToken", token);
            startCapture(QStringLiteral("pipewire:%1:%2").arg(fd).arg(node), veyamoox::CaptureMode{}, scAudio_);
        });
        connect(portal_, &veyamoox::ScreenCastPortal::failed, this, [this](const QString& msg, bool cancelled) {
            if (cancelled) { QSettings().remove("cap/scToken"); setStatus({}); }
            else setStatus(translateMessage(msg));
        });
    }
    scAudio_ = audioSource;
    setStatus(L("Pick a window or screen in the share dialog", "Vælg et vindue eller en skærm i delings-dialogen"));
    portal_->start(useLast ? QSettings().value("cap/scToken").toString() : QString());
}

bool PlayerBridge::startCapture(const QString& path, const veyamoox::CaptureMode& mode, const QString& audioSource) {
    const bool screenCast = veyamoox::CaptureSource::isScreenCast(path.toStdString());
    if (engine_.isOpen()) emit closing();
    if (!screenCast && portal_) portal_->closeSession();   // a capture card replaces the shared window
    std::string err;
    { QMutexLocker l(&imgMutex_); image_ = QImage(); }
    if (liveVk_) liveVk_->setActive(false);
    const bool zeroCopy = liveVk_ != nullptr;
    engine_.setMjpegDecode(sig_.decodeOverride >= 0 ? sig_.decodeOverride : QSettings().value("cap/mjpegDecode", 0).toInt());
    if (!engine_.openCapture(path.toStdString(), mode, audioSource.toStdString(), err, zeroCopy)) {
        qWarning("Capture %s (%s) did not start: %s", qPrintable(path), mode.label.c_str(), err.c_str());
        lastCaptureError_ = QString::fromStdString(err);
        setStatus(translateMessage(QString::fromStdString(err)));
        if (screenCast && portal_) portal_->closeSession();
        emit mediaChanged();
        return false;
    }
    curMode_ = screenCast ? veyamoox::CaptureMode{} : mode;
    curDevice_ = path;
    curAudio_ = audioSource;
    QSettings q;
    q.setValue("cap/device", screenCast ? QStringLiteral("screencast") : path);
    q.setValue("cap/audio", audioSource);
    if (const QString n = screenCast ? QString() : veyamoox::card::cardName(path); !n.isEmpty()) q.setValue("cap/name", n);   // for the plug-in watcher
    updateLsfgMultiplier();
    if (engine_.info().height > 0) aspect_ = double(engine_.info().width) / engine_.info().height;
    if (zeroCopy) { liveVk_->setSettings(s_); liveVk_->setActive(true); }
    engine_.setVolume(float(volume_));
    engine_.setAudioDelay(audioDelay_);
    engine_.setMuted(muted_);
    applyEnhance();
    setStatus({});
    emit mediaChanged();
    applySignalProfile();
    lastPlaying_ = true;
    emit playingChanged();
    return true;
}

bool PlayerBridge::openCaptureAuto(const QString& path) {
    if (path == "screencast") { openScreenCast(lastCaptureAudio(), true); return true; }
    QString card;
    for (const auto& d : veyamoox::listCaptureDevices()) if (QString::fromStdString(d.path) == path) card = QString::fromStdString(d.name);
    captureModes(path);
    return openCapture(path, 0, guessAudioSource(card));
}

// ------------------------------------------------------------------ frame generation / Lossless Scaling

void PlayerBridge::setRunContext(bool vulkanUi, bool lsfgActive, bool lsfgCrashed) {
    vulkanUi_ = vulkanUi;
    lsfgActive_ = lsfgActive;
    lsfgCrashed_ = lsfgCrashed;
    refreshLsfg();
    if (s_.lsfgFg()) checkDesktopVrr();
    if (lsfgActive_) {
        lsfgMultiplier_ = s_.frameGen == veyamoox::FrameGenMode::LsfgFixed3 ? 3 : (s_.lsfgFg() ? 2 : 1);
        runClock_.start();
        auto* t = new QTimer(this);   // lsfg-vk writes its log once the window's Vulkan device exists
        connect(t, &QTimer::timeout, this, &PlayerBridge::updateLsfgLog);
        t->start(1500);
    }
}

// The desktop's VRR setting (KDE: kscreen-doctor). Asked at start and whenever Lossless Scaling is chosen, since the
// user may have changed it meanwhile; a notice comes once per run when both are on.
void PlayerBridge::checkDesktopVrr() {
    veyamoox::display::queryVrr(this, [this](veyamoox::display::Vrr v, QString screens) {
        desktopVrr_ = v == veyamoox::display::Vrr::On;
        vrrScreens_ = screens;
        emit lsfgChanged();
        if (lsfgVrrWarning() && !vrrNoticed_) {
            vrrNoticed_ = true;
            showNotice(L("VRR (Adaptive Sync) is on: Lossless Scaling cannot pace its frames evenly. Set Adaptive sync to Never in the display settings",
                         "VRR (adaptiv synkronisering) er slået til: Lossless Scaling kan ikke lægge sine billeder jævnt. Sæt Adaptiv synkronisering til Aldrig i skærmindstillingerne"));
        }
    });
}

void PlayerBridge::refreshLsfg() {
    lsfg_ = lsfg::detect(QSettings().value("lsfg/folder").toString());
    emit lsfgChanged();
    // only an older lsfg-vk (1.x) installed: fetch lsfg-vk 2 by itself, once per start (VEYAMOOX_LSFG_AUTOINSTALL=0: never)
    if (!lsfgAutoTried_ && !lsfg_.layerManifest.isEmpty() && !lsfg_.layerV2 && lsfgInstall_.isEmpty() &&
        qEnvironmentVariable("VEYAMOOX_LSFG_AUTOINSTALL") != "0") {
        lsfgAutoTried_ = true;
        QTimer::singleShot(3000, this, &PlayerBridge::installLsfg);   // after a possible relaunch at start
    }
}

QString PlayerBridge::fsr4InstalledDir() { return fsr4addon::installedDir(); }

int PlayerBridge::fsr4State() const {
    if (!liveVk_ || !liveVk_->fsr4Supported(nullptr)) return 0;
    if (fsr4Busy_) return 2;
    if (!fsr4Dir_.isEmpty()) return 3;
    return fsr4addon::available() ? 1 : 4;
}

void PlayerBridge::installFsr4() {
    if (fsr4Busy_) return;
    fsr4Busy_ = true;
    fsr4Text_ = L("Downloading FSR 4 (about 10 MB)…", "Henter FSR 4 (ca. 10 MB)…");
    emit fsr4Changed();
    std::thread([this, quit = uiGate_] {
        auto last = std::make_shared<std::atomic<int>>(-1);
        const auto r = fsr4addon::install([this, quit, last](int pc) {
            if (quit->load() || pc / 5 == last->load() / 5) return;
            last->store(pc);
            quit->post(this, [this, pc] {
                fsr4Text_ = L("Downloading FSR 4 (about 10 MB)… %1 %", "Henter FSR 4 (ca. 10 MB)… %1 %").arg(pc);
                emit fsr4Changed();
            });
        });
        if (quit->load()) return;
        quit->post(this, [this, r] {
            qInfo("FSR 4: %s", qPrintable(r.message));
            fsr4Busy_ = false;
            if (r.ok) {
                fsr4Dir_ = fsr4addon::installedDir();
                if (liveVk_) liveVk_->setFsr4Dir(fsr4Dir_);
                engine_.setFsr4Dir(fsr4Dir_.toStdString());
                fsr4Text_.clear();
                showNotice(L("FSR 4 installed", "FSR 4 installeret"));
                applyEnhance();   // a failed attempt before the download is tried again
            } else {
                fsr4Text_ = L("Could not install FSR 4: ", "Kunne ikke installere FSR 4: ") + r.message;
            }
            emit fsr4Changed();
        });
    }).detach();
}

void PlayerBridge::installLsfg() {
    if (lsfgInstall_ == "busy") return;
    lsfgAutoTried_ = true;
    lsfgInstall_ = "busy";
    lsfgInstallText_ = L("Downloading lsfg-vk 2 from builds.lsfg-vk.dev…", "Henter lsfg-vk 2 fra builds.lsfg-vk.dev…");
    emit lsfgChanged();
    qInfo("Lossless Scaling: installing lsfg-vk %s", lsfg::kV2Version);
    std::thread([this, quit = uiGate_] {
        auto last = std::make_shared<std::atomic<int>>(-1);
        const auto r = lsfg::installV2([this, quit, last](int pc) {
            if (quit->load() || pc / 5 == last->load() / 5) return;
            last->store(pc);
            quit->post(this, [this, pc] {
                if (lsfgInstall_ != "busy") return;
                lsfgInstallText_ = L("Downloading lsfg-vk 2 from builds.lsfg-vk.dev… %1 %", "Henter lsfg-vk 2 fra builds.lsfg-vk.dev… %1 %").arg(pc);
                emit lsfgChanged();
            });
        });
        if (quit->load()) return;   // VeyAmoox closed meanwhile
        quit->post(this, [this, r] {
            qInfo("Lossless Scaling: %s", qPrintable(r.message));
            lsfgInstall_ = r.ok ? "done" : "error";
            if (r.ok) {
                lsfgInstallText_ = L("lsfg-vk 2 is installed in your home folder (~/.local).", "lsfg-vk 2 er installeret i din hjemmemappe (~/.local).");
                if (!r.backupDir.isEmpty())
                    lsfgInstallText_ += " " + L("The old lsfg-vk 1 files were moved to %1.", "De gamle lsfg-vk 1-filer er flyttet til %1.").arg(r.backupDir);
                lsfgInstallText_ += " " + L("Restart VeyAmoox to use it.", "Genstart VeyAmoox for at bruge det.");
                showNotice(L("lsfg-vk 2 installed", "lsfg-vk 2 installeret"));
            } else {
                lsfgInstallText_ = L("Could not install lsfg-vk 2: ", "Kunne ikke installere lsfg-vk 2: ") + r.message;
            }
            lsfg_ = lsfg::detect(QSettings().value("lsfg/folder").toString());
            emit lsfgChanged();
        });
    }).detach();
}

void PlayerBridge::chooseLsfgFolder() {
    const QString start = lsfg_.installDir.isEmpty() ? QDir::homePath() : lsfg_.installDir;
    const QString dir = QFileDialog::getExistingDirectory(nullptr, L("Select the Lossless Scaling folder", "Vælg mappen med Lossless Scaling"), start);
    if (dir.isEmpty()) return;
    QSettings().setValue("lsfg/folder", dir);
    refreshLsfg();
}


QString PlayerBridge::lsfgState() const {
    if (lsfgCrashed_) return "crashed";
    if (!lsfg_.installed()) return "noInstall";
    if (lsfg_.layerManifest.isEmpty()) return "noLayer";
    if (!lsfg_.layerV2) return "oldLayer";
    if (lsfg_.dllPath.isEmpty()) return "noDll";
    if (!vulkanUi_) return "noVulkanUi";
    return lsfgActive_ ? "active" : "ready";
}

bool PlayerBridge::restartNeeded() const {
    const bool ls = s_.lsfgFg();
    return ls && !lsfgActive_ && lsfgState() == "ready";
}

double PlayerBridge::displayHz() const {
    QScreen* sc = window_ ? window_->screen() : QGuiApplication::primaryScreen();
    return sc ? sc->refreshRate() : 60.0;
}

double PlayerBridge::lsfgFlowScale() const {
    // Chosen from the screen, not the window: VeyAmoox is mostly used fullscreen, and every change makes lsfg-vk rebuild
    // its whole pipeline (seen in user logs when the window was resized/maximised).
    const QScreen* sc = window_ && window_->screen() ? window_->screen() : QGuiApplication::primaryScreen();
    const int h = sc ? int(sc->size().height() * sc->devicePixelRatio()) : 1080;
    return lsfg::recommendedFlowScale(h > 0 ? h : 1080);
}

void PlayerBridge::setLsfgPerformance(bool v) {
    lsfgPerformance_ = v;
    QSettings().setValue("lsfg/performance", v);
    if (lsfgActive_) lsfg::writeConfig(lsfg_, lsfgMultiplier_, v, lsfgFlowScale());   // hot-reloaded by lsfg-vk
    emit lsfgChanged();
}

void PlayerBridge::updateLsfgMultiplier() {
    if (!lsfgActive_) return;
    // only 2 or 3: lsfg-vk 2 refuses 1 (it cannot pause; turning it off restarts VeyAmoox, see setFrameGenMode)
    if (!s_.lsfgFg()) return;
    const int m = s_.frameGen == veyamoox::FrameGenMode::LsfgFixed3 ? 3 : 2;
    const double flow = lsfgFlowScale();
    if (m == lsfgMultiplier_ && flow == lastFlow_ && QFileInfo::exists(lsfg::configPath())) return;
    lastFlow_ = flow;
    lsfgMultiplier_ = m;
    lsfg::writeConfig(lsfg_, m, lsfgPerformance_, lsfgFlowScale());
    emit lsfgChanged();
    emit mediaChanged();
}

void PlayerBridge::updateLsfgLog() {
    QString t;
    if (lsfgActive_) {
        if (!runClock_.isValid()) runClock_.start();
        bool loaded = false;
        const QString line = lsfg::logSummary(&loaded);
        if (loaded) {
            const bool bad = line.contains("[ERROR]", Qt::CaseInsensitive) || line.contains("[WARNING]", Qt::CaseInsensitive);
            t = (bad ? L("lsfg-vk reports: ", "lsfg-vk melder: ") : L("lsfg-vk is loaded: ", "lsfg-vk er indlæst: ")) + line;
        } else if (runClock_.elapsed() > 6000) {
            t = L("lsfg-vk did not load into VeyAmoox (it wrote no log to %1). Check the installation with "
                  "\"lsfg-vk-cli healthcheck\" in a terminal.",
                  "lsfg-vk blev ikke indlæst i VeyAmoox (ingen log i %1). Tjek installationen med "
                  "\"lsfg-vk-cli healthcheck\" i en terminal.").arg(lsfg::logPath());
        }
    }
    if (t != lsfgLog_) {
        lsfgLog_ = t;
        if (!t.isEmpty()) qInfo("Lossless Scaling: %s", qPrintable(t));
        emit lsfgChanged();
    }
}

void PlayerBridge::retryLsfg() {
    QSettings().remove("lsfg/disabledAfterCrash");
    restartApp();
}

void PlayerBridge::restartWithSource() {
    saveSettings();
    const QString target = veyamoox::sandbox::relaunchTarget();
    // the old source and window arguments are replaced by the current ones
    QStringList old = QCoreApplication::arguments().mid(1), args;
    for (int i = 0; i < old.size(); ++i) {
        if (old[i] == "--capture" || old[i] == "--grab") { ++i; continue; }
        if (old[i] == "--probe-ui" || old[i] == "--fullscreen" || !old[i].startsWith("--")) continue;
        args << old[i];
    }
    if (engine_.isOpen() && engine_.isLive()) args << "--capture" << QStringLiteral("last");
    if (window_ && window_->visibility() == QWindow::FullScreen) args << "--fullscreen";
    engine_.close();   // release the capture card before the new instance opens it
    QSettings().sync();
    if (QProcess::startDetached(target, args)) QCoreApplication::quit();
    else { lsfgOffPending_ = false; showNotice(L("Restart VeyAmoox to turn Lossless Scaling off", "Genstart VeyAmoox for at slå Lossless Scaling fra")); }
}

void PlayerBridge::restartApp() {
    saveSettings();
    const QString target = veyamoox::sandbox::relaunchTarget();
    QStringList args = QCoreApplication::arguments().mid(1);
    args.removeAll("--probe-ui");
    // Release the capture card (and audio) BEFORE the new instance starts, or it gets "device busy".
    engine_.close();
    QSettings().sync();
    if (QProcess::startDetached(target, args)) QCoreApplication::quit();
}

QString PlayerBridge::translateMessage(const QString& msg) const {
    if (lang_ == "en" || msg.isEmpty()) return msg;
    // messages from the engine start with one of these English texts; the rest (a path, a reason) is kept
    static const char* const prefixes[] = {
        "Audio unavailable: ",
        "Capture audio unavailable: ",
        "Audio output unavailable: ",
        "No signal from the capture card",
        "Capture card lost, reconnecting...",
        "Capture device disconnected",
        "Vulkan unavailable: ",
        "Could not set up the enhancement chain: ",
        "GPU error, falling back to passthrough: ",
        "GPU enhancement disabled (VEYAMOOX_NO_GPU=1)",
        "Could not open ",
        "The device refused pixel format ",
        "The device does not support memory-mapped streaming",
        "Out of GPU memory for FSR upscaling",
        "Out of GPU memory",
        "The capture device is in use by another program",
        "Live path unavailable",
        "The shared window was closed",
        "The screen share sends no picture",
        "The screen share portal (xdg-desktop-portal) is not running",
        "Screen share portal: ",
        "Screen share error: ",
        "Nothing was picked to share",
        "The screen share was not started",
        "PipeWire (libpipewire-0.3.so.0) was not found",
        "PipeWire: ",
    };
    for (const char* en : prefixes) {
        const QString e = QString::fromUtf8(en);
        if (msg.startsWith(e)) return L(en, en) + msg.mid(e.size());
    }
    return msg;
}
