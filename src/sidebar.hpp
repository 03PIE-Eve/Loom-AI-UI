#pragma once
#include "workbench.hpp"
#include "catalog_settings.hpp"
#include <QFrame>
#include <QSet>

class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QTimer;

namespace loom::chat {
class HistorySearchDialog;
class Sidebar final : public QFrame {
public:
    using Action = ports::SessionAction;
    using RevealHit = std::function<void(const ports::HistoryHit&, const QString&)>;
    void bindHistorySearch(HistorySearch source, Scheduler scheduler, RevealHit reveal);
    Sidebar(QWidget* parent, std::function<void(ports::SessionCommand)> dispatch,
            std::function<void(QMenu*)> settings, const QString& profile = {});
    void render(const ports::SessionSnapshot& state);
    void focusSearch();
    void createSession();
    void createWorkspace();
    QString query() const;
    void resetCatalog();
    void setCatalog(const QString& historyId, const QVector<ports::SessionRow>& catalog);
private:
    using Layout = CatalogSettings::Layout;
    bool saveCatalog();
    void openHistorySearch();
    void refreshHistorySearch();
    void setManual(bool manual);
    void sortSessions(const QString& source, const QString& target, bool before);
    void activate(QListWidgetItem* item);
    void populate();
    void contextMenu(const ports::SessionRow& row, QPoint global);
    void manage();
    void nameDialog(Action action, const QString& caption, const QString& id, const QString& current);
    void chooseDirectory();
    std::function<void(ports::SessionCommand)> dispatch_;
    std::function<void(QMenu*)> settings_;
    QVector<ports::SessionRow> rows_;
    QVector<ports::SessionWorkspace> workspaces_;
    QString selected_, workspace_, history_;
    const QString profile_;
    CatalogSettings catalogSettings_;
    QVector<ports::SessionRow> catalog_;
    std::optional<QString> filter_;
    bool archived_ = false;
    QLineEdit* search_ = nullptr;
    QListWidget* list_ = nullptr;
    QTimer* debounce_ = nullptr;
    QPushButton* menu_ = nullptr;
    QPushButton* historyButton_ = nullptr;
    QPointer<HistorySearchDialog> historyDialog_;
    HistorySearch historySearch_;
    Scheduler scheduler_;
    RevealHit reveal_;
};
} // namespace loom::chat
