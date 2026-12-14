#include "scheduled_workflow_dialog.hpp"
#include "reminder_schedule_editor.hpp"

#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>

namespace loom::chat {
namespace {
QString localTime(qint64 epoch)
{
    return QDateTime::fromMSecsSinceEpoch(epoch, Qt::LocalTime).toString("yyyy-MM-dd HH:mm:ss");
}

QString reviewTime(qint64 epoch)
{
    return QObject::tr("%1（本机时间）\n%2")
        .arg(localTime(epoch), QDateTime::fromMSecsSinceEpoch(epoch, Qt::UTC).toString(Qt::ISODateWithMs));
}

QLabel* valueLabel(const QString& text, const char* name, QWidget* parent)
{
    auto* value = new QLabel(text, parent);
    value->setObjectName(QString::fromLatin1(name));
    value->setTextFormat(Qt::PlainText);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    value->setWordWrap(true);
    return value;
}

QDateTimeEdit* timeEdit(const QDateTime& value, const char* name, QWidget* parent)
{
    auto* field = new QDateTimeEdit(value, parent);
    field->setObjectName(QString::fromLatin1(name));
    field->setDisplayFormat("yyyy-MM-dd HH:mm:ss");
    field->setCalendarPopup(true);
    return field;
}
} // namespace

ScheduledWorkflowDialog::ScheduledWorkflowDialog(const QString& conversation, QWidget* parent,
                                                   const QString& templateLabel, const QString& inputs)
    : QDialog(parent), conversation_(conversation)
{
    setObjectName("LoomAiScheduledWorkflowDialog");
    setWindowTitle(tr("定时工作流"));
    setProperty("confirmation", true);
    setAttribute(Qt::WA_DeleteOnClose);
    resize(580, 560);
    auto* layout = new QVBoxLayout(this);
    form_ = new QGroupBox(tr("新建预约"), this);
    auto* fields = new QFormLayout(form_);
    auto* materialRow = new QHBoxLayout;
    material_ = new QLineEdit(form_);
    material_->setObjectName("LoomAiScheduledWorkflowMaterial");
    material_->setReadOnly(true);
    auto* choose = new QPushButton(tr("选择文本…"), form_);
    choose->setObjectName("LoomAiScheduledWorkflowChoose");
    materialRow->addWidget(material_, 1);
    materialRow->addWidget(choose);
    fields->addRow(templateLabel.isEmpty() ? tr("资料") : tr("工作流"), materialRow);
    prompt_ = new QPlainTextEdit(form_);
    prompt_->setObjectName("LoomAiScheduledWorkflowPrompt");
    prompt_->setMaximumHeight(96);
    fields->addRow(templateLabel.isEmpty() ? tr("摘要指令") : tr("输入"), prompt_);
    if (!templateLabel.isEmpty()) {
        material_->setText(templateLabel);
        choose->hide();
        prompt_->setPlainText(inputs);
        prompt_->setReadOnly(true);
    }
    schedule_ = new ReminderScheduleEditor(form_, ReminderScheduleEditor::Mode::Workflow);
    fields->addRow(schedule_);
    maxRuns_ = new QSpinBox(form_);
    maxRuns_->setObjectName("LoomAiScheduledWorkflowMaxRuns");
    maxRuns_->setRange(1, std::numeric_limits<int>::max());
    maxRuns_->setValue(2);
    fields->addRow(tr("最多执行次数"), maxRuns_);
    auto* maxRunsLabel = fields->labelForField(maxRuns_);
    expires_ = timeEdit(QDateTime::currentDateTime().addSecs(3900), "LoomAiScheduledWorkflowExpires", form_);
    fields->addRow(tr("许可到期（本机时间）"), expires_);
    review_ = new QPushButton(tr("核对预约…"), form_);
    review_->setObjectName("LoomAiScheduledWorkflowReviewButton");
    review_->setAutoDefault(false);
    fields->addRow({}, review_);
    layout->addWidget(form_);

    layout->addWidget(new QLabel(tr("本会话预约"), this));
    rows_ = new QListWidget(this);
    rows_->setObjectName("LoomAiScheduledWorkflowRows");
    rows_->setWordWrap(true);
    layout->addWidget(rows_, 1);
    status_ = valueLabel({}, "LoomAiScheduledWorkflowStatus", this);
    status_->hide();
    layout->addWidget(status_);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, this);
    cancel_ = actions->addButton(tr("取消选中的预约"), QDialogButtonBox::ActionRole);
    cancel_->setObjectName("LoomAiScheduledWorkflowCancel");
    layout->addWidget(actions);

