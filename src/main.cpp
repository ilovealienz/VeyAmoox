#include "LiveVulkan.h"
#include "LowLatency.h"
#include "LosslessScaling.h"
#include "PlayerBridge.h"
#include "Diagnostics.h"
#include <QQuickImageProvider>
#include <QMouseEvent>
#include <QPointingDevice>
#include "VideoItem.h"
#include "VkContext.h"
#include <algorithm>
#include <cmath>
#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QLocale>
#include <QProcess>
#include "Sandbox.h"
#include <cstring>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickGraphicsDevice>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSettings>
#include <QStandardPaths>
#include <QFile>
#include <QTimer>
#include <QElapsedTimer>
#include <QSettings>
#include <QVulkanInstance>
#include <QScreen>
#include <memory>
#include <filesystem>
#include <QObject>
#include <thread>
#include <chrono>
#include <unistd.h>

static QString findShaderDir() {
    const QString env = qEnvironmentVariable("VEYAMOOX_SHADER_DIR");
    if (!env.isEmpty()) return env;
    const QString app = QCoreApplication::applicationDirPath();
    for (const QString& c : {app + "/../share/veyamoox/shaders", app + "/shaders", app + "/../shaders"})
        if (QFileInfo::exists(c + "/ScaleBlit.spv")) return QDir::cleanPath(c);
    return app + "/shaders";
}

// Danish when the language OR the region is Danish (e.g. LANG=en_DK or a Danish LC_TIME also count); English otherwise.

// The low-latency layer next to VeyAmoox (AppImage: share/veyamoox/vklayer; build tree: vklayer)
static QString findLayerDir() {
    const QString app = QCoreApplication::applicationDirPath();
    for (const QString& c : {app + "/../share/veyamoox/vklayer", app + "/vklayer"})
        if (QFileInfo::exists(c + "/VkLayer_veyamoox_low_latency.json")) return QDir::cleanPath(c);
    return {};
}

// Any NVIDIA GPU (PCI vendor 0x10de) in the PC, from sysfs: decided before the Vulkan instance exists
static bool hasNvidiaGpu() {
    const QDir d("/sys/class/drm");
    for (const QString& e : d.entryList({"card*"}, QDir::Dirs | QDir::System)) {
        if (e.contains('-')) continue;   // card0-DP-1 and the like are connectors
        QFile f(d.filePath(e + "/device/vendor"));
        if (f.open(QIODevice::ReadOnly) && f.readAll().trimmed() == "0x10de") return true;
    }
    return false;
}

// Decides how the UI is drawn. Vulkan lets Qt and the video chain share one GPU device (zero-copy capture, no CPU
// compositing). Because a failing graphics backend aborts the process, "auto" first tries it in a child process.
// On a Wayland session whose Vulkan path fails, XWayland is tried before giving up (relaunch with QT_QPA_PLATFORM=xcb).
enum class UiChoice { Software, Vulkan, RelaunchXcb };

static bool probeVulkan(const QString& platform) {
    QProcess probe;
    probe.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (!platform.isEmpty()) env.insert("QT_QPA_PLATFORM", platform);
    env.insert("DISABLE_LSFGVK", "1");      // test the UI backend itself, not an optional frame-generation layer
    env.insert("DISABLE_AFMF", "1"); env.remove("AFMF_ENABLE");
    env.insert("QT_MESSAGE_PATTERN", "UI probe: %{message}");   // (its lines in the log, apart from this process's)
    probe.setProcessEnvironment(env);
    probe.start(QCoreApplication::applicationFilePath(), {"--probe-ui"});
    const bool ok = probe.waitForFinished(20000) && probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0;
    if (!ok) { probe.kill(); probe.waitForFinished(2000); }
    return ok;
}

