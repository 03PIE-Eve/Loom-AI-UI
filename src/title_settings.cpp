#include "workbench.hpp"
#include "presentation.hpp"
#include <QMenu>

namespace loom::chat {
void Workbench::bindTitles(Titles source)
{
    ++titleGeneration_;
    if (titleApproval_) titleApproval_->reject();
    titles_ = std::move(source);
    titlePending_ = false;
}

void Workbench::addSessionSettings(QMenu* menu)
{
    menu->addAction(tr("模型设置…"), this, &Workbench::openSettings);
    addAutoCompaction(menu);
    if (!titles_) return;
    bool enabled = false;
    const auto read = titles_->withService([&](ports::TitleSessionPort& port) { enabled = port.autoTitle(); });
    if (!read.hasValue()) return;
    auto* action = menu->addAction(tr("自动生成会话标题"));
    action->setObjectName("LoomAiAutoTitle");
    action->setCheckable(true);
    action->setChecked(enabled);
    action->setEnabled(!titlePending_);
    connect(action, &QAction::triggered, this, [this, generation = titleGeneration_](bool enable) {
        if (!titles_ || generation != titleGeneration_ || titlePending_ || titleApproval_) return;
        if (!enable) { setAutoTitle(false); return; }
        auto* dialog = confirmation(this, tr("开启自动标题？"),
            tr("每个新会话首次直接问答完成后，会将首个问题再发送给该轮模型，用于生成会话标题。"
               "这会额外调用一次模型。可随时在会话设置关闭。"), tr("开启自动标题"));
        titleApproval_ = dialog;
        dialog->setObjectName("LoomAiTitleConsent");
        connect(dialog, &QDialog::accepted, this, [this, generation] {
            if (generation == titleGeneration_) setAutoTitle(true);
        });
        dialog->open();
    });
}

void Workbench::setAutoTitle(bool enabled)
{
    if (!titles_ || titlePending_) return;
    titlePending_ = true;
    titles_->invoke([enabled](ports::TitleSessionPort& service) {
        return service.setAutoTitle(enabled);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), generation = titleGeneration_](const pr::Result<void>& result) {
        if (!view || view->titleGeneration_ != generation) return;
        view->titlePending_ = false;
        if (!result.hasValue()) view->showError(QString::fromStdString(result.error().message));
    });
}
} // namespace loom::chat
