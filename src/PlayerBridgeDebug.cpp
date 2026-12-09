// VeyAmoox for Linux: the Debug tab's tools - the full report and the debug switches.
//
// The report is one Markdown file with everything a bug needs: the machine, the graphics driver, the displays, the
// source and capture card, sound, Lossless Scaling, frame timing, the settings, the log and earlier crashes. It is
// written to ~/Documents/VeyAmoox reports (or the home folder).
#include "PlayerBridge.h"
#include "CaptureSource.h"
#include "Diagnostics.h"
#include "LosslessScaling.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QRegularExpression>
#include <QFile>
#include <QGuiApplication>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include <linux/videodev2.h>

using veyamoox::EnhanceSettings;
namespace diag = veyamoox::diag;

namespace {

QString reportDir() {
    QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (docs.isEmpty()) docs = QDir::homePath();
    const QString d = docs + "/VeyAmoox reports";
    QDir().mkpath(d);
    return d;
}

struct Spread { double mean = 0, sd = 0, p50 = 0, p99 = 0, max = 0; };
Spread spread(std::vector<double> v) {
    Spread r;
    if (v.empty()) return r;
    for (double x : v) r.mean += x;
    r.mean /= double(v.size());
    for (double x : v) r.sd += (x - r.mean) * (x - r.mean);
    r.sd = std::sqrt(r.sd / double(v.size()));
    std::sort(v.begin(), v.end());
    r.p50 = v[v.size() / 2];
    r.p99 = v[std::min(v.size() - 1, size_t(double(v.size()) * 0.99))];
    r.max = v.back();
    return r;
}

QString vulkanDriver(veyamoox::VkContext* ctx) {
    if (!ctx || !ctx->physical()) return "unknown";
    VkPhysicalDeviceDriverProperties drv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    if (ctx->apiVersion() >= VK_API_VERSION_1_2) p2.pNext = &drv;
    vkGetPhysicalDeviceProperties2(ctx->physical(), &p2);
    const auto& p = p2.properties;
    const char* types[] = {"other", "integrated", "discrete", "virtual", "CPU"};
    QString s = QStringLiteral("%1 (%2, Vulkan %3.%4.%5, vendor 0x%6 device 0x%7)")
                    .arg(QString::fromUtf8(p.deviceName)).arg(p.deviceType <= 4 ? types[p.deviceType] : "?")
                    .arg(VK_API_VERSION_MAJOR(p.apiVersion)).arg(VK_API_VERSION_MINOR(p.apiVersion)).arg(VK_API_VERSION_PATCH(p.apiVersion))
                    .arg(p.vendorID, 4, 16, QChar('0')).arg(p.deviceID, 4, 16, QChar('0'));
    if (p2.pNext) s += QStringLiteral(" · driver %1 %2").arg(QString::fromUtf8(drv.driverName), QString::fromUtf8(drv.driverInfo));
    return s;
}

// switches for VeyAmoox Debug, applied as environment variables at the next start (main.cpp)
struct Switch { const char* env; const char* value; const char* title; const char* detail; };
const Switch kSwitches[] = {
    {"VEYAMOOX_DEBUG_PACE", "1", "Log every picture's timing",
     "capture → pacer → renderer → drawing, in ms, into the log (the report summarises it either way)"},
    {"VEYAMOOX_QT_UPDATE", "1", "Draw through Qt's update() (before 1.8)",
     "waits for the compositor's frame callback; to compare jitter with the 1.8 way"},
    {"VEYAMOOX_CAPTURE_COPY", "1", "Always copy capture pictures", "instead of reading them straight from the card's buffers"},
    {"VEYAMOOX_DEDUP_SPARSE", "1", "Older repeat detection", "compares a sparse grid of pixels instead of the whole picture"},
    {"VEYAMOOX_DEBUG_FG", "1", "Log frame generation", "FSR frame generation: every decision, into the log"},
    {"VEYAMOOX_NO_FIT", "1", "No fit-to-window resampling", "the finished picture is stretched by Qt instead"},
    {"VEYAMOOX_VSYNC", "1", "VSync on", "the UI waits for the display (off by default, on with Lossless Scaling; VEYAMOOX_VSYNC=0 keeps it off)"},
};

} // namespace


