#include "CardName.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace veyamoox::card {

namespace {
// only the capture node of a card (index 0), not its metadata node
bool isCaptureNode(const QString& dev) {
    QFile f("/sys/class/video4linux/" + QFileInfo(dev).fileName() + "/index");
    return !f.open(QIODevice::ReadOnly) || f.readAll().trimmed() == "0";
}
} // namespace

QString cardName(const QString& devicePath) {
    QFile f("/sys/class/video4linux/" + QFileInfo(QFileInfo(devicePath).canonicalFilePath()).fileName() + "/name");
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).trimmed() : QString();
}

QString findDeviceByName(const QString& name) {
    if (name.isEmpty()) return {};
    QStringList devs = QDir("/dev").entryList({"video*"}, QDir::System);
    std::sort(devs.begin(), devs.end(), [](const QString& a, const QString& b) { return a.mid(5).toInt() < b.mid(5).toInt(); });
    for (const QString& d : devs) {
        const QString p = "/dev/" + d;
        if (isCaptureNode(p) && cardName(p) == name) return p;
    }
    return {};
}

} // namespace veyamoox::card