static UiChoice chooseUi(const QStringList& args, bool probing) {
    const QString env = qEnvironmentVariable("VEYAMOOX_UI").toLower();
    if (env == "software") return UiChoice::Software;
    if (env == "vulkan" || probing) return UiChoice::Vulkan;
    QSettings q;
    const QString platform = QGuiApplication::platformName();
    // On Wayland, XWayland is the tested, stable path (Lossless Scaling pacing, resizing). Native Wayland is used only
    // for HDR output, which XWayland cannot do.
    const bool native = q.value("enh/hdrOut", false).toBool() && qEnvironmentVariable("VEYAMOOX_HDR_OUT") != "0";
    const QString key = "ui/backend/" + platform + "/" + QCoreApplication::applicationVersion() + (native ? "/native" : "");
    if (args.contains("--reset-ui")) q.remove(key);
    QString cached = q.value(key).toString();
    if (cached.isEmpty()) {
        const bool canX = platform == "wayland" && qEnvironmentVariableIsSet("DISPLAY");
        if (!native && canX && probeVulkan("xcb")) cached = "xcb";
        else if (probeVulkan({})) cached = "vulkan";
        else if (canX && probeVulkan("xcb")) cached = "xcb";
        else cached = "software";
        if (cached != "software") q.setValue(key, cached);   // a failed probe is retried at the next start
    }
    if (cached == "vulkan") return UiChoice::Vulkan;
    if (cached == "xcb" && platform == "wayland" && !qEnvironmentVariableIsSet("VEYAMOOX_RELAUNCHED")) return UiChoice::RelaunchXcb;
    return UiChoice::Software;
}

