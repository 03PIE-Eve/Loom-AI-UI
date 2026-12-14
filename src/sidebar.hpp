#pragma once
#include "workbench.hpp"
#include <QFrame>
#include <QSet>

class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QTimer;

namespace loom::chat {
class Sidebar final : public QFrame {
public:
    using Action = ports::SessionAction;
    Sidebar(QWidget* parent, std::function<void(ports::SessionCommand)> dispatch,
            std::function<void()> settings);
    void render(const ports::SessionSnapshot& state);
    void focusSearch();
    void createSession();
    void createWorkspace();
    QString query() const;
    void resetCatalog();
private:
    enum class Layout { Flat, Workspace, Tree };
    void setManual(bool manual);
    void sortSessions(const QString& source, const QString& target, bool before);
    void activate(QListWidgetItem* item);
    void populate();
    void contextMenu(const ports::SessionRow& row, QPoint global);
    void manage();
    void nameDialog(Action action, const QString& caption, const QString& id, const QString& current);
    void chooseDirectory();
    std::function<void(ports::SessionCommand)> dispatch_;
    std::function<void()> settings_;
    QVector<ports::SessionRow> rows_;
    QVector<ports::SessionWorkspace> workspaces_;
    QString selected_, workspace_;
    Layout mode_ = Layout::Workspace;
    QSet<QString> collapsed_;
    QStringList order_;
    std::optional<QString> filter_;
    bool manual_ = false;
    bool archived_ = false;
    QLineEdit* search_ = nullptr;
    QListWidget* list_ = nullptr;
    QTimer* debounce_ = nullptr;
    QPushButton* menu_ = nullptr;
};
} // namespace loom::chat
