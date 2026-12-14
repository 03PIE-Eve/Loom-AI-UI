#pragma once

#include <loom_ai/session.hpp>
#include <QByteArray>
#include <QHash>
#include <QStringList>

namespace loom::chat {

// Manual sequences include all registered sessions, including those hidden by the current filters.
class SessionCatalogOrder final {
public:
    static SessionCatalogOrder fromSettings(const QByteArray& value);
    QByteArray settings() const;
    bool manual() const noexcept { return manual_; }
    QString mode() const;
    void startManual(const QVector<loom_ai::ports::SessionRow>& catalog);
    bool reconcile(const QVector<loom_ai::ports::SessionRow>& catalog);
    QVector<loom_ai::ports::SessionRow> visibleOrder(const QVector<loom_ai::ports::SessionRow>& visible, bool flat) const;
    bool move(const QVector<loom_ai::ports::SessionRow>& visible, bool flat,
              const QString& source, const QString& target, bool before);
    bool promotePinned(const QString& id);

private:
    bool manual_ = false;
    QStringList flat_;
    QHash<QString, QStringList> groups_;
};

}
