#include "workbench.hpp"
#include "files.hpp"
#include "user_question_card.hpp"
#include <QFrame>
#include <QDialog>
#include <algorithm>

namespace loom::chat {
void Workbench::bindQuestionHistory(QuestionHistory source)
{
    const auto generation = ++questionHistoryGeneration_;
    questionHistorySubscription_.reset();
    questionHistory_ = {};
    updateQuestions();
    if (!source) return;
    const auto bound = source->withService([this, generation](ports::QuestionHistorySessionPort& service) {
        questionHistorySubscription_ = service.watch([view = QPointer<Workbench>(this), generation](const ports::QuestionHistorySnapshot& state) {
            if (!view || generation != view->questionHistoryGeneration_) return;
            view->questionHistory_ = state;
            view->updateQuestions();
        });
    });
    if (!bound.hasValue() || !questionHistorySubscription_) {
        questionHistory_ = {};
        updateQuestions();
    }
}

void Workbench::updateQuestions()
{
    std::optional<UserQuestionView> current;
    for (const auto& turn : turns_) {
        if (!turn.question || turn.cancelled || !turn.error.isEmpty()) continue;
        const auto& batch = *turn.question;
        const auto digest = ports::userQuestionDigest(batch);
        if (digest.isEmpty() || batch.scope.conversationId != selected_ || batch.scope.runId != turn.runId ||
            batch.scope.workspaceId != workspace_) continue;
        const bool sameRoute = route_.model == turn.model && route_.endpoint == turn.endpoint;
        const auto status = sameRoute ? tr("答复将发送给 %1 · %2").arg(turn.model, turn.endpoint)
                                      : tr("当前模型或端点已变化，恢复原设置后可继续作答。");
        current = UserQuestionView{batch, digest, {}, sameRoute && questionAvailable_ && !archived_, true, status};
        break;
    }
    const bool incoming = current && (!questions_->currentQuestion() || current->digest != questions_->currentQuestion()->digest);
    if (!current || current->digest != questionPending_) questionPending_.clear();
    QVector<UserQuestionView> earlier;
    const auto& history = questionHistory_;
    if (!selected_.isEmpty() && detailState_.sessionId == selected_ && history.sessionId == selected_ &&
        !history.historyId.isEmpty() && history.historyId == detailState_.historyId &&
        history.workspaceId == workspace_ && history.archived == archived_) {
        for (const auto& item : history.items) {
            const auto& scope = item.batch.scope;
            if (scope.historyId != history.historyId || scope.conversationId != selected_ || scope.workspaceId != workspace_ ||
                std::none_of(turns_.cbegin(), turns_.cend(), [&](const auto& turn) {
                    return turn.runId == scope.runId && turn.presetId == "user-question";
                })) continue;
            const auto digest = ports::userQuestionDigest(item.batch);
            if (digest.isEmpty() || (item.submission && ports::userQuestionSubmissionDigest(item.batch, *item.submission).isEmpty()))
                continue;
            if (current && current->digest == digest) {
                // A submission may have been saved just before the host closed.
                current->submission = item.submission;
                continue;
            }
            QString status;
            switch (item.status) {
            case ports::QuestionHistoryStatus::Answered: status = tr("已答复"); break;
            case ports::QuestionHistoryStatus::Cancelled: status = tr("已取消"); break;
            case ports::QuestionHistoryStatus::Interrupted: status = tr("已中断"); break;
            case ports::QuestionHistoryStatus::Failed: status = tr("询问失败"); break;
            case ports::QuestionHistoryStatus::Expired: status = tr("问题已失效"); break;
            }
            earlier.append({item.batch, digest, item.submission, false, false, status});
        }
    }
    questions_->setQuestions(std::move(current), std::move(earlier));
    questions_->setEnabled(questionPending_.isEmpty() && !submitting_);
    composer_->setVisible(!questions_->ownsComposer());
    if (questions_->ownsComposer()) {
        if (approval_) approval_->reject();
        if (incoming && width() < 720) {
            files_->hidePanel();
            setSidebar(false, false);
        }
    }
}

void Workbench::answerQuestion(const QString& run, const QByteArray& digest, std::optional<ports::UserQuestionSubmission> answer)
{
    const auto* current = questions_->currentQuestion();
    if (!current || current->batch.scope.runId != run || current->digest != digest || !questionPending_.isEmpty() ||
        current->batch.scope.conversationId != selected_ || current->batch.scope.workspaceId != workspace_) return;
    if (answer && (!current->canAnswer || ports::userQuestionSubmissionDigest(current->batch, *answer).isEmpty())) return;
    if (!answer && !current->canCancel) return;
    const auto batch = current->batch;
    questionPending_ = digest;
    questions_->setEnabled(false);
    showError({});
    sessions_.invoke([run, batch, answer = std::move(answer), route = route_](ports::SessionPort& service) {
        return answer ? service.respond(batch, *answer, route) : service.cancel(run);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), digest](const pr::Result<void>& result) {
        if (!view || view->questionPending_ != digest || result.hasValue()) return;
        view->questionPending_.clear();
        view->refreshModel();
        view->updateQuestions();
        view->showError(QString::fromStdString(result.error().message));
    });
}

void Workbench::checkStep(QString run, QString step, bool checked)
{
    if (archived_ || submitting_) return;
    const auto matching = std::find_if(turns_.cbegin(), turns_.cend(), [&](const auto& turn) {
        return turn.runId == run && !turn.running && !turn.cancelled && turn.error.isEmpty() &&
            std::any_of(turn.events.cbegin(), turn.events.cend(), [&](const auto& event) {
                return event.kind == "plan_step" && event.id == step && event.checked != checked;
            });
    });
    if (matching == turns_.cend()) return;
    sessions_.invoke([run, step, checked](ports::SessionPort& service) { return service.checkStep(run, step, checked); })
        .thenOn(scheduler_, [view = QPointer<Workbench>(this), id = selected_](const pr::Result<void>& result) {
            if (view && id == view->selected_ && !result.hasValue()) view->showError(QString::fromStdString(result.error().message));
        });
}
} // namespace loom::chat
