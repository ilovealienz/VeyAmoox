// VeyAmoox for Linux: what to start for a restart of VeyAmoox.
#pragma once
#include <QCoreApplication>
#include <QString>

namespace veyamoox::sandbox {

// Inside an AppImage the binary lives in a temporary mount that vanishes on exit: the AppImage itself. Elsewhere the
// binary (a Nix wrapper's environment is inherited, so its inner binary can be started directly).
inline QString relaunchTarget() {
    return qEnvironmentVariableIsSet("APPIMAGE") ? qEnvironmentVariable("APPIMAGE") : QCoreApplication::applicationFilePath();
}

} // namespace veyamoox::sandbox