    connect(choose, &QPushButton::clicked, this, [this] {
        auto* picker = new QFileDialog(this, tr("为摘要选择 UTF-8 文本"));
        picker->setObjectName("LoomAiScheduledWorkflowPicker");
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setFileMode(QFileDialog::ExistingFile);
        picker->setNameFilters({tr("文本与 Markdown (*.txt *.md *.markdown)"), tr("所有文件 (*)")});
        connect(picker, &QFileDialog::fileSelected, this, [this](const QString& path) {
            if (isVisible() && form_->isEnabled()) material_->setText(path);
        });
        picker->open();
    });
    const auto edited = [this] {
        reviewRequest_.clear();
        showError({});
        updateActions();
    };
    connect(material_, &QLineEdit::textChanged, this, edited);
    connect(prompt_, &QPlainTextEdit::textChanged, this, edited);
    const auto updateRuleFields = [this, maxRunsLabel] {
        const bool recurring = isRecurring();
        maxRuns_->setVisible(recurring);
        maxRunsLabel->setVisible(recurring);
    };
    connect(schedule_, &ReminderScheduleEditor::changed, this, [edited, updateRuleFields] {
        updateRuleFields();
        edited();
    });
    connect(maxRuns_, QOverload<int>::of(&QSpinBox::valueChanged), this, edited);
    connect(expires_, &QDateTimeEdit::dateTimeChanged, this, edited);
    updateRuleFields();
    connect(rows_, &QListWidget::currentRowChanged, this, &ScheduledWorkflowDialog::updateActions);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(review_, &QPushButton::clicked, this, [this] {
        const auto issue = schedule_->validationError();
        if (!issue.isEmpty()) { showError(issue); return; }
        const bool recurring = isRecurring();
        const qint64 due = recurring ? 0 : schedule_->firstAtUtcMs();
        const auto expires = expires_->dateTime().toMSecsSinceEpoch();
        if (expires <= std::max(due, QDateTime::currentMSecsSinceEpoch())) {
            showError(recurring ? tr("请选择将来的许可到期时间。") : tr("许可到期时间必须晚于执行时间。"));
            return;
        }
        reviewRequest_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ScheduledWorkflowDraft draft{material_->text(), prompt_->toPlainText(), due, expires, reviewRequest_};
        if (recurring) {
            draft.rule = schedule_->rule();
            draft.maxRuns = maxRuns_->value();
        }
        showError({});
        updateActions();
        Q_EMIT reviewRequested(draft);
    });
    connect(cancel_, &QPushButton::clicked, this, [this] {
        const auto* row = rows_->currentItem();
        if (row && row->data(Qt::UserRole + 1).toBool())
            Q_EMIT cancelRequested(row->data(Qt::UserRole).toString());
    });
    updateActions();
}

void ScheduledWorkflowDialog::updateActions()
{
    review_->setEnabled(form_->isEnabled() && schedule_->canSubmitMode() && reviewRequest_.isEmpty() &&
                        !material_->text().isEmpty() &&
                        !prompt_->toPlainText().trimmed().isEmpty());
    const auto* row = rows_->currentItem();
    cancel_->setEnabled(row && row->data(Qt::UserRole + 1).toBool());
}

void ScheduledWorkflowDialog::setRows(const QVector<ScheduledWorkflowRow>& rows)
{
    const auto* current = rows_->currentItem();
    const auto selectedId = current ? current->data(Qt::UserRole).toString() : QString{};
    const QSignalBlocker blocker(rows_);
    rows_->clear();
    for (const auto& row : rows) {
        QStringList details{row.status};
        if (row.rule) {
            const auto calendar = calendarLabel(*row.rule);
            details << calendar.summary << calendar.zone << tr("%1/%2 次").arg(row.admittedRuns).arg(row.approvedRuns);
        }
        if (row.dueAtUtcMs > 0) details << localTime(row.dueAtUtcMs);
        auto* item = new QListWidgetItem(tr("%1 · %2\n%3")
            .arg(row.materialName, row.model, details.join(tr(" · "))), rows_);
        item->setData(Qt::UserRole, row.id);
        item->setData(Qt::UserRole + 1, row.canCancel);
        if (row.id == selectedId) rows_->setCurrentItem(item);
    }
    if (rows_->currentRow() < 0 && rows_->count()) rows_->setCurrentRow(0);
    updateActions();
}

