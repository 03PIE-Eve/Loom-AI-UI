#include "workbench.hpp"
#include "presentation.hpp"
#include <QMenu>

namespace loom::chat {
using ports::AutoCompactionSessionPort;
using ports::AutoCompactionState;
using ports::ModelRoute;

void Workbench::invalidateAutoCompaction()
{
    ++compactionGeneration_;
    if (compactionConsent_) compactionConsent_->reject();
}

void Workbench::bindAutoCompaction(AutoCompaction source)
{
    invalidateAutoCompaction();
    compactionSaving_ = 0;
    autoCompaction_ = std::move(source);
}

AutoCompactionState Workbench::autoCompactionState(const ModelRoute& route) const
{
    AutoCompactionState state;
    if (!autoCompaction_ || !autoCompaction_->withService([&](AutoCompactionSessionPort& service) {
            state = service.autoCompaction(route);
        }).hasValue()) return {};
    return state;
}

bool Workbench::matchesAutoCompaction(const AutoCompactionState& reviewed, const ModelRoute& route) const
{
    const auto current = autoCompactionState(route);
    return current.historyId == reviewed.historyId && current.enabled == reviewed.enabled &&
           current.supported == reviewed.supported;
}

void Workbench::addAutoCompaction(QMenu* menu)
{
    if (!autoCompaction_) return;
    const auto state = autoCompactionState(route_);
    auto* action = menu->addAction(tr("自动压缩长对话"));
    action->setObjectName("LoomAiAutoCompaction");
    action->setCheckable(true);
    action->setChecked(state.enabled);
    action->setEnabled(!compactionSaving_ && !compactionConsent_ && !state.historyId.isEmpty() &&
                       (state.enabled || state.supported));
    action->setToolTip(state.supported ? tr("按当前模型与端点计量直接问答，必要时生成摘要") :
                       tr("请启用压缩插件并使用本机 vLLM 标准聊天端点"));
    connect(action, &QAction::triggered, this,
            [this, state, route = route_, generation = compactionGeneration_](bool enable) {
        if (!isVisible() || generation != compactionGeneration_ || !autoCompaction_ ||
            compactionSaving_ || compactionConsent_ || state.enabled == enable) return;
        if (!enable) { setAutoCompaction(state, route, false); return; }
        if (!state.supported || !routeCurrent(route) || !matchesAutoCompaction(state, route)) {
            showError(tr("历史库、模型或压缩设置已变化，请重新打开会话设置。"));
            return;
        }
        const auto text = tr("仅适用于当前历史库中使用以下模型和端点的直接问答。\n\n"
                             "模型  %1\n端点  %2\n\n"
                             "允许同一服务通过 /tokenize 计量获准的历史问答文字、本轮问题和本轮已批准的附件。"
                             "接近上下文上限时，会额外调用该模型，将较早的问答和已有摘要合并成新摘要。"
                             "旧附件原件留在本机。\n\n"
                             "本次启动期间重新保存模型设置会撤销授权。关闭自动压缩后仍可手动生成摘要。")
                              .arg(route.model, route.endpoint);
        auto* dialog = confirmation(this, tr("开启自动压缩？"), text, tr("开启自动压缩"));
        dialog->setObjectName("LoomAiAutoCompactionConsent");
        compactionConsent_ = dialog;
        connect(dialog, &QDialog::finished, this, [this, dialog, generation, state, route](int decision) {
            if (dialog != compactionConsent_) return;
            compactionConsent_.clear();
            if (decision == QDialog::Accepted && generation == compactionGeneration_ && isVisible())
                setAutoCompaction(state, route, true);
        });
        dialog->open();
    });
}

void Workbench::setAutoCompaction(AutoCompactionState current, ModelRoute route, bool enabled)
{
    if (!autoCompaction_ || compactionSaving_ || current.historyId.isEmpty() || (enabled && !current.supported) ||
        !routeCurrent(route) || !matchesAutoCompaction(current, route)) {
        showError(tr("历史库、模型或压缩设置已变化，请重新打开会话设置。"));
        return;
    }
    const auto generation = ++compactionGeneration_;
    compactionSaving_ = generation;
    showError({});
    autoCompaction_->invoke([history = current.historyId, route, enabled](AutoCompactionSessionPort& service) {
        return service.setAutoCompaction(history, route, enabled);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), generation](const pr::Result<void>& result) {
        if (!view || view->compactionSaving_ != generation) return;
        view->compactionSaving_ = 0;
        if (view->compactionGeneration_ != generation) return;
        if (!result.hasValue()) view->showError(QString::fromStdString(result.error().message));
    });
}
} // namespace loom::chat