int main(int argc, char** argv) {
    if (!qEnvironmentVariableIsSet("QSG_RENDER_LOOP")) qputenv("QSG_RENDER_LOOP", "threaded");
    // Grey (not sub-pixel/LCD) text antialiasing: sub-pixel text gets coloured fringes when the window is scaled by the
    // compositor, drawn through a layer (HDR output) or captured.
    if (!qEnvironmentVariableIsSet("QSG_DISTANCEFIELD_ANTIALIASING")) qputenv("QSG_DISTANCEFIELD_ANTIALIASING", "gray");
    // Qt 6.4's Wayland plugin loads the Vulkan loader as plain "libvulkan.so", which only exists where the -dev package
    // is installed (not on Bazzite/Fedora Atomic/SteamOS). Without this the native Wayland Vulkan UI fails and VeyAmoox
    // ends up on XWayland (no HDR). The X11 plugin already asks for libvulkan.so.1.
    if (!qEnvironmentVariableIsSet("QT_VULKAN_LIB")) qputenv("QT_VULKAN_LIB", "libvulkan.so.1");
    // libva looks for the host Mesa VAAPI drivers; distros keep them in different places.
    if (!qEnvironmentVariableIsSet("LIBVA_DRIVERS_PATH"))
        qputenv("LIBVA_DRIVERS_PATH", "/run/opengl-driver/lib/dri:/usr/lib64/dri:/usr/lib/x86_64-linux-gnu/dri:/usr/lib/dri:/usr/lib/va");

    QCoreApplication::setOrganizationName("VeyAmoox");
    // a debug build keeps its own settings (~/.config/VeyAmoox/VeyAmoox-Debug.conf)
    QCoreApplication::setApplicationName(veyamoox::diag::kDebugBuild ? "VeyAmoox-Debug" : "VeyAmoox");
    QCoreApplication::setApplicationVersion(veyamoox::diag::buildVersion(VEYAMOOX_VERSION));
    {
        bool helper = false;   // the UI probe: no log file of its own
        for (int i = 1; i < argc; ++i)
            if (std::strcmp(argv[i], "--probe-ui") == 0) helper = true;
        veyamoox::diag::install(!helper);
    }
    // carry the settings of upstream VeyAmux over once (its own file is left untouched)
    {
        const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        const QString now = base + "/VeyAmoox/" + QCoreApplication::applicationName() + ".conf";
        const QString before = base + "/VeyAmux/VeyAmux.conf";
        if (!QFileInfo::exists(now) && QFileInfo::exists(before) && QDir().mkpath(base + "/VeyAmoox") && QFile::copy(before, now)) {
            QSettings q;   // its debug switches under the new prefix
            q.beginGroup("debug/env");
            for (const QString& k : q.childKeys())
                if (k.startsWith("VEYAMUX_")) { q.setValue("VEYAMOOX_" + k.mid(8), q.value(k)); q.remove(k); }
        }
        // the FSR 4 add-on upstream downloaded
        const QString data = QDir::homePath() + "/.local/share";
        if (!QFileInfo::exists(data + "/VeyAmoox/fsr4") && QFileInfo(data + "/VeyAmux/fsr4").isDir()) {
            QDir().mkpath(data + "/VeyAmoox/fsr4");
            QDirIterator it(data + "/VeyAmux/fsr4", QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString f = it.next();
                const QString to = data + "/VeyAmoox/fsr4" + f.mid(data.size() + 13);
                QDir().mkpath(QFileInfo(to).path());
                QFile::copy(f, to);
            }
        }
    }
    // the switches of the Debug tab are environment variables, set here for this run
    {
        QSettings q;
        q.beginGroup("debug/env");
        for (const QString& k : q.childKeys())
            if (k.startsWith("VEYAMOOX_") && !qEnvironmentVariableIsSet(k.toLatin1().constData())) {
                qputenv(k.toLatin1().constData(), q.value(k).toString().toLatin1());
                qInfo("Debug switch: %s=%s", qPrintable(k), qPrintable(q.value(k).toString()));
            }
    }
    // The UI itself is cheap; what matters is latency. VSync is off by default (like Windows' tearing mode), except
    // with Lossless Scaling (below); VEYAMOOX_VSYNC=1 turns it on, =0 keeps it off. VRR mode (frame generation off) presents with vsync, so a VRR display shows
    // each evenly paced picture whole, at the moment it is presented, without tearing.
    bool vrrAtStart = false;
    {
        QSettings q;
        vrrAtStart = q.value("enh/vrr", false).toBool() && q.value("enh/frameGenMode", 7).toInt() == 0;
        if (qEnvironmentVariable("VEYAMOOX_VSYNC") == "1" || vrrAtStart) qunsetenv("QSG_NO_VSYNC");
        else qputenv("QSG_NO_VSYNC", "1");
    }
    // compiled QML is cached per build: packaged builds stamp every file with the same date, so Qt could otherwise
    // reuse the cache of an older version
    if (!qEnvironmentVariableIsSet("QML_DISK_CACHE_PATH")) {
        const QDir base(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/VeyAmoox");
        const QString mine = QStringLiteral("qmlcache-" VEYAMOOX_VERSION "-" VEYAMOOX_GIT_SHA);
        for (const QString& old : base.entryList({"qmlcache*"}, QDir::Dirs | QDir::NoDotAndDotDot))
            if (old != mine) QDir(base.filePath(old)).removeRecursively();
        qputenv("QML_DISK_CACHE_PATH", base.filePath(mine).toLocal8Bit());
    }
    QApplication app(argc, argv);
    QGuiApplication::setApplicationDisplayName(veyamoox::diag::kDebugBuild ? "VeyAmoox Debug" : "VeyAmoox");
    QGuiApplication::setDesktopFileName(QStringLiteral("veyamoox"));

    QString grabPath, capturePath;
    bool startPanel = false, startDialog = false;
    const QStringList args = app.arguments();
    const bool probing = args.contains("--probe-ui");
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == "--panel") startPanel = true;
        else if (args[i] == "--dialog") startDialog = true;
        else if (args[i] == "--capture" && i + 1 < args.size()) capturePath = args[++i];
        else if (args[i] == "--grab" && i + 1 < args.size()) grabPath = args[++i];
    }

    // ---- graphics backend ----
    std::unique_ptr<QVulkanInstance> vkInst;
    QString lowLatencyLayer;   // the low-latency layer's library when it is enabled (NVIDIA Reflex)
    std::unique_ptr<veyamoox::VkContext> vkCtx;
    const UiChoice choice = chooseUi(args, probing);
    if (choice == UiChoice::RelaunchXcb) {
        qputenv("QT_QPA_PLATFORM", "xcb");
        qputenv("VEYAMOOX_RELAUNCHED", "1");
        qInfo("Vulkan UI works through XWayland on this system; relaunching with the X11 backend");
        if (QProcess::startDetached(veyamoox::sandbox::relaunchTarget(), args.mid(1))) return 0;
    }
    bool vulkanUi = choice != UiChoice::Software;

    // ---- Lossless Scaling (lsfg-vk layer): must be decided before the Vulkan instance exists ----
    bool lsfgEnabled = false, lsfgCrashed = false;
    if (!probing) {
        QSettings q;
        const int fgMode = q.value("enh/frameGenMode", 7).toInt();   // default VeyAmoox's own (7); 1/4 (old in-app modes) = Lossless Scaling 2x
        const bool wantLs = fgMode >= 1 && fgMode <= 4 && qEnvironmentVariable("VEYAMOOX_LSFG") != "0";
        // Crash guard: if the previous start with lsfg-vk never reached the "running fine" mark, keep Lossless Scaling
        // off until the user presses "Try again" (otherwise a broken layer would make every start crash).
        if (q.value("lsfg/launching", false).toBool()) {
            q.remove("lsfg/launching");
            q.setValue("lsfg/disabledAfterCrash", true);
        }
        lsfgCrashed = q.value("lsfg/disabledAfterCrash", false).toBool();
        if (wantLs && vulkanUi && !lsfgCrashed) {
            const lsfg::Detection d = lsfg::detect(q.value("lsfg/folder").toString());
            if (d.ready() && d.layerV2) {
                QFile::remove(lsfg::logPath());   // the log the menu shows must be this run's
                const QScreen* scr = QGuiApplication::primaryScreen();
                const int outH = scr ? int(scr->size().height() * scr->devicePixelRatio()) : 1080;
                const int startMult = fgMode == 3 ? 3 : 2;
                lsfg::writeConfig(d, startMult, q.value("lsfg/performance", false).toBool(), lsfg::recommendedFlowScale(outH));
                lsfgEnabled = true;
                qInfo("Lossless Scaling: lsfg-vk enabled for this window (profile %s, config %s)", lsfg::kProfileName,
                      qPrintable(lsfg::configPath()));
                q.setValue("lsfg/launching", true);
                q.sync();
            }
        }
        lsfg::configureEnvironment(lsfgEnabled);
        qputenv("DISABLE_AFMF", "1");   // an installed afmf-linux layer stays off this window
        // Lossless Scaling: VSync on (the window is not shown yet, so Qt's swapchain picks this up). lsfg-vk's extra
        // frames come out evenly only when every present waits for the refresh; without it they arrive unevenly.
        // VEYAMOOX_VSYNC=0 keeps it off anyway.
        if (lsfgEnabled && qEnvironmentVariable("VEYAMOOX_VSYNC") != "0") {
            qunsetenv("QSG_NO_VSYNC");
            qInfo("VSync on for Lossless Scaling");
        }
    }
    const bool hdrOutSetting = !probing && QSettings().value("enh/hdrOut", false).toBool() && qEnvironmentVariable("VEYAMOOX_HDR_OUT") != "0";
    bool hdrOutRequested = hdrOutSetting;
    // HDR10 (PQ, BT.2020, 10 bit) is the common HDR format (KDE, GNOME, gamescope); scRGB (FP16) is the alternative.
    int hdrMode = QSettings().value("enh/hdrMode", 0).toInt() == 1 ? 1 : 0;
    if (qEnvironmentVariable("VEYAMOOX_HDR_MODE") == "scrgb") hdrMode = 1;
    if (qEnvironmentVariable("VEYAMOOX_HDR_MODE") == "hdr10") hdrMode = 0;
    if (vulkanUi) {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
        // NVIDIA Reflex: VeyAmoox's own small layer adds the swapchain latency mode and present IDs (Qt creates the
        // swapchain). Only on a PC with an NVIDIA GPU, not with Lossless Scaling (lsfg-vk presents its own frames).
        // VEYAMOOX_LOW_LATENCY_LAYER=0 leaves it out, =1 loads it on any GPU (a test of the pass-through).
        const QString llEnv = qEnvironmentVariable("VEYAMOOX_LOW_LATENCY_LAYER");
        if (!lsfgEnabled && llEnv != "0" && (hasNvidiaGpu() || llEnv == "1")) {
            const QString dir = findLayerDir();
            if (!dir.isEmpty()) {
                // a relaunch inherits the old value: drop earlier VeyAmoox layer folders (old AppImage mounts) first
                QStringList keep;
                for (const QString& e : qEnvironmentVariable("VK_ADD_LAYER_PATH").split(':', Qt::SkipEmptyParts))
                    if (!e.endsWith("/veyamoox/vklayer") && e != dir) keep << e;
                keep.prepend(dir);
                qputenv("VK_ADD_LAYER_PATH", keep.join(':').toLocal8Bit());
                lowLatencyLayer = dir + "/libVkLayer_veyamoox_low_latency.so";
            }
        }
        vkInst = std::make_unique<QVulkanInstance>();
        // (the layer path must be set before Qt first asks the loader, which it caches)
        {
            QByteArrayList layers;
            if (!lowLatencyLayer.isEmpty()) {
                if (vkInst->supportedLayers().contains(QByteArrayLiteral("VK_LAYER_VEYAMOOX_low_latency")))
                    layers << QByteArrayLiteral("VK_LAYER_VEYAMOOX_low_latency");
                else
                    lowLatencyLayer.clear();
            }
            if (!layers.isEmpty()) vkInst->setLayers(layers);
        }
        vkInst->setApiVersion(QVersionNumber(1, 3));
        QByteArrayList exts;
        if (vkInst->supportedExtensions().contains(QByteArrayLiteral("VK_EXT_debug_utils")))
            exts << QByteArrayLiteral("VK_EXT_debug_utils");   // FidelityFX debug labels
        // HDR display output (experimental, opt-in): ask Qt Quick for an scRGB (FP16, extended linear sRGB) swapchain.
        // Needs the colour-space extension; Qt falls back to a normal swapchain if the display/compositor can't do it.
        if (hdrOutRequested && vkInst->supportedExtensions().contains(QByteArrayLiteral("VK_EXT_swapchain_colorspace"))) {
            exts << QByteArrayLiteral("VK_EXT_swapchain_colorspace");
            qputenv("QSG_RHI_HDR", hdrMode == 1 ? "scrgb" : "hdr10");
        } else {
            hdrOutRequested = false;
        }
        vkInst->setExtensions(exts);
        std::string err;
        if (!vkInst->create()) {
            qWarning("Vulkan UI unavailable (QVulkanInstance); using the software renderer");
            vulkanUi = false;
        } else {
            vkCtx = std::make_unique<veyamoox::VkContext>();
            if (!vkCtx->initShared(vkInst->vkInstance(), err)) {
                qWarning("Vulkan UI unavailable (%s); using the software renderer", err.c_str());
                vkCtx.reset();
                vulkanUi = false;
            }
        }
    }
    if (probing && !vulkanUi) return 4;            // the probe must report failure, not silently fall back
    if (!vulkanUi) {
        vkCtx.reset();
        vkInst.reset();
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    }

    std::unique_ptr<LiveVulkan> live;       // declared before the player/engine so it is destroyed after them
    qmlRegisterType<VideoItem>("VeyAmoox", 1, 0, "VideoItem");
    PlayerBridge player(findShaderDir());
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("player", &player);
    // the touchscreen off (System -> Click and touch): its touches, and the mouse clicks Qt makes from them, go nowhere
    struct TouchFilter : QObject {
        PlayerBridge* p;
        explicit TouchFilter(PlayerBridge* pl) : p(pl) {}
        bool eventFilter(QObject* o, QEvent* e) override {
            if (p->touchEnabled()) return QObject::eventFilter(o, e);
            switch (e->type()) {
            case QEvent::TouchBegin: case QEvent::TouchUpdate: case QEvent::TouchEnd: case QEvent::TouchCancel:
                return true;
            case QEvent::MouseButtonPress: case QEvent::MouseButtonRelease: case QEvent::MouseButtonDblClick: case QEvent::MouseMove: {
                const auto* d = static_cast<QMouseEvent*>(e)->pointingDevice();
                return d && d->type() == QInputDevice::DeviceType::TouchScreen;
            }
            default:
                return QObject::eventFilter(o, e);
            }
        }
    };
    static TouchFilter touchFilter(&player);
    app.installEventFilter(&touchFilter);
    engine.rootContext()->setContextProperty("startPanel", startPanel);
    engine.rootContext()->setContextProperty("startDialog", startDialog);
    // a handheld PC (Steam Deck, ROG Ally, Legion Go, ...): the menu fills the whole window (Main.qml compactMenu)
    const bool handheld = [] {
        if (qEnvironmentVariable("SteamDeck") == "1") return true;   // set by Steam in the Deck's Game Mode
        QFile f("/sys/class/dmi/id/product_name");
        if (!f.open(QIODevice::ReadOnly)) return false;
        const QString n = QString::fromLatin1(f.readAll()).trimmed();
        static const char* names[] = {"Jupiter", "Galileo", "ROG Ally", "RC71L", "RC72L", "Legion Go", "83E1", "83L3",
                                      "AYANEO", "AYA NEO", "ONEXPLAYER", "ONE XPLAYER", "Claw", "G1618", "G1619", "WIN 4", "WIN Mini"};
        for (const char* h : names) if (n.contains(QLatin1String(h), Qt::CaseInsensitive)) return true;
        return false;
    }();
    engine.rootContext()->setContextProperty("handheld", handheld);
    engine.rootContext()->setContextProperty("keepControls", !grabPath.isEmpty());
    // (VEYAMOOX_TEST_MENU=<ms>: the menu opens then - for screenshots)
    engine.rootContext()->setContextProperty("testMenu", qEnvironmentVariableIntValue("VEYAMOOX_TEST_MENU"));
    // (VEYAMOOX_TEST_TAB=<n>[:<y>]: ... on that menu tab, scrolled to y, instead)
    {
        const QStringList tt = qEnvironmentVariable("VEYAMOOX_TEST_TAB").split(':');
        bool ok = false;
        const int tab = tt.value(0).toInt(&ok);
        engine.rootContext()->setContextProperty("testTab", ok ? tab : -1);
        engine.rootContext()->setContextProperty("testScroll", tt.value(1).toInt());
    }
    player.setVrrAtStart(vrrAtStart);
    player.setRunContext(vulkanUi, lsfgEnabled, lsfgCrashed);
    // Test hook: the capture dialog's signal test with sample results (VEYAMOOX_TEST_SIGNALTEST=1, for screenshots)
    if (qEnvironmentVariableIsSet("VEYAMOOX_TEST_SIGNALTEST")) player.sampleSignalTest();
    // Test hook: the Full report written after a few seconds, its path on stdout (VEYAMOOX_TEST_REPORT=1)
    if (qEnvironmentVariableIsSet("VEYAMOOX_TEST_REPORT"))
        QTimer::singleShot(4000, &player, [&player] { std::printf("report: %s\n", qPrintable(player.saveReport("test"))); std::fflush(stdout); });
    engine.load(QUrl("qrc:/qml/Main.qml"));
    if (engine.rootObjects().isEmpty()) return 1;
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (!win) return 1;

    if (vulkanUi) {
        win->setVulkanInstance(vkInst.get());
        win->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceObjects(vkCtx->physical(), vkCtx->device(), int(vkCtx->queueFamily()), 0));
        live = std::make_unique<LiveVulkan>(win, vkCtx.get(), findShaderDir());
        std::string err;
        if (live->init(err)) { player.setLiveVulkan(live.get()); player.setGpuDevice(QString::fromStdString(vkCtx->deviceName())); }
        else { qWarning("Zero-copy live path disabled: %s", err.c_str()); live.reset(); }
        player.setLowLatency(new LowLatency(win, vkCtx.get(), lowLatencyLayer, &player));
    }
    player.setWindow(win);
    player.setHdrOutputState(hdrOutSetting, false);   // until the swapchain test below says otherwise
    player.setHdrModeAtStart(hdrMode);
    player.setHdrOutputXwayland(QGuiApplication::platformName() == "xcb" && qEnvironmentVariableIsSet("WAYLAND_DISPLAY"));
    player.setHdrOutputNoVulkan(!vulkanUi);
    win->setVisible(true);
    // --fullscreen, and always inside gamescope (Steam Game Mode)
    if (args.contains("--fullscreen") || qEnvironmentVariableIsSet("GAMESCOPE_WAYLAND_DISPLAY") || qEnvironmentVariableIsSet("VEYAMOOX_IN_GAMESCOPE"))
        win->showFullScreen();
    if (vulkanUi && hdrOutRequested) {
        // Same test Qt makes before it creates the swapchain: does the window surface offer FP16 + extended sRGB?
        QObject::connect(win, &QQuickWindow::frameSwapped, &player, [&player, win, hdrMode, inst = vkInst.get(), ctx = vkCtx.get()] {
            static bool done = false;
            if (done) return;
            done = true;
            bool ok = false;
            const VkSurfaceKHR surf = QVulkanInstance::surfaceForWindow(win);
            auto getFormats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(inst->getInstanceProcAddr("vkGetPhysicalDeviceSurfaceFormatsKHR"));
            if (surf && getFormats) {
                uint32_t n = 0;
                getFormats(ctx->physical(), surf, &n, nullptr);
                std::vector<VkSurfaceFormatKHR> f(n);
                if (n) getFormats(ctx->physical(), surf, &n, f.data());
                for (const auto& sf : f) {
                    if (hdrMode == 1)
                        ok = ok || (sf.format == VK_FORMAT_R16G16B16A16_SFLOAT && sf.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
                    else
                        ok = ok || ((sf.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || sf.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32)
                                    && sf.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT);
                }
            }
            if (qEnvironmentVariableIsSet("VEYAMOOX_FORCE_HDR_OUT")) ok = true;   // test hook (SDR swapchain, clipped)
            qInfo("HDR output: %s", ok ? (hdrMode == 1 ? "scRGB swapchain available" : "HDR10 swapchain available")
                                       : "the display/compositor offers no HDR swapchain; using SDR");
            QMetaObject::invokeMethod(&player, [&player, ok] { player.setHdrOutputState(true, ok); }, Qt::QueuedConnection);
        }, Qt::DirectConnection);
    }
    if (lsfgEnabled) {
        // Running fine for a few seconds with lsfg-vk loaded: clear the crash guard.
        QTimer::singleShot(8000, &app, [] { QSettings().remove("lsfg/launching"); });
    }

    if (probing) {
        QObject::connect(win, &QQuickWindow::frameSwapped, &app, [] { QTimer::singleShot(150, [] { QCoreApplication::exit(0); }); });
        QTimer::singleShot(12000, &app, [] { QCoreApplication::exit(3); });
        return app.exec();
    }
    // Test hook: feed synthetic raw frames to the zero-copy path (VEYAMOOX_TEST_LIVE=yuyv|uyvy|nv12|p010).
    const QString testLive = qEnvironmentVariable("VEYAMOOX_TEST_LIVE");
    if (!testLive.isEmpty() && live) {
        auto* tick = new QTimer(&app);
        tick->setInterval(16);
        auto counter = std::make_shared<int>(0);
        live->setActive(true);
        QObject::connect(tick, &QTimer::timeout, [&live, counter, testLive] {
            const int W = 640, H = 360, n = (*counter)++;
            veyamoox::RawFrame f;
            f.w = W; f.h = H;
            const int bx = (n * 4) % (W - 80);
            auto yuv = [&](int x, int y, int& Y, int& U, int& V) {
                Y = 16 + x * 219 / W; U = 128; V = 128;
                if (x >= bx && x < bx + 80 && y >= 140 && y < 220) { Y = 81; U = 90; V = 240; }   // red box (BT.601/709 limited)
            };
            if (testLive == "p010") {
                // HDR test picture: top half a PQ grey ramp 0 -> 4000 nits, bottom half four 203-nit (SDR white) patches
                // in grey / BT.2020 red / green / blue, plus a moving 1000-nit box. 10-bit limited range, MSB-aligned.
                auto pq = [](double nits) {
                    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 32, c1 = 3424.0 / 4096, c2 = 2413.0 / 128, c3 = 2392.0 / 128;
                    const double p = std::pow(std::clamp(nits / 10000.0, 0.0, 1.0), m1);
                    return std::pow((c1 + c2 * p) / (1 + c3 * p), m2);
                };
                auto ycc = [&](double r, double g, double b, int& Y, int& U, int& V) {   // linear BT.2020 nits -> codes
                    const double R = pq(r), G = pq(g), B = pq(b);
                    const double y = 0.2627 * R + 0.6780 * G + 0.0593 * B;
                    Y = int(std::lround(64 + 876 * y));
                    U = int(std::lround(512 + 896 * (B - y) / 1.8814));
                    V = int(std::lround(512 + 896 * (R - y) / 1.4746));
                };
                f.fmt = veyamoox::RawFrame::P010; f.stride = W * 2;
                f.data.assign(size_t(W) * H * 3, 0);
                auto put16 = [&](size_t off, int v) { const uint16_t c = uint16_t(std::clamp(v, 0, 1023) << 6); f.data[off] = uint8_t(c); f.data[off + 1] = uint8_t(c >> 8); };
                for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
                    double r, g, b;
                    if (y < H / 2) { const double nits = 4000.0 * std::pow(double(x) / (W - 1), 3.0); r = g = b = nits; }
                    else {
                        const int q = x * 4 / W;
                        r = q == 0 || q == 1 ? 203.0 : 0.0; g = q == 0 || q == 2 ? 203.0 : 0.0; b = q == 0 || q == 3 ? 203.0 : 0.0;
                    }
                    if (x >= bx && x < bx + 80 && y >= 140 && y < 220) r = g = b = 1000.0;
                    int Y, U, V; ycc(r, g, b, Y, U, V);
                    put16(size_t(y) * W * 2 + size_t(x) * 2, Y);
                    if ((x & 1) == 0 && (y & 1) == 0) {
                        const size_t uv = size_t(W) * 2 * H + size_t(y / 2) * W * 2 + size_t(x / 2) * 4;
                        put16(uv, U); put16(uv + 2, V);
                    }
                }
            } else if (testLive == "nv12") {
                f.fmt = veyamoox::RawFrame::NV12; f.stride = W;
                f.data.assign(size_t(W) * H * 3 / 2, 0);
                for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) { int Y, U, V; yuv(x, y, Y, U, V); f.data[size_t(y) * W + x] = uint8_t(Y);
                    if ((x & 1) == 0 && (y & 1) == 0) { f.data[size_t(W) * H + size_t(y / 2) * W + x] = uint8_t(U); f.data[size_t(W) * H + size_t(y / 2) * W + x + 1] = uint8_t(V); } }
            } else {
                const bool uyvy = testLive == "uyvy";
                f.fmt = uyvy ? veyamoox::RawFrame::UYVY : veyamoox::RawFrame::YUYV; f.stride = W * 2;
                f.data.assign(size_t(W) * H * 2, 0);
                for (int y = 0; y < H; ++y) for (int x = 0; x < W; x += 2) {
                    int Y0, U, V, Y1, U1, V1; yuv(x, y, Y0, U, V); yuv(x + 1, y, Y1, U1, V1);
                    uint8_t* p = &f.data[size_t(y) * W * 2 + size_t(x) * 2];
                    if (uyvy) { p[0] = uint8_t(U); p[1] = uint8_t(Y0); p[2] = uint8_t(V); p[3] = uint8_t(Y1); }
                    else { p[0] = uint8_t(Y0); p[1] = uint8_t(U); p[2] = uint8_t(Y1); p[3] = uint8_t(V); }
                }
            }
            live->submit(f);
        });
        tick->start();
    }
    // Test hook: replay + recording + screenshot round trip (VEYAMOOX_TEST_REC=1, or the ms to wait before it starts)
    if (qEnvironmentVariableIsSet("VEYAMOOX_TEST_REC")) {
        const int at = std::max(1500, qEnvironmentVariableIntValue("VEYAMOOX_TEST_REC"));
        QTimer::singleShot(at - 1000, [&] { player.setReplay(true); });
        QTimer::singleShot(at, [&] { player.toggleRecording(); });
        QTimer::singleShot(at + 3000, [&] { player.toggleRecording(); player.saveReplay(); player.screenshot(); });
    }
    // (VEYAMOOX_TEST_LAG=1: the longest the UI thread was busy, every 2 s)
    if (qEnvironmentVariableIsSet("VEYAMOOX_TEST_LAG")) {
        auto* lagT = new QTimer(&app);
        auto last = std::make_shared<QElapsedTimer>(), win = std::make_shared<QElapsedTimer>();
        auto worst = std::make_shared<qint64>(0);
        last->start(); win->start();
        QObject::connect(lagT, &QTimer::timeout, [last, win, worst] {
            *worst = std::max(*worst, last->restart() - 20);
            if (win->elapsed() >= 2000) { qInfo("TEST lag: %lld ms", qlonglong(*worst)); *worst = 0; win->restart(); }
        });
        lagT->start(20);
    }
    // --capture last: the card used last time; with no source given, the last card too
    if (capturePath.isEmpty() && !startDialog && grabPath.isEmpty() && qEnvironmentVariable("VEYAMOOX_NO_AUTOOPEN") != "1") {
        const QString last = player.lastCaptureDevice();
        if (last.startsWith("/dev/")) capturePath = last;
    }
    if (capturePath == "last") capturePath = player.lastCaptureDevice();
    if (!capturePath.isEmpty()) QTimer::singleShot(0, [&] { player.openCaptureAuto(capturePath); });
    if (!grabPath.isEmpty()) {
        // (VEYAMOOX_GRAB_SIZE=1920x1080: the window's size for the picture, for the README's screenshots)
        if (const QString gs = qEnvironmentVariable("VEYAMOOX_GRAB_SIZE"); gs.contains('x'))
            win->resize(gs.section('x', 0, 0).toInt(), gs.section('x', 1).toInt());
        // (VEYAMOOX_GRAB_AT=<ms>: when the picture is taken, 9 s if not set)
        const int grabAt = qEnvironmentVariableIsSet("VEYAMOOX_GRAB_AT") ? qEnvironmentVariableIntValue("VEYAMOOX_GRAB_AT") : 9000;
        QTimer::singleShot(grabAt, [&] {
            win->grabWindow().save(grabPath);
            QCoreApplication::quit();
        });
    }
    // Shutdown watchdog: if tearing down (Vulkan device, implicit layers such as lsfg-vk, audio) hangs, the process
    // would keep the capture card open and block the next start. Settings are already saved at this point.
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&player] {
        player.shutdown();
        std::thread([] { std::this_thread::sleep_for(std::chrono::seconds(4)); _exit(0); }).detach();
    });
    return app.exec();
}