void ScheduledWorkflowDialog::setCreationAvailable(bool once, bool recurring)
{
    form_->setEnabled(once || recurring);
    schedule_->setFixedAvailable(once);
    schedule_->setCalendarAvailable(recurring);
    if (schedule_->canSubmitMode()) updateActions();
    else invalidateReview();
}

bool ScheduledWorkflowDialog::isRecurring() const
{
    return !schedule_->isFixed();
}

void ScheduledWorkflowDialog::invalidateReview()
{
    reviewRequest_.clear();
    updateActions();
}

bool ScheduledWorkflowDialog::completeReview(const QString& requestId)
{
    if (reviewRequest_.isEmpty() || requestId != reviewRequest_) return false;
    reviewRequest_.clear();
    updateActions();
    return true;
}

void ScheduledWorkflowDialog::showError(const QString& text)
{
    status_->setText(text);
    status_->setVisible(!text.isEmpty());
}

QDialog* ScheduledWorkflowDialog::review(const ScheduledWorkflowReview& review, bool isTemplate)
{
    auto* dialog = new QDialog(this);
    dialog->setProperty("confirmation", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("LoomAiScheduledWorkflowReviewDialog");
    dialog->setWindowTitle(tr("确认定时工作流"));
    dialog->resize(560, 430);
    auto* layout = new QVBoxLayout(dialog);
    layout->addWidget(valueLabel(isTemplate ? tr("到期后按本次许可向以下模型发送模板输入。") :
        tr("到期后按本次许可向以下模型发送资料快照和摘要指令。"),
                                 "LoomAiScheduledWorkflowReviewScope", dialog));
    auto* details = new QFormLayout;
    details->addRow(isTemplate ? tr("工作流") : tr("资料快照"), valueLabel(review.materialName, "LoomAiScheduledWorkflowReviewMaterial", dialog));
    details->addRow(tr("SHA-256"), valueLabel(review.sha256, "LoomAiScheduledWorkflowReviewSha256", dialog));
    details->addRow(tr("模型"), valueLabel(review.model, "LoomAiScheduledWorkflowReviewModel", dialog));
    details->addRow(tr("端点"), valueLabel(review.endpoint, "LoomAiScheduledWorkflowReviewEndpoint", dialog));
    if (review.rule) {
        const auto calendar = calendarLabel(*review.rule);
        details->addRow(tr("重复规则"), valueLabel(calendar.summary, "LoomAiScheduledWorkflowReviewRule", dialog));
        details->addRow(tr("IANA 时区"), valueLabel(calendar.zone, "LoomAiScheduledWorkflowReviewZone", dialog));
        details->addRow(tr("最多执行次数"), valueLabel(QString::number(review.maxRuns), "LoomAiScheduledWorkflowReviewMaxRuns", dialog));
    } else {
        details->addRow(tr("执行时间"), valueLabel(reviewTime(review.dueAtUtcMs), "LoomAiScheduledWorkflowReviewDue", dialog));
    }
    details->addRow(tr("许可到期"), valueLabel(reviewTime(review.expiresAtUtcMs), "LoomAiScheduledWorkflowReviewExpires", dialog));
    auto* prompt = new QPlainTextEdit(review.prompt, dialog);
    prompt->setObjectName("LoomAiScheduledWorkflowReviewPrompt");
    prompt->setReadOnly(true);
    prompt->setMaximumHeight(96);
    details->addRow(isTemplate ? tr("模板输入") : tr("摘要指令"), prompt);
    layout->addLayout(details);
    if (!review.preview.isEmpty()) {
        auto* preview = new QPlainTextEdit(review.preview, dialog);
        preview->setObjectName("LoomAiScheduledWorkflowReviewPreview");
        preview->setReadOnly(true);
        preview->setMaximumHeight(100);
        layout->addWidget(new QLabel(tr("资料快照预览"), dialog));
        layout->addWidget(preview);
    }
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel, dialog);
    auto* confirm = actions->addButton(tr("确认预约"), QDialogButtonBox::AcceptRole);
    confirm->setObjectName("LoomAiScheduledWorkflowConfirm");
    confirm->setAutoDefault(false);
    actions->button(QDialogButtonBox::Cancel)->setDefault(true);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(confirm, &QPushButton::clicked, dialog, &QDialog::accept);
    return dialog;
}
} // namespace loom::chat
