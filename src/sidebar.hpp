#pragma once
#include "workbench.hpp"
#include <QFrame>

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
private:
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
    bool archived_ = false;
    QLineEdit* search_ = nullptr;
    QListWidget* list_ = nullptr;
    QTimer* debounce_ = nullptr;
    QPushButton* menu_ = nullptr;
};
} // namespace loom::chat