QString PlayerBridge::buildInfo() const {
    return QStringLiteral("VeyAmoox%1 %2 · %3").arg(diag::kDebugBuild ? " Debug" : "", appVersion(), diag::gitSha());
}

QVariantList PlayerBridge::debugSwitches() const {
    QVariantList out;
    QSettings q;
    for (const auto& s : kSwitches) {
        QVariantMap m;
        m["env"] = s.env;
        m["title"] = s.title;
        m["detail"] = QString(s.detail) + "  (" + s.env + "=" + s.value + ")";
        m["on"] = q.contains(QString("debug/env/") + s.env);
        out << m;
    }
    return out;
}

void PlayerBridge::setDebugSwitch(const QString& env, bool on) {
    QSettings q;
    for (const auto& s : kSwitches)
        if (env == s.env) {
            if (on) q.setValue("debug/env/" + env, QString(s.value));   // main.cpp sets it at the next start
            else q.remove("debug/env/" + env);
        }
    debugRestart_ = true;
    emit debugChanged();
}

QString PlayerBridge::paceSummary() {
    if (!liveVk_) return "No live path.";
    const auto ps = liveVk_->paceSamples();
    if (ps.size() < 10) return "Not enough pictures drawn yet.";
    std::vector<double> due, handed, draw, total, gap;
    for (const auto& p : ps) {
        due.push_back(p.due); handed.push_back(p.handed); draw.push_back(p.draw); total.push_back(p.total);
        if (p.gap > 0) gap.push_back(p.gap);
    }
    QStringList r;
    r << QStringLiteral("Last %1 pictures, ms:").arg(ps.size()) << ""
      << "| | mean | sd | median | 99 % | max |" << "|---|---:|---:|---:|---:|---:|";
    auto row = [&](const char* name, const std::vector<double>& v) {
        const Spread s = spread(v);
        r << QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 |").arg(name).arg(s.mean, 0, 'f', 2).arg(s.sd, 0, 'f', 2)
                 .arg(s.p50, 0, 'f', 2).arg(s.p99, 0, 'f', 2).arg(s.max, 0, 'f', 2);
    };
    row("capture → pacer due", due);
    row("due → renderer (or capture → renderer)", handed);
    row("renderer → drawing starts", draw);
    row("capture → drawing (total)", total);
    row("gap between drawings", gap);
    r << "" << QStringLiteral("Pacing repair: %1 · hold %2 ms · share repaired %3 %")
                   .arg(s_.pacingRepair ? "on" : "off").arg(engine_.pacingHoldMs(), 0, 'f', 1)
                   .arg(std::max(0.0, engine_.pacingRepairShare()) * 100.0, 0, 'f', 0);
    return r.join('\n');
}

