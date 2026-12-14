#include "workbench.hpp"
#include "scheduled_workflow_dialog.hpp"
#include "presentation.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QTimer>
#include <algorithm>

namespace loom::chat {
namespace {
using Snapshot = ports::ScheduleSnapshot;

std::optional<Snapshot> readSchedules(const Schedules& service)
{
    if (!service) return {};
    Snapshot value;
    const auto read = service->withService([&](ports::ScheduleSessionPort& port) { value = port.schedules(); });
    if (!read.hasValue()) return {};
    return value;
}

QString describeFields(const ports::WorkflowTemplateDefinition& definition, const QVector<ports::WorkflowTextField>& fields)
{
    QStringList texts;
    if (definition.fields.size() != fields.size()) return {};
    for (int i = 0; i < fields.size(); ++i) {
        if (fields.at(i).id != definition.fields.at(i).id) return {};
        texts << definition.fields.at(i).label + "\n" + fields.at(i).text;
    }
    return texts.join("\n\n");
}
} // namespace

void Workbench::bindSchedules(Schedules source)
{
    if (scheduleDialog_) scheduleDialog_->reject();
    schedules_ = std::move(source);
    if (workflowEditor_)
        if (auto* button = workflowEditor_->findChild<QPushButton*>("LoomAiWorkflowSchedule"))
            button->setVisible(canOpenSchedules(true));
}

bool Workbench::canOpenSchedules(bool forTemplate) const
{
    if (!schedules_ || selected_.isEmpty() || archived_ || submitting_ || approval_) return false;
    if (!forTemplate) return true;
    const auto state = readSchedules(schedules_);
    return state && state->sessionId == selected_ && state->workspaceId == workspace_ &&
           (state->templateOnce || state->templateRecurring);
}

void Workbench::openSchedules(ports::WorkflowTemplateDefinition definition, QVector<ports::WorkflowTextField> fields)
{
    const bool templated = !definition.id.isEmpty();
    if (!canOpenSchedules(templated)) return;
    if (scheduleDialog_) { scheduleDialog_->raise(); return; }
    const auto state = readSchedules(schedules_);
    if (!state || state->sessionId != selected_ || state->workspaceId != workspace_ || state->historyId.isEmpty()) {
        showError(tr("当前会话无法预约工作流。"));
        return;
    }
    const auto inputs = describeFields(definition, fields);
    if (templated && (!workflowEditor_ || inputs.isEmpty())) return;
    refreshModel();
    QWidget* parent = this;
    if (templated) parent = workflowEditor_.data();
    auto* dialog = new ScheduledWorkflowDialog(selected_, parent, definition.label, inputs);
    scheduleDialog_ = dialog;
    auto scoped = [this, dialog, templated, history = state->historyId]() -> std::optional<Snapshot> {
        if (scheduleDialog_ != dialog || !dialog->isVisible() || !schedules_ || archived_ ||
            (templated && (!workflowEditor_ || !workflowEditor_->isVisible()))) return {};
        auto live = readSchedules(schedules_);
        if (!live || history != live->historyId || selected_ != live->sessionId || workspace_ != live->workspaceId)
            return {};
        return live;
    };
    auto display = [dialog, templated](const Snapshot& value) {
        dialog->setCreationAvailable(templated ? value.templateOnce : value.available,
                                     templated ? value.templateRecurring : value.recurring);
        dialog->setRows(value.rows);
        if (!value.error.isEmpty()) dialog->showError(value.error);
    };
    display(*state);
    auto* timer = new QTimer(dialog);
    connect(timer, &QTimer::timeout, dialog, [dialog, scoped, display] {
        if (const auto next = scoped()) display(*next);
        else dialog->reject();
    });
    timer->start(1500);
    auto settled = [dialog = QPointer<ScheduledWorkflowDialog>(dialog), scoped, display](bool cancelled) {
        return [dialog, scoped, display, cancelled](const pr::Result<void>& outcome) {
            if (!dialog || !dialog->isVisible()) return;
            dialog->setEnabled(true);
            const auto next = scoped();
            if (!next) { dialog->reject(); return; }
            display(*next);
            if (!outcome.hasValue()) dialog->showError(QString::fromStdString(outcome.error().message));
            else dialog->showError(cancelled ? tr("预约已取消。") : tr("已保存预约。"));
        };
    };
    connect(dialog, &ScheduledWorkflowDialog::cancelRequested, dialog, [this, dialog, scoped, settled](const QString& id) {
        const auto live = scoped();
        if (!live || !std::any_of(live->rows.cbegin(), live->rows.cend(), [&](const auto& row) {
            return row.id == id && row.canCancel;
        })) { dialog->showError(tr("此预约已变化。")); return; }
        dialog->setEnabled(false);
        schedules_->invoke([history = live->historyId, session = live->sessionId, id](ports::ScheduleSessionPort& port) {
            return port.cancel(history, session, id);
        }).thenOn(scheduler_, settled(true));
    });
    connect(dialog, &ScheduledWorkflowDialog::reviewRequested, dialog,
            [this, dialog, scoped, settled, templated, definition, fields, inputs, route = route_](const ScheduledWorkflowDraft& draft) {
        if (!scoped() || route.model.isEmpty() || route.endpoint.isEmpty()) {
            dialog->invalidateReview();
            dialog->showError(tr("请先核对当前会话和模型设置。"));
            return;
        }
        ports::SubmitIntent intent{selected_, draft.requestId, templated ? definition.label : draft.prompt, route, workspace_};
        intent.agent = true;
        ScheduledWorkflowReview review;
        review.prompt = templated ? inputs : draft.prompt;
        review.model = route.model;
        review.endpoint = route.endpoint;
        review.dueAtUtcMs = draft.dueAtUtcMs;
        review.expiresAtUtcMs = draft.expiresAtUtcMs;
        review.rule = draft.rule;
        review.maxRuns = draft.maxRuns;
        if (templated) {
            review.materialName = definition.label;
            review.sha256 = QString::fromLatin1(ports::workflowInputDigest(definition.id, fields));
        } else {
            QString error;
            intent.document = readDocument(draft.path, error);
            if (!intent.document) { dialog->invalidateReview(); dialog->showError(error); return; }
            const auto& document = *intent.document;
            review.materialName = document.name;
            review.preview = QString::fromUtf8(document.utf8).left(4096);
            review.sha256 = QString::fromLatin1(QCryptographicHash::hash(document.utf8, QCryptographicHash::Sha256).toHex());
            intent.document->approvedEndpoint = route.endpoint;
            intent.document->approvedModel = route.model;
        }
        auto* approve = dialog->review(review, templated);
        connect(approve, &QDialog::finished, dialog,
                [this, dialog, scoped, settled, templated, id = definition.id, fields, intent, draft](int decision) {
            if (!dialog->completeReview(draft.requestId) || decision != QDialog::Accepted) return;
            const auto live = scoped();
            ports::ModelRoute current;
            const auto read = models_.withService([&](ports::ModelSettingsPort& port) { current = port.current(); });
            const auto deadline = draft.rule ? draft.expiresAtUtcMs : draft.dueAtUtcMs;
            const bool available = live && (templated ? (draft.rule ? live->templateRecurring : live->templateOnce)
                                                      : (draft.rule ? live->recurring : live->available));
            if (!available || !read.hasValue() || current.endpoint != intent.route.endpoint ||
                current.revision != intent.route.revision || current.model != intent.route.model ||
                deadline <= QDateTime::currentMSecsSinceEpoch()) {
                dialog->showError(tr("预约范围、时间或模型已变化，请重新核对。"));
                return;
            }
            // The exact in-memory bytes shown for approval are carried across the service boundary.
            dialog->setEnabled(false);
            schedules_->invoke([intent, history = live->historyId, draft, id, fields](ports::ScheduleSessionPort& port) {
                return port.schedule(intent, history, draft.dueAtUtcMs, draft.expiresAtUtcMs, draft.rule,
                                     draft.maxRuns, id, fields);
            }).thenOn(scheduler_, settled(false));
        });
        approve->open();
    });
    dialog->open();
}
} // namespace loom::chat
