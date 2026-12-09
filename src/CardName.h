// Capture cards by name, so the last card is found again when its /dev/videoN number changes.
#pragma once
#include <QString>

namespace veyamoox::card {

QString cardName(const QString& devicePath);       // V4L2 card name from sysfs ("Live Gamer Ultra 2.1")
QString findDeviceByName(const QString& name);     // /dev/videoN of the first capture node with that name

} // namespace veyamoox::card
