#pragma once
#include "workbench.hpp"
#include <loom_ai/workspace_browser.hpp>

namespace loom::chat {
// Files owns the supplied widget. It must be destroyed before the parent QWidget.
class Files final : public QObject {
public:
    explicit Files(Workbench* owner);
    ~Files() override;
    void mount(ports::WorkspaceBrowserPort& source, pr::CancellationToken lifetime);
    void detach();
    void render(const ports::SessionSnapshot& state);
    int arrange(int width, int height);
    void hidePanel();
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
    QString sessionId_;
    QVector<ports::SessionWorkspace> spaces_;
    ports::WorkspaceBrowserScope scope_;
    std::unique_ptr<ports::WorkspaceBrowserPanel> panel_;
};

// The provider and the Start widget may be created or retired in either order.
class FilesConnection {
public:
    using Browser = pr::ServiceRef<ports::WorkspaceBrowserPort>;
    void bind(Files* view);
    void attach(Browser source, pr::CancellationToken lifetime);
    void detach();
private:
    void mount();
    QPointer<Files> view_;
    std::optional<Browser> source_;
    pr::CancellationToken lifetime_;
};
} // namespace loom::chat
