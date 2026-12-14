#pragma once

#include <loom_ai/session.hpp>
#include <QHash>
#include <QPointer>
#include <QWidget>
#include <optional>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QVariantAnimation;
class QDialog;

namespace loom::chat {
namespace pr = plugin_runtime;
namespace ports = loom_ai::ports;
using Models = pr::ServiceRef<ports::ModelSettingsPort>;
using Sessions = pr::ServiceRef<ports::SessionPort>;
using Scheduler = std::shared_ptr<pr::IScheduler>;

class Sidebar;
class Transcript;

class Workbench final : public QWidget {
public:
    Workbench(Sessions sessions, Models models, Scheduler scheduler);
    ~Workbench() override;
    bool connected() const { return !!subscription_; }

protected:
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void changeEvent(QEvent*) override;

private:
    void buildComposer();
    void applyTheme();
    void layoutContent();
    void setSidebar(bool open, bool animate = true);
    void openSettings();
    void refreshModel();
    void command(ports::SessionCommand command);
    void render(const ports::SessionSnapshot& snapshot);
    void showError(const QString& reason);
    void send();
    void stop();
    void updateActions();

    Sessions sessions_;
    Models models_;
    Scheduler scheduler_;
    std::unique_ptr<ports::SessionSubscription> subscription_;
    ports::ModelRoute route_;
    std::optional<quint64> revision_;
    QString selected_, activeRun_;
    QHash<QString, QString> drafts_;
    bool archived_ = false, submitting_ = false, stopping_ = false;
    bool entered_ = false, open_ = false;
    qreal progress_ = 0;
    std::optional<bool> dark_;
    Sidebar* sidebar_ = nullptr;
    QPushButton* toggle_ = nullptr;
    QWidget* column_ = nullptr;
    Transcript* transcript_ = nullptr;
    QFrame* composer_ = nullptr;
    QPlainTextEdit* editor_ = nullptr;
    QLabel* error_ = nullptr;
    QPushButton *model_ = nullptr, *send_ = nullptr, *stop_ = nullptr;
    QPointer<QDialog> settings_;
    QVariantAnimation* slide_ = nullptr;
};
} // namespace loom::chat
