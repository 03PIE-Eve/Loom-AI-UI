#include "workbench.hpp"
#include "transcript.hpp"
#include <QDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
using State = ports::PlanReviewState;
using Choice = ports::PlanReviewChoice;
using Snapshot = ports::PlanReviewSnapshot;

QString status(const Snapshot& review)
{
    if (review.busy) return QObject::tr("正在确认决定…");
    switch (review.state) {
    case State::Pending: return QObject::tr("等待审核");
    case State::Decided:
        if (review.choice == Choice::Approve) return QObject::tr("已记录批准，等待确认");
        if (review.choice == Choice::Reject) return QObject::tr("已记录拒绝，等待确认");
        break;
    case State::Approved: return QObject::tr("计划已批准");
    case State::Rejected: return QObject::tr("计划已拒绝");
    case State::Expired: break;
    }
    return QObject::tr("审核已失效");
}
} // namespace

// Every card and button belongs to a single verified draft and decision state.
// Replace the controls if either changes, even between mouse press and release.
class PlanReviewCard final : public QFrame {
public:
    PlanReviewCard(QVBoxLayout* area, const Snapshot& review, bool stopping,
                   std::function<void(QByteArray, State, Choice)> decide)
        : QFrame(area->parentWidget()), state_(review), stopping_(stopping)
    {
        setObjectName("LoomAiPlanReview");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(10, 8, 10, 8);
        auto* label = new QLabel(status(review), this);
        label->setObjectName("LoomAiPlanReviewStatus");
        label->setWordWrap(true);
        layout->addWidget(label);
        if (review.state != State::Approved) {
            QStringList lines;
            for (const auto& step : review.draft->plan.steps)
                lines.append(QString::number(lines.size() + 1) + ". " + step.text);
            auto* steps = new QPlainTextEdit(lines.join('\n'), this);
            steps->setObjectName("LoomAiPlanReviewSteps");
            steps->setAccessibleName(tr("计划步骤"));
            steps->setReadOnly(true);
            steps->setMaximumHeight(110);
            layout->addWidget(steps);
        }
        if (review.state == State::Pending || review.state == State::Decided) {
            auto* hint = new QLabel(review.available ? tr("批准后生成可勾选的清单，不会自动执行步骤。")
                                                    : tr("审核服务已停用。启用后可继续审核。"), this);
            hint->setWordWrap(true);
            layout->addWidget(hint);
            auto* actions = new QHBoxLayout;
            actions->addStretch();
            auto add = [&](const char* id, const QString& title, Choice choice) {
                auto* button = new QPushButton(title, this);
                button->setObjectName(id);
                button->setAutoDefault(false);
                button->setEnabled(review.busy ? !stopping : review.mayDecide);
                actions->addWidget(button);
                connect(button, &QPushButton::clicked, this, [this, decide, button, choice] {
                    if (!button->isVisible() || !button->isEnabled()) return;
                    decide(state_.digest, state_.state, choice);
                });
            };
            if (review.busy) {
                add("LoomAiCancelPlanReview", tr("暂停确认"), Choice::Unspecified);
            } else if (review.state == State::Pending) {
                add("LoomAiRejectPlanReview", tr("拒绝计划"), Choice::Reject);
                add("LoomAiApprovePlanReview", tr("批准计划"), Choice::Approve);
            } else if (review.choice == Choice::Approve || review.choice == Choice::Reject) {
                add("LoomAiContinuePlanReview", review.choice == Choice::Approve ? tr("继续确认批准") : tr("继续确认拒绝"),
                    review.choice);
            }
            layout->addLayout(actions);
        }
        area->insertWidget(0, this);
        show();
    }

    const Snapshot& snapshot() const { return state_; }

    bool matches(const Snapshot& next, bool stopping) const
    {
        return state_.digest == next.digest && state_.state == next.state && state_.choice == next.choice &&
               state_.available == next.available && state_.mayDecide == next.mayDecide &&
               state_.busy == next.busy && stopping_ == stopping;
    }

    void discard()
    {
        hide();
        setEnabled(false);
        setObjectName({});
        for (auto* widget : findChildren<QWidget*>()) widget->setObjectName({});
        deleteLater();
    }

private:
    Snapshot state_;
    bool stopping_;
};

