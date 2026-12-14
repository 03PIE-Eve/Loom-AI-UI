#include "workbench.hpp"
#include "presentation.hpp"
#include "transcript.hpp"
#include <QPlainTextEdit>
#include <QUuid>
#include <QVBoxLayout>

namespace loom::chat {
namespace {
bool sameRoute(const Models& models, const ports::ModelRoute& reviewed)
{
    ports::ModelRoute latest;
    const auto result = models.withService([&](ports::ModelSettingsPort& service) { latest = service.current(); });
    return result.hasValue() && latest.revision == reviewed.revision && latest.model == reviewed.model &&
           latest.endpoint == reviewed.endpoint && latest.imageInputEnabled == reviewed.imageInputEnabled;
}
} // namespace

bool Workbench::RetryPreview::matches(const RetryPreview& other) const
{
    const auto& next = other.offer;
    return prompt == other.prompt && offer.token == next.token && offer.runId == next.runId &&
        offer.sessionId == next.sessionId && offer.model == next.model && offer.endpoint == next.endpoint &&
        offer.presetId == next.presetId && offer.agent == next.agent && offer.image == next.image &&
        offer.attachmentNames == next.attachmentNames && offer.skillChoices == next.skillChoices;
}

void Workbench::resetRetry()
{
    ++retryGeneration_;
    if (retryApproval_ && approval_) approval_->reject();
    retryApproval_.reset();
    if (retryPending_) {
        retryPending_ = false;
        submitting_ = false;
    }
}

void Workbench::bindRetries(Retries source)
{
    resetRetry();
    retries_ = std::move(source);
    updateRetries();
    updateActions();
}

QHash<QString, Workbench::RetryPreview> Workbench::currentRetries() const
{
    if (!retries_ || selected_.isEmpty() || archived_ || !activeRun_.isEmpty() || retryPending_ ||
        route_.model.isEmpty() || route_.endpoint.isEmpty()) return {};
    QVector<ports::RetryOffer> offers;
    if (!retries_->withService([&](ports::RetrySessionPort& service) { offers = service.retries(); }).hasValue()
        || offers.isEmpty()) return {};
    QHash<QString, const ports::SessionTurn*> failed;
    for (const auto& turn : turns_) {
        if (!turn.running && !turn.question && (turn.cancelled || !turn.error.isEmpty()) &&
            !turn.runId.isEmpty() && !turn.prompt.isEmpty()) failed.insert(turn.runId, &turn);
    }
    QHash<QString, RetryPreview> eligible;
    for (auto& offer : offers) {
        const auto* turn = failed.value(offer.runId);
        if (!turn || offer.token.isEmpty() || offer.sessionId != selected_ ||
            offer.model != route_.model || offer.endpoint != route_.endpoint ||
            turn->model != offer.model || turn->endpoint != offer.endpoint ||
            turn->agent != offer.agent || turn->presetId != offer.presetId ||
            (offer.agent && !agentAvailable_) || (offer.image && !route_.imageInputEnabled)) continue;
        if (turn->materialName.isEmpty() ? (offer.image || !offer.attachmentNames.isEmpty()) :
            (offer.attachmentNames.size() != 1 || offer.attachmentNames.first() != turn->materialName)) continue;
        if (offer.presetId == "skill-routing" && offer.skillChoices.isEmpty()) continue;
        eligible.insert(turn->runId, {std::move(offer), turn->prompt});
    }
    return eligible;
}

void Workbench::updateRetries()
{
    const auto offers = currentRetries();
    if (retryApproval_ && approval_ && !retryApproval_->matches(offers.value(retryApproval_->offer.runId)))
        approval_->reject();
    transcript_->updateRetries(QSet<QString>(offers.keyBegin(), offers.keyEnd()));
}

void Workbench::retryTurn(const QString& run)
{
    if (approval_ || submitting_ || !isVisible()) return;
    const auto preview = currentRetries().value(run);
    const auto& offer = preview.offer;
    if (offer.token.isEmpty() || !sameRoute(models_, route_)) {
        refreshModel();
        showError(tr("原任务或模型设置已变化，请重新核对。"));
        return;
    }
    QStringList lines;
    lines << (offer.attachmentNames.isEmpty() ? tr("仅发送原提问，不附加会话历史、当前草稿或本轮新附件。") :
              tr("仅发送原提问和原任务的材料快照，不附加会话历史、当前草稿或本轮新附件。"))
          << QString{} << tr("模型  %1").arg(offer.model) << tr("端点  %1").arg(offer.endpoint)
          << (offer.agent ? tr("模式  Agent") : tr("模式  直接问答"));
    if (!offer.presetId.isEmpty()) {
        auto name = offer.presetId;
        for (const auto& preset : presets_)
            if (preset.id == offer.presetId && !preset.label.isEmpty())
                name = tr("%1（%2）").arg(preset.label, offer.presetId);
        lines << tr("预设  %1").arg(name);
    }
    if (!offer.skillChoices.isEmpty())
        lines << tr("允许自动选择的技能共 %1 项，列表见下方。").arg(offer.skillChoices.size());
    if (!offer.attachmentNames.isEmpty())
        lines << (offer.image ? tr("原图片快照  %1") : tr("原材料快照  %1")).arg(offer.attachmentNames.join("、"));
    lines << QString{} << tr("原提问");
    auto* dialog = confirmation(this, tr("重试原任务"), lines.join('\n'), tr("确认重试"), {}, false, preview.prompt);
    dialog->setObjectName("LoomAiRetryConsent");
    auto* prompt = dialog->findChild<QPlainTextEdit*>("LoomAiConfirmExcerpt");
    prompt->setObjectName("LoomAiRetryPrompt");
    prompt->setAccessibleName(tr("原提问"));
    if (!offer.skillChoices.isEmpty()) {
        auto* skills = new QPlainTextEdit(offer.skillChoices.join('\n'), dialog);
        skills->setObjectName("LoomAiRetrySkills");
        skills->setReadOnly(true);
        skills->setAccessibleName(tr("允许自动选择的技能"));
        skills->setMaximumHeight(95);
        auto* layout = static_cast<QVBoxLayout*>(dialog->layout());
        layout->insertWidget(layout->indexOf(prompt) + 1, skills);
        dialog->resize(dialog->width(), dialog->sizeHint().height());
    }
    retryApproval_ = preview;
    approval_ = dialog;
    showError({});
    connect(dialog, &QDialog::finished, this, [this, dialog, route = route_](int decision) {
        if (approval_ != dialog || !retryApproval_) return;
        const auto reviewed = std::move(*retryApproval_);
        retryApproval_.reset();
        approval_.clear();
        if (decision != QDialog::Accepted || !isVisible()) return;
        if (submitting_ || !reviewed.matches(currentRetries().value(reviewed.offer.runId)) ||
            !sameRoute(models_, route)) {
            refreshModel();
            showError(tr("原任务、重试范围或模型设置已变化，请重新核对。"));
            return;
        }
        // Retry has its own receipt and never passes through the draft submission path.
        const auto generation = ++retryGeneration_;
        submitting_ = retryPending_ = true;
        updateActions();
        updateRetries();
        if (!retries_ || generation != retryGeneration_) return;
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        retries_->invoke([token = reviewed.offer.token, id, route](ports::RetrySessionPort& service) {
            return service.retry(token, id, route);
        }).thenOn(scheduler_, [view = QPointer<Workbench>(this), generation](const pr::Result<void>& result) {
            if (!view || view->retryGeneration_ != generation) return;
            view->submitting_ = view->retryPending_ = false;
            if (!result.hasValue()) view->showError(QString::fromStdString(result.error().message));
            view->updateActions();
            view->updateRetries();
        });
    });
    dialog->open();
}
} // namespace loom::chat
