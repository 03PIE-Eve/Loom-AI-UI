#include "workbench.hpp"
#include "presentation.hpp"
#include "report.hpp"
#include "user_question_card.hpp"
#include <QComboBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
using Status = ports::WorkflowStatus;
QString statusName(Status status)
{
    switch (status) {
    case Status::Pending: return QObject::tr("等待中");
    case Status::Running: return QObject::tr("运行中");
    case Status::Completed: return QObject::tr("已完成");
    case Status::Failed: return QObject::tr("失败");
    case Status::Cancelled: return QObject::tr("已取消");
    case Status::Interrupted: return QObject::tr("已中断");
    }
    return {};
}

bool sameTemplate(const ports::WorkflowTemplateDefinition& a, const ports::WorkflowTemplateDefinition& b)
{
    return a.id == b.id && a.label == b.label &&
        std::equal(a.fields.cbegin(), a.fields.cend(), b.fields.cbegin(), b.fields.cend(), [](const auto& x, const auto& y) {
            return x.id == y.id && x.label == y.label;
        });
}

QDialog* windowFor(Workbench* parent, const char* id, const QString& title)
{
    auto* dialog = new QDialog(parent);
    dialog->setObjectName(id);
    dialog->setWindowTitle(title);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setProperty("confirmation", true);
    dialog->resize(555, 415);
    return dialog;
}

QLabel* label(QWidget* owner, const QString& text)
{
    auto* item = new QLabel(owner);
    item->setTextFormat(Qt::PlainText);
    item->setWordWrap(true);
    item->setText(text);
    return item;
}
} // namespace

void Workbench::bindWorkflows(Workflows source)
{
    ++workflowGeneration_;
    if (workflowDialog_) workflowDialog_->reject();
    if (workflowEditor_) workflowEditor_->reject();
    workflowsSubscription_.reset();
    workflows_ = std::move(source);
    workflowState_ = {};
    workflowPending_ = false;
    updateResources();
    if (!workflows_) return;
    const auto watched = workflows_->withService([this](ports::WorkflowSessionPort& service) {
        workflowsSubscription_ = service.watch([view = QPointer<Workbench>(this)](const ports::WorkflowSessionSnapshot& state) {
            if (!view || !view->workflows_) return;
            const auto& previous = view->workflowState_;
            if (view->workflowEditor_ && (state.sessionId != previous.sessionId ||
                !std::equal(previous.templates.cbegin(), previous.templates.cend(),
                            state.templates.cbegin(), state.templates.cend(), sameTemplate)))
                view->workflowEditor_->reject();
            view->workflowState_ = state;
            view->updateResources();
            view->updateWorkflow();
        });
    });
    if (!watched.hasValue()) workflows_.reset();
}

bool Workbench::canLaunchWorkflow() const
{
    return workflows_ && !workflowState_.templates.isEmpty() && workflowState_.sessionId == selected_ &&
           agentAvailable_ && !workflowPending_ && !submitting_ && !archived_ && activeRun_.isEmpty() &&
           !questions_->ownsComposer() && !approval_;
}