void Workbench::bindPlanReviews(PlanReviews source)
{
    ++reviewGeneration_;
    reviewPending_.clear();
    reviewStopping_ = false;
    if (reviewCard_) reviewCard_->discard();
    reviewCard_.clear();
    reviews_ = std::move(source);
    updatePlanReview();
    updateActions();
}

Snapshot Workbench::currentPlanReview() const
{
    Snapshot state;
    if (!reviews_ || !reviews_->withService([&](ports::PlanReviewSessionPort& service) {
            state = service.planReview();
        }).hasValue()) return {};
    if (!state.draft) return state;
    const auto& scope = state.draft->scope;
    const bool current = selected_ == scope.conversationId && workspace_ == scope.workspaceId &&
        (detailState_.historyId.isEmpty() || detailState_.historyId == scope.historyId) &&
        std::any_of(turns_.cbegin(), turns_.cend(), [&](const auto& turn) {
            return turn.runId == scope.runId && turn.agent && turn.presetId == "plan-review" &&
                   !turn.running && !turn.cancelled && turn.error.isEmpty() && !turn.question;
        });
    if (!current || state.digest.isEmpty() || state.digest != ports::planReviewDigest(*state.draft))
        return Snapshot{state.available};
    state.mayDecide = state.mayDecide && !state.busy && state.available && !archived_ &&
        reviewPending_.isEmpty() && activeRun_.isEmpty() && agentAvailable_;
    return state;
}

const Snapshot* Workbench::displayedPlanReview() const
{
    return reviewCard_ ? &reviewCard_->snapshot() : nullptr;
}

void Workbench::updatePlanReview()
{
    const auto state = currentPlanReview();
    reviewAvailable_ = state.available;
    if (!reviewAvailable_ && preset_ == "plan-review" && approval_) approval_->reject();
    if (!reviewPending_.isEmpty() && (!state.draft || state.digest != reviewPending_)) {
        ++reviewGeneration_;
        reviewPending_.clear();
        reviewStopping_ = false;
    }
    auto* area = state.draft ? transcript_->planArea(state.draft->scope.runId) : nullptr;
    if (reviewCard_ && (!area || !reviewCard_->matches(state, reviewStopping_))) {
        reviewCard_->discard();
        reviewCard_.clear();
    }
    if (area && !reviewCard_) {
        reviewCard_ = new PlanReviewCard(area, state, reviewStopping_, [this](QByteArray digest, State expected, Choice choice) {
            reviewPlan(digest, expected, choice);
        });
    }
    updateStartPageActivity();
}

void Workbench::reviewPlan(const QByteArray& digest, State expected, Choice choice)
{
    const auto state = currentPlanReview();
    const bool cancel = choice == Choice::Unspecified;
    const bool valid = cancel ? state.busy && !reviewStopping_ :
        state.mayDecide && (expected == State::Pending || (expected == State::Decided && state.choice == choice));
    if (approval_ || submitting_ || !state.draft || expected != state.state || state.digest != digest || !valid) {
        showError(tr("当前计划或审核条件已变化，请重新核对。"));
        updatePlanReview();
        return;
    }
    showError({});
    const auto generation = ++reviewGeneration_;
    reviewPending_ = digest;
    reviewStopping_ = cancel;
    const auto scope = state.draft->scope;
    updatePlanReview();
    if (!reviews_ || generation != reviewGeneration_) return;
    const auto task = cancel ?
        sessions_.invoke([run = scope.runId](ports::SessionPort& service) { return service.cancel(run); }) :
        reviews_->invoke([scope, digest, choice](ports::PlanReviewSessionPort& service) {
            return service.decidePlan(scope, {digest, choice});
        });
    task.thenOn(scheduler_, [view = QPointer<Workbench>(this), generation](const pr::Result<void>& result) {
        if (!view || view->reviewGeneration_ != generation) return;
        view->reviewPending_.clear();
        view->reviewStopping_ = false;
        if (!result.hasValue()) view->showError(QString::fromStdString(result.error().message));
        view->updatePlanReview();
    });
}
} // namespace loom::chat
