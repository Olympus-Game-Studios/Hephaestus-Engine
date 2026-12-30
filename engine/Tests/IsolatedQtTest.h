#pragma once

#include "Core/AppPaths.h"

#include <QDir>
#include <QtGlobal>

// Call from a Qt test before its QApplication exists (static void initMain()). QSettings of the code under test then go
// to a scratch place, and the test stops if they cannot, so it never touches the developer's own editor settings.
inline void RequireIsolatedUserData()
{
    if (qEnvironmentVariableIsEmpty("HEPHAESTUS_USER_DATA_ROOT")) {
        qputenv("HEPHAESTUS_USER_DATA_ROOT", QDir::temp().filePath(QStringLiteral("HephaestusTests")).toUtf8());
    }
    std::string error;
    if (!Hephaestus::IsolateUserData(error)) qFatal("%s", error.c_str());
}