void Workbench::launchWorkflow()
{
    if (!canLaunchWorkflow() || workflowEditor_) return;
    refreshModel();
    if (route_.endpoint.isEmpty() || route_.model.isEmpty()) { openSettings(); return; }
    const auto choices = workflowState_.templates;
    auto* dialog = windowFor(this, "LoomAiWorkflowEditor", tr("运行工作流"));
    workflowEditor_ = dialog;
    auto* stack = new QVBoxLayout(dialog);
    auto* names = new QComboBox(dialog);
    names->setObjectName("LoomAiWorkflowTemplate");
    names->setAccessibleName(tr("工作流模板"));
    stack->addWidget(names);
    auto* forms = new QStackedWidget(dialog);
    stack->addWidget(forms, 1);
    QVector<QVector<QPlainTextEdit*>> inputs;
    for (const auto& choice : choices) {
        names->addItem(choice.label, choice.id);
        auto* body = new QWidget(forms);
        auto* form = new QFormLayout(body);
        QVector<QPlainTextEdit*> fields;
        for (const auto& field : choice.fields) {
            auto* edit = new QPlainTextEdit(body);
            edit->setObjectName("LoomAiWorkflowInput");
            edit->setAccessibleName(field.label);
            edit->setProperty("fieldId", field.id);
            edit->setTabChangesFocus(true);
            form->addRow(label(body, field.label), edit);
            fields.append(edit);
        }
        inputs.append(fields);
        forms->addWidget(body);
    }
    connect(names, qOverload<int>(&QComboBox::currentIndexChanged), forms, &QStackedWidget::setCurrentIndex);
    stack->addWidget(label(dialog, tr("仅发送此表单中的文本。接收模型为 %1 · %2").arg(route_.model, route_.endpoint)));
    auto* status = label(dialog, {});
    stack->addWidget(status);
    auto* start = new QPushButton(tr("确认并运行"), dialog);
    start->setObjectName("LoomAiWorkflowStart");
    auto* schedule = new QPushButton(tr("预约…"), dialog);
    schedule->setObjectName("LoomAiWorkflowSchedule");
    schedule->setVisible(canOpenSchedules(true));
    auto* actions = new QHBoxLayout;
    actions->addStretch();
    actions->addWidget(schedule);
    actions->addWidget(start);
    stack->addLayout(actions);
    auto valid = [start, schedule, names, inputs] {
        const auto& editors = inputs.at(names->currentIndex());
        const bool ready = !editors.isEmpty() && std::all_of(editors.cbegin(), editors.cend(), [](auto* field) {
            return !field->toPlainText().trimmed().isEmpty() && field->toPlainText().isValidUtf16();
        });
        start->setEnabled(ready);
        schedule->setEnabled(ready);
    };
    connect(names, qOverload<int>(&QComboBox::currentIndexChanged), dialog, valid);
    for (const auto& fields : inputs)
        for (auto* field : fields) connect(field, &QPlainTextEdit::textChanged, dialog, valid);
    valid();
    auto launch = [this, names, choices, inputs, dialog, status, route = route_](bool later) {
        if (!canLaunchWorkflow() || !dialog->isVisible()) return;
        const int index = names->currentIndex();
        const auto& definition = choices.at(index);
        if (!sameTemplate(workflowState_.templates.value(index), definition)) return;
        ports::ModelRoute current;
        const auto read = models_.withService([&](ports::ModelSettingsPort& service) { current = service.current(); });
        if (!read.hasValue() || current.model != route.model || current.endpoint != route.endpoint ||
            current.revision != route.revision) {
            status->setText(tr("模型设置已变化，请关闭表单并核对接收端点。"));
            return;
        }
        QVector<ports::WorkflowTextField> fields;
        for (auto* input : inputs.at(index)) fields.append({input->property("fieldId").toString(), input->toPlainText()});
        if (ports::workflowInputDigest(definition.id, fields).isEmpty()) return;
        if (later) {
            if (!canOpenSchedules(true)) { status->setText(tr("当前无法预约工作流。")); return; }
            openSchedules(definition, fields);
            return;
        }
        ports::SubmitIntent intent{selected_, QUuid::createUuid().toString(QUuid::WithoutBraces),
                                   definition.label, route, workspace_};
        intent.agent = true;
        workflowPending_ = true;
        dialog->setEnabled(false);
        workflows_->invoke([intent, templateId = definition.id, fields](ports::WorkflowSessionPort& service) {
            return service.start(intent, templateId, fields);
        }).thenOn(scheduler_, [view = QPointer<Workbench>(this), target = QPointer<QDialog>(dialog),
                               status, generation = workflowGeneration_](const pr::Result<void>& result) {
            if (!view || view->workflowGeneration_ != generation) return;
            view->workflowPending_ = false;
            if (!target || !target->isVisible()) {
                if (!result.hasValue()) view->showError(QString::fromStdString(result.error().message));
                return;
            }
            if (result.hasValue()) target->accept();
            else {
                target->setEnabled(true);
                status->setText(QString::fromStdString(result.error().message));
            }
        });
    };
    connect(start, &QPushButton::clicked, dialog, [launch] { launch(false); });
    connect(schedule, &QPushButton::clicked, dialog, [launch] { launch(true); });
    dialog->open();
}

