#include "MapSavePreferences.h"
#include "../QtCommon/MapBackupPaths.h"

#include <QSettings>

namespace War3Map::QtProject {

Result<InPlaceSaveOptions> ReadMapInPlaceSaveOptions() {
    const QSettings settings;
    return ReadMapInPlaceSaveOptions(settings, QtCommon::MapLibraryRoot());
}

Result<InPlaceSaveOptions> ReadMapInPlaceSaveOptions(
    const QSettings& settings, const QString& mapLibraryRoot) {
    return QtCommon::ReadMapInPlaceSaveOptions(settings, mapLibraryRoot);
}

} // namespace War3Map::QtProject
