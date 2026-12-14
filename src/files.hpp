#pragma once
#include "workbench.hpp"
#include <loom_ai/workspace_browser.hpp>

namespace loom::chat {
using Directories = std::optional<pr::ServiceRef<ports::WorkspaceFilesPort>>;
// Files owns the supplied widget. It must be destroyed before the parent QWidget.
class Files final : public QObject {
public:
    explicit Files(Workbench* owner);
    ~Files() override;
    void mount(ports::WorkspaceBrowserPort& source, pr::CancellationToken lifetime, Directories directories = {});
    void detach();
    void render(const ports::SessionSnapshot& state);
    int arrange(int width, int height);
    void hidePanel();
    void reveal(const ports::WorkspaceBrowserTarget& target, const QString& query);
    void showPanel() { if (!open()) toggle(); }
    void requestDirectories(quint64 epoch, const QString& directory);
    void cancelDirectories();
    bool hasDirectories() const { return directories_.has_value(); }
    QString directory() const { return open() ? directory_ : QString{}; }
    bool available() const { return panel_ && !lifetime_.isCancellationRequested(); }
    bool open() const { return available() && !panel_->widget().isHidden(); }
    const ports::WorkspaceBrowserScope& scope() const { return scope_; }

protected:
    bool eventFilter(QObject*, QEvent*) override;

private:
    void toggle();
    Workbench* owner_;
    QPushButton* toggle_;
    pr::CancellationToken lifetime_;
    Directories directories_;
    pr::CancellationSource listing_;
    QString sessionId_, directory_;
    QVector<ports::SessionWorkspace> spaces_;
    ports::WorkspaceBrowserScope scope_;
    std::unique_ptr<ports::WorkspaceBrowserPanel> panel_;
};

// The provider and the Start widget may be created or retired in either order.
class FilesConnection {
public:
    using Browser = pr::ServiceRef<ports::WorkspaceBrowserPort>;
    void bind(Files* view);
    void attach(Browser source, pr::CancellationToken lifetime, Directories directories = {});
    void detach();
private:
    void mount();
    QPointer<Files> view_;
    std::optional<Browser> source_;
    Directories directories_;
    pr::CancellationToken lifetime_;
};
} // namespace loom::chat
