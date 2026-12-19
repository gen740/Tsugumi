#pragma once

#include <QDir>
#include <QVariantMap>

namespace tsugumi::qt {

// Reads a single canvas. Loading a folder never starts the host or writes it.
auto ReadWorkflow(const QDir& folder) -> QVariantMap;
auto ChildFolder(const QDir& folder, const QString& id) -> QDir;

}  // namespace tsugumi::qt