void Workbench::openWorkflow(const QString& run)
{
    if (!workflows_ || workflowDialog_ || workflowState_.sessionId != selected_) return;
    auto* dialog = windowFor(this, "LoomAiWorkflowStatus", tr("工作流进度"));
    workflowRun_ = run;
    workflowDialog_ = dialog;
    auto* layout = new QVBoxLayout(dialog);
    auto* title = label(dialog, {});
    title->setObjectName("LoomAiWorkflowSummary");
    layout->addWidget(title);
    auto* stages = new QTreeWidget(dialog);
    stages->setObjectName("LoomAiWorkflowStages");
    stages->setHeaderLabels({tr("步骤与成员"), tr("状态")});
    stages->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(stages);
    auto* buttons = new QHBoxLayout;
    auto add = [&](const char* id, const QString& text, auto action) {
        auto* b = new QPushButton(text, dialog);
        b->setObjectName(id);
        buttons->addWidget(b);
        connect(b, &QPushButton::clicked, dialog, [this, run, action] {
            for (const auto& workflow : workflowState_.workflows)
                if (workflow.identity.owner.runId == run) { action(workflow); return; }
        });
    };
    add("LoomAiWorkflowResume", tr("继续运行"), [this](const auto& current) { controlWorkflow(current.identity, true); });
    add("LoomAiWorkflowCancel", tr("取消运行"), [this](const auto& current) { controlWorkflow(current.identity, false); });
    add("LoomAiWorkflowReport", tr("预览或导出报告…"), [dialog](const auto& current) {
        if (current.status == Status::Completed && !current.report.isEmpty()) (new Report(dialog, current.report, {}))->open();
    });
    layout->addLayout(buttons);
    dialog->open();
    updateWorkflow();
}

void Workbench::updateWorkflow()
{
    if (!workflowDialog_ || !workflowDialog_->isVisible()) return;
    const auto& entries = workflowState_.workflows;
    auto it = std::find_if(entries.cbegin(), entries.cend(), [this](const auto& run) {
        const auto& owner = run.identity.owner;
        return owner.runId == workflowRun_ && owner.conversationId == selected_ && owner.workspaceId == workspace_;
    });
    if (it == entries.cend() || workflowState_.sessionId != selected_) { workflowDialog_->reject(); return; }
    auto* tree = workflowDialog_->findChild<QTreeWidget*>("LoomAiWorkflowStages");
    QHash<QString, bool> expanded;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        const auto* item = tree->topLevelItem(i);
        expanded.insert(item->data(0, Qt::UserRole).toString(), item->isExpanded());
    }
    tree->clear();
    for (const auto& stage : it->stages) {
        auto* row = new QTreeWidgetItem(tree, {stage.label, statusName(stage.status)});
        row->setData(0, Qt::UserRole, stage.id);
        for (const auto& member : stage.members) new QTreeWidgetItem(row, {member.label, statusName(member.status)});
        row->setExpanded(expanded.value(stage.id, stage.status != Status::Pending && stage.status != Status::Completed));
    }
    auto title = it->identity.templateId;
    for (const auto& definition : workflowState_.templates)
        if (definition.id == it->identity.templateId) title = definition.label;
    workflowDialog_->findChild<QLabel*>("LoomAiWorkflowSummary")->setText(title + " · " + statusName(it->status));
    auto* resume = workflowDialog_->findChild<QPushButton*>("LoomAiWorkflowResume");
    auto* cancel = workflowDialog_->findChild<QPushButton*>("LoomAiWorkflowCancel");
    auto* report = workflowDialog_->findChild<QPushButton*>("LoomAiWorkflowReport");
    resume->setVisible(it->status == Status::Interrupted);
    resume->setEnabled(canLaunchWorkflow() && ports::validWorkflowIdentity(it->identity));
    cancel->setVisible(it->status == Status::Running || it->status == Status::Pending || it->status == Status::Interrupted);
    cancel->setEnabled(!workflowPending_);
    report->setVisible(it->status == Status::Completed && !it->report.isEmpty());
}

void Workbench::controlWorkflow(const ports::WorkflowRunIdentity& identity, bool resume)
{
    if (!workflows_ || workflowPending_ || workflowState_.sessionId != selected_ ||
        identity.owner.workspaceId != workspace_ || identity.owner.conversationId != selected_) return;
    if (resume) refreshModel();
    workflowPending_ = true;
    updateWorkflow();
    workflows_->invoke([identity, route = route_, resume](ports::WorkflowSessionPort& service) {
        return resume ? service.resume(identity, route) : service.cancel(identity);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), generation = workflowGeneration_](const pr::Result<void>& result) {
        if (!view || generation != view->workflowGeneration_) return;
        view->workflowPending_ = false;
        view->updateWorkflow();
        if (!result.hasValue()) {
            if (view->workflowDialog_) view->workflowDialog_->reject();
            view->showError(QString::fromStdString(result.error().message));
        }
    });
}
} // namespace loom::chat
