#include "workbench.hpp"
#include "composer_menu.hpp"
#include "files.hpp"
#include <loom_ai/conversation_goal.hpp>
#include <loom_ai/workspace_read_tool.hpp>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace loom::chat {
namespace {
using Action = ports::GoalAction;

bool sameGoal(const ports::GoalSessionSnapshot& earlier, const ports::GoalSessionSnapshot& next)
{
    return earlier.sessionId == next.sessionId && earlier.workspaceId == next.workspaceId &&
           earlier.goalId == next.goalId && earlier.revision == next.revision &&
           earlier.admittedRounds == next.admittedRounds && earlier.maySave == next.maySave &&
           earlier.mayPause == next.mayPause && earlier.mayResume == next.mayResume &&
           earlier.mayClear == next.mayClear && earlier.modelControl == next.modelControl &&
           earlier.workspaceSearchGeneration == next.workspaceSearchGeneration;
}
} // namespace

void Workbench::bindGoals(Goals source)
{
    ++goalGeneration_;
    if (goalEditor_) goalEditor_->reject();
    goalSubscription_.reset();
    goals_ = std::move(source);
    goalState_ = {};
    goalPending_ = false;
    updateGoalButton();
    if (!goals_) return;
    const auto watched = goals_->withService([this](ports::GoalSessionPort& service) {
        goalSubscription_ = service.watch([view = QPointer<Workbench>(this), generation = goalGeneration_]
                                          (const ports::GoalSessionSnapshot& next) {
            if (!view || generation != view->goalGeneration_) return;
            if (view->goalEditor_ && !sameGoal(view->goalState_, next)) view->goalEditor_->reject();
            view->goalState_ = next;
            view->updateGoalButton();
            view->completions_->refreshIfOpen();
        });
    });
    if (!watched.hasValue()) goals_.reset();
}

bool Workbench::canOpenGoal() const
{
    return goals_ && !submitting_ && !goalPending_ && !archived_ && !approval_ &&
        selected_ == goalState_.sessionId && workspace_ == goalState_.workspaceId &&
        (goalState_.maySave || goalState_.mayPause || goalState_.mayResume || goalState_.mayClear ||
         !goalState_.goalId.isEmpty());
}

void Workbench::updateGoalButton()
{
    const auto& state = goalState_;
    const int edge = scopeSearch_->isHidden() ? directory_->x() : scopeSearch_->x();
    const int left = toggle_->x() + toggle_->width() + 6;
    const int space = edge - left - 4;
    // Keep an active goal reachable while the composer is busy.
    const bool show = goals_ && !state.goalId.isEmpty() && selected_ == state.sessionId &&
                      workspace_ == state.workspaceId && space >= 63;
    goalButton_->setVisible(show);
    if (!show) return;
    const auto text = tr("目标 · %1/%2").arg(state.admittedRounds).arg(state.roundLimit);
    goalButton_->setText(goalButton_->fontMetrics().elidedText(text, Qt::ElideRight, space - 18));
    goalButton_->setAccessibleName(text);
    goalButton_->setToolTip(state.status.toHtmlEscaped());
    goalButton_->setFixedWidth(qMin(space, goalButton_->fontMetrics().horizontalAdvance(text) + 18));
    goalButton_->move(left, 11);
    goalButton_->setEnabled(canOpenGoal());
}