QString PlayerBridge::saveReport(const QString& note) {
    updateOverlay();
    QString md;
    QTextStream o(&md);
    const QDateTime now = QDateTime::currentDateTime();
    o << "# VeyAmoox report\n\n";
    o << "- **Build:** " << buildInfo() << "\n";
    o << "- **Time:** " << now.toString(Qt::ISODate) << " · language " << lang_ << "\n";
    if (!note.trimmed().isEmpty()) o << "\n## What happened\n\n" << note.trimmed() << "\n";

    o << "\n## System\n\n```\n" << diag::systemInfo() << "\n```\n";

    o << "\n## Graphics\n\n";
    veyamoox::VkContext* ctx = liveVk_ ? liveVk_->context() : nullptr;
    o << "- **Vulkan device used by VeyAmoox:** " << vulkanDriver(ctx) << "\n";
    o << "- **Live path:** " << (liveVulkanActive() ? "active" : "not active") << "\n";
    QString vki = diag::tool("vulkaninfo", {"--summary"}, 6000, 400);
    if (const int a = vki.indexOf("Instance Extensions"), b = vki.indexOf("Instance Layers"); a >= 0 && b > a) vki.remove(a, b - a);
    o << "\n<details><summary>vulkaninfo --summary</summary>\n\n```\n" << vki
      << "\n```\n</details>\n";
    o << "\n<details><summary>vainfo (video decode / encode on the GPU)</summary>\n\n```\n" << diag::tool("vainfo", {}, 6000, 80)
      << "\n```\n</details>\n";

    o << "\n## Displays\n\n";
    for (QScreen* sc : QGuiApplication::screens())
        o << "- " << sc->name() << " · " << sc->manufacturer() << " " << sc->model() << " · " << sc->size().width() << "×"
          << sc->size().height() << " @ " << QString::number(sc->refreshRate(), 'f', 2) << " Hz · scale "
          << sc->devicePixelRatio() << (sc == QGuiApplication::primaryScreen() ? " · primary" : "") << "\n";
    o << "- VRR on the desktop: " << (desktopVrr_ ? "on" : "off") << (vrrScreens_.isEmpty() ? "" : " (" + vrrScreens_ + ")") << "\n";
    o << "- HDR output: " << (hdrOutputActive() ? "on" : "off") << "\n";

    o << "\n## Source and settings\n\n```\n" << perfReport() << "\n```\n";

    o << "\n## Capture cards\n\n";
    const auto devices = veyamoox::listCaptureDevices();
    if (devices.empty()) o << "None found.\n";
    for (const auto& d : devices) {
        o << "- **" << QString::fromStdString(d.name) << "** (" << QString::fromStdString(d.path) << ")";
        if (engine_.isLive() && QString::fromStdString(d.path) == curDevice_) o << " · in use";
        o << "\n";
        int n = 0;
        for (const auto& m : veyamoox::listCaptureModes(d.path)) {
            if (++n > 40) { o << "  - …\n"; break; }
            o << "  - " << QString::fromStdString(m.label) << "\n";
        }
    }

    o << "\n## Frame timing\n\n" << paceSummary() << "\n";


    o << "\n## Sound\n\n```\n" << diag::tool("pactl", {"info"}, 3000, 30) << "\n```\n";

    o << "\n## Lossless Scaling\n\n";
    o << "- State: " << lsfgState() << "\n";
    o << "- Lossless Scaling folder: " << (lsfg_.installDir.isEmpty() ? "not found" : lsfg_.installDir) << "\n";
    o << "- lsfg-vk.dll: " << (lsfg_.dllPath.isEmpty() ? "not found" : lsfg_.dllPath) << " · Lossless.dll: "
      << (lsfg_.losslessDll.isEmpty() ? "not found" : lsfg_.losslessDll) << "\n";
    o << "- Layer: " << (lsfg_.layerManifest.isEmpty() ? "not found" : lsfg_.layerManifest) << (lsfg_.layerV2 ? " (lsfg-vk 2)" : "") << "\n";
    {
        bool loaded = false;
        const QString sum = lsfg::logSummary(&loaded);
        o << "- lsfg-vk log: " << (loaded ? sum : QStringLiteral("not loaded in this run")) << "\n";
        const QString cfg = diag::readText(lsfg::configPath(), 8192);
        if (!cfg.isEmpty()) o << "\n<details><summary>VeyAmoox's lsfg-vk profile</summary>\n\n```toml\n" << cfg << "\n```\n</details>\n";
    }

    o << "\n## All settings\n\n<details><summary>" << QSettings().fileName() << " (secrets hidden)</summary>\n\n```\n";
    {
        QSettings q;
        for (const QString& k : q.allKeys())
            o << k << " = " << (diag::secretKey(k) ? QStringLiteral("(hidden)") : q.value(k).toString()) << "\n";
    }
    o << "```\n</details>\n";

    const QStringList crashes = diag::crashFiles();
    if (!crashes.isEmpty()) {
        o << "\n## Crashes\n\n";
        for (int i = 0; i < std::min<int>(3, crashes.size()); ++i)
            o << "### " << QFileInfo(crashes[i]).fileName() << " (" << QFileInfo(crashes[i]).lastModified().toString(Qt::ISODate)
              << ")\n\n```\n" << diag::readText(crashes[i], 32 * 1024) << "\n```\n";
    }

    // the end of a file's text (the last maxLines lines of its last 256 KiB), with anything secret-looking hidden
    auto tailOf = [](const QString& path, int maxLines) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return QStringList();
        const qint64 n = std::min<qint64>(f.size(), 256 * 1024);
        f.seek(f.size() - n);
        QStringList lines = QString::fromUtf8(f.readAll()).split('\n');
        if (n < f.size() && !lines.isEmpty()) lines.removeFirst();   // (a cut line)
        while (!lines.isEmpty() && lines.last().trimmed().isEmpty()) lines.removeLast();
        if (lines.size() > maxLines) lines = lines.mid(lines.size() - maxLines);
        static const QRegularExpression secret(
            QStringLiteral(R"((token|key|auth\w*|secret|password|cookie|session_?id|jwt|bearer)(["']?\s*[:=]\s*["']?)[^\s"',;&]+)"),
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression query(QStringLiteral(R"((https?://[^\s?"']+)\?[^\s"']*)"));
        static const QRegularExpression longId(QStringLiteral(R"(\b[A-Za-z0-9_\-+/=]{40,}\b)"));
        for (QString& l : lines) {
            l.replace(secret, QStringLiteral("\\1\\2(hidden)"));
            l.replace(query, QStringLiteral("\\1?(hidden)"));
            l.replace(longId, QStringLiteral("(hidden)"));
        }
        return lines;
    };
    // the run that crashed last: its own log's end (the report is usually made in the next run)
    if (!crashes.isEmpty()) {
        const QString head = diag::readText(crashes.first(), 2048);
        const int at = head.indexOf(QStringLiteral("\nlog: "));
        const QString crashedLog = at < 0 ? QString() : head.mid(at + 6).section('\n', 0, 0).trimmed();
        if (!crashedLog.isEmpty() && crashedLog != diag::logFile() && QFileInfo::exists(crashedLog))
            o << "\n<details><summary>The crashed run's log (" << QFileInfo(crashedLog).fileName() << ", newest 300 lines)</summary>\n\n```\n"
              << tailOf(crashedLog, 300).join('\n') << "\n```\n</details>\n";
    }
    {
        // the per-picture timing lines (VEYAMOOX_DEBUG_PACE, LiveVulkan) would fill the whole
        // section: left out here (they stay in the log file), counted
        QStringList kept;
        int dropped = 0;
        bool droppedLast = false;
        static const QRegularExpression stamp(QStringLiteral(R"(^\d\d:\d\d:\d\d\.\d\d\d )"));
        // the log file itself (the in-memory copy holds only the newest 3000 lines, which the timing lines fill)
        QStringList source;
        {
            QFile lf(diag::logFile());
            if (!diag::logFile().isEmpty() && lf.open(QIODevice::ReadOnly)) {
                const qint64 n = std::min<qint64>(lf.size(), 16 * 1024 * 1024);
                lf.seek(lf.size() - n);
                source = QString::fromUtf8(lf.readAll()).split('\n');
                if (n < lf.size() && !source.isEmpty()) source.removeFirst();
            }
            if (source.isEmpty()) source = diag::recentLog(3000);
        }
        for (const QString& l : std::as_const(source)) {
            const bool stamped = stamp.match(l).hasMatch();
            const bool noisy = stamped ? (l.contains(QLatin1String("] pace: ")) || l.contains(QLatin1String("] timing: ")) ||
                                          l.contains(QLatin1String("] LiveVulkan: ")))
                                       : droppedLast;
            if (stamped) droppedLast = noisy;
            if (noisy) { ++dropped; continue; }
            kept << l;
        }
        if (kept.size() > 800) kept = kept.mid(kept.size() - 800);
        o << "\n## Log (newest " << kept.size() << " lines";
        if (dropped) o << ", " << dropped << " timing lines left out";
        o << ")\n\n<details><summary>log</summary>\n\n```\n" << kept.join('\n') << "\n```\n</details>\n";
    }
    if (!diag::logFile().isEmpty()) o << "\nFull log of this run: `" << diag::logFile() << "`\n";
    o.flush();

    const QString path = reportDir() + "/veyamoox-report-" + now.toString("yyyyMMdd-HHmmss") + ".md";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(md.toUtf8()) < 0) {
        showNotice(L("Could not write the report", "Kunne ikke skrive rapporten"));
        return {};
    }
    f.close();
    showNotice(L("Report saved: %1", "Rapport gemt: %1").arg(QFileInfo(path).fileName()));
    return path;
}
