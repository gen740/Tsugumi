#pragma once

#include <QDir>
#include <QPainterPath>
#include <QVariantMap>

namespace tsugumi::qt {

// Reads a single canvas. Loading a folder never starts the host or writes it.
auto ReadOutline(const QDir& folder, const QVariantMap& graph) -> QVariantList;
auto ReadLibrary(const QDir& folder) -> QVariantList;
auto ReadWorkflow(const QDir& folder, QList<QPainterPath>& routes)
    -> QVariantMap;
auto ChildFolder(const QDir& folder, const QString& id) -> QDir;

}  // namespace tsugumi::qt