void Workbench::openGoal()
{
    if (!canOpenGoal()) return;
    if (goalEditor_) { goalEditor_->raise(); return; }
    refreshModel();
    const auto state = goalState_;
    const bool executable = state.maySave || state.mayResume;
    if (executable && state.goalId.isEmpty() && (route_.model.isEmpty() || route_.endpoint.isEmpty())) {
        openSettings();
        return;
    }
    auto* dialog = new QDialog(this);
    goalEditor_ = dialog;
    dialog->setObjectName("LoomAiGoalDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setProperty("confirmation", true);
    dialog->setWindowTitle(tr("会话目标"));
    dialog->resize(500, 380);
    auto* layout = new QVBoxLayout(dialog);
    auto* form = new QFormLayout;
    auto* objective = new QPlainTextEdit(state.objective, dialog);
    objective->setObjectName("LoomAiGoalObjective");
    objective->setPlaceholderText(tr("描述目标和完成条件"));
    objective->setReadOnly(!state.maySave);
    objective->setTabChangesFocus(true);
    form->addRow(tr("目标"), objective);
    auto* rounds = new QSpinBox(dialog);
    rounds->setObjectName("LoomAiGoalBudget");
    rounds->setRange(1, ports::maxGoalRounds);
    rounds->setValue(state.roundLimit);
    rounds->setEnabled(state.maySave);
    form->addRow(tr("最多工作轮数"), rounds);
    layout->addLayout(form, 1);

    auto* destination = new QLabel(dialog);
    destination->setTextFormat(Qt::PlainText);
    destination->setWordWrap(true);
    auto text = state.status;
    if (executable) {
        if (!text.isEmpty()) text += '\n';
        text += tr("%1\n%2\n发送目标和本版本此前由同一模型生成的报告。"
                   "会话会自动推进，直到暂停、完成、受阻或用完轮数。").arg(route_.model, route_.endpoint);
    }
    destination->setText(text);
    layout->addWidget(destination);

    auto* model = new QCheckBox(tr("允许模型提议在本轮结束后暂停"), dialog);
    model->setObjectName("LoomAiGoalModelControl");
    model->setVisible(executable && state.modelControl);
    layout->addWidget(model);
    const auto& scope = files_->scope();
    const ports::SessionSearch target{scope.workspaceId, scope.root.identity, files_->directory()};
    auto* search = new QCheckBox(dialog);
    search->setObjectName("LoomAiGoalWorkspaceSearch");
    search->setVisible(executable && !state.workspaceSearchGeneration.isEmpty() && canSearch() &&
                       (target.relativeDirectory.isEmpty() || ports::validWorkspaceReadPath(target.relativeDirectory)));
    const auto directory = target.relativeDirectory.isEmpty() ? tr("工作区根目录") : target.relativeDirectory;
    search->setText(tr("允许申请检索 %1，每次操作仍需审批").arg(QString(directory).replace("&", "&&")));
    layout->addWidget(search);
    connect(search, &QCheckBox::toggled, model, &QCheckBox::setDisabled);
    connect(model, &QCheckBox::toggled, search, &QCheckBox::setDisabled);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* save = buttons->addButton(tr("保存并开始"), QDialogButtonBox::ActionRole);
    auto* resume = buttons->addButton(tr("恢复执行"), QDialogButtonBox::ActionRole);
    auto* pause = buttons->addButton(tr("暂停执行"), QDialogButtonBox::ActionRole);
    auto* clear = buttons->addButton(tr("清除目标"), QDialogButtonBox::DestructiveRole);
    save->setObjectName("LoomAiGoalStart");
    resume->setObjectName("LoomAiGoalResume");
    pause->setObjectName("LoomAiGoalPause");
    clear->setObjectName("LoomAiGoalClear");
    save->setVisible(state.maySave);
    resume->setVisible(state.mayResume);
    pause->setVisible(state.mayPause);
    clear->setVisible(state.mayClear);
    auto validate = [objective, save, resume, rounds, state] {
        const auto text = objective->toPlainText().trimmed();
        const bool modified = text != state.objective || rounds->value() != state.roundLimit;
        save->setEnabled(state.maySave && modified && !text.isEmpty() && text.size() <= 8192);
        resume->setEnabled(state.mayResume && !modified);
    };
    connect(objective, &QPlainTextEdit::textChanged, dialog, validate);
    connect(rounds, qOverload<int>(&QSpinBox::valueChanged), dialog, validate);
    validate();
    auto send = [this, dialog, objective, rounds, model, search, target, state, route = route_](Action action) {
        if (!canOpenGoal() || !sameGoal(state, goalState_) || goalEditor_ != dialog || !dialog->isVisible()) return;
        const bool starts = action == Action::SaveAndRun || action == Action::Resume;
        ports::GoalCommand cmd{state.sessionId, state.workspaceId, state.goalId, state.revision, action,
                               objective->toPlainText().trimmed(), rounds->value(), route};
        cmd.modelControl = starts && state.modelControl && model->isChecked();
        if (starts && search->isVisible() && search->isChecked()) {
            if (!canSearch() || files_->scope().root.identity != target.rootIdentity || files_->directory() != target.relativeDirectory) {
                dialog->reject();
                showError(tr("工作区目录已变化，请重新确认检索范围。"));
                return;
            }
            cmd.search = target;
            cmd.workspaceSearchGeneration = state.workspaceSearchGeneration;
        }
        sendGoal(std::move(cmd));
    };
    connect(save, &QPushButton::clicked, dialog, [send] { send(Action::SaveAndRun); });
    connect(resume, &QPushButton::clicked, dialog, [send] { send(Action::Resume); });
    connect(pause, &QPushButton::clicked, dialog, [send] { send(Action::Pause); });
    connect(clear, &QPushButton::clicked, dialog, [send] { send(Action::Clear); });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog->open();
}

void Workbench::sendGoal(ports::GoalCommand command)
{
    showError({});
    goalPending_ = true;
    goalEditor_->setEnabled(false);
    updateGoalButton();
    goals_->invoke([command](ports::GoalSessionPort& source) { return source.command(command); })
        .thenOn(scheduler_, [view = QPointer<Workbench>(this), generation = goalGeneration_, editor = goalEditor_]
                             (const pr::Result<void>& result) {
            if (!view || generation != view->goalGeneration_) return;
            view->goalPending_ = false;
            view->updateGoalButton();
            if (result.hasValue()) {
                if (editor) editor->accept();
            } else {
                if (editor) editor->setEnabled(true);
                view->showError(QString::fromStdString(result.error().message));
            }
        });
}
} // namespace loom::chat
