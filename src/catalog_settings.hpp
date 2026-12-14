#pragma once
#include "catalog_order.hpp"
#include <QSet>

namespace loom::chat {
struct CatalogSettings {
    enum class Layout { Flat, Workspace, Tree };
    Layout layout = Layout::Workspace;
    QSet<QString> collapsed;
    SessionCatalogOrder order;
    bool indexedHistorySearch = false;
    static CatalogSettings read(const QString& profile, const QString& history);
    bool save(const QString& profile, const QString& history) const;
    static bool remove(const QString& profile);
};
} // namespace loom::chat
