#include "workbench.hpp"
#include "conversation_diagnostics_dialog.hpp"
#include "local_markdown_browser.hpp"
#include "report.hpp"
#include "sidebar.hpp"
#include "transcript.hpp"

#include <QComboBox>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
QString reportStatus(const QString& status)
{
    if (status == "completed") return QObject::tr("已完成");
    if (status == "cancelled") return QObject::tr("已取消");
    if (status == "failed") return QObject::tr("失败");
    if (status == "interrupted") return QObject::tr("已中断");
    if (status == "running") return QObject::tr("运行中");
    if (status == "pending") return QObject::tr("等待中");
    return status;
}

bool sameReport(const ports::SessionReport& a, const ports::SessionReport& b)
{
    return a.runId == b.runId && a.childId == b.childId && a.role == b.role && a.prompt == b.prompt &&
           a.report == b.report && a.model == b.model && a.status == b.status && a.error == b.error;
}

QDialog* windowFor(Workbench* owner, const char* id, const QString& title)
{
    auto* dialog = new QDialog(owner);
    dialog->setWindowTitle(title);
    dialog->setObjectName(id);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setProperty("confirmation", true);
    return dialog;
}

QLabel* line(QDialog* owner, const QString& text)
{
    auto* label = new QLabel(owner);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setText(text);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}
} // namespace

void Workbench::bindDetails(Details source)
{
    ++detailGeneration_;
    if (detailDialog_) detailDialog_->reject();
    detailsSubscription_.reset();
    details_ = std::move(source);
    detailState_ = {};
    historyImageRun_.clear();
    childRun_.clear();
    if (!imageSourceRun_.isEmpty()) clearAttachment();
    if (!details_) {
        sidebar_->setCatalog({}, {});
        updateResources();
        updatePlanReview();
        return;
    }
    const auto bound = details_->withService([this](ports::SessionDetailsPort& provider) {
        detailsSubscription_ = provider.watch([view = QPointer<Workbench>(this)](const ports::SessionDetailsSnapshot& state) {
            if (!view || !view->details_) return;
            if (view->detailState_.historyId != state.historyId) {
                view->invalidateAutoCompaction();
                view->closeMaterialPreview();
                view->closeFileReview();
                view->revokeFileReview();
            }
            const bool changed = view->detailState_.historyId != state.historyId ||
                view->detailState_.sessionId != state.sessionId;
            if (changed) {
                ++view->detailGeneration_;
                view->historyImageRun_.clear();
                if (view->detailDialog_) view->detailDialog_->reject();
            }
            if (!view->childRun_.isEmpty() && view->detailDialog_ &&
                !std::equal(view->detailState_.reports.cbegin(), view->detailState_.reports.cend(),
                            state.reports.cbegin(), state.reports.cend(), sameReport))
                view->detailDialog_->reject();
            view->detailState_ = state;
            if (changed) {
                view->updateMaterials();
                view->updateFileReviewCards();
            }
            if (changed) view->updatePlanReview();
            view->sidebar_->setCatalog(state.historyId, state.catalog);
            if (!view->imageSourceRun_.isEmpty() &&
                (changed || !view->image_ || state.imageNames.value(view->imageSourceRun_) != view->image_->name))
                view->clearAttachment();
            if (!view->historyImageRun_.isEmpty() && state.imageNames.value(view->historyImageRun_) != view->historyImageName_) {
                ++view->detailGeneration_;
                view->historyImageRun_.clear();
                if (view->detailDialog_) view->detailDialog_->reject();
            }
            view->updateResources();
        });
    });
    if (!bound.hasValue()) details_.reset();
}

void Workbench::updateResources()
{
    QHash<QString, QString> types;
    if (details_ && detailState_.sessionId == selected_) {
        for (auto it = detailState_.imageNames.cbegin(); it != detailState_.imageNames.cend(); ++it)
            types.insert(it.key(), "image");
        for (const auto& child : detailState_.reports)
            types.insert(child.runId, child.role == "delegated-review" ? "delegated" : "team");
    }
    if (workflows_ && workflowState_.sessionId == selected_)
        for (const auto& run : workflowState_.workflows) types.insert(run.identity.owner.runId, "workflow");
    transcript_->updateResources(types);
}

void Workbench::openResource(const QString& run, const QString& type)
{
    if (type == "file-review") { openFileReview(run); return; }
    if (type == "retry") { retryTurn(run); return; }
    if (type == "read-artifact") { openReadArtifact(run); return; }
    if (type == "workflow") { openWorkflow(run); return; }
    if (!details_ || selected_.isEmpty() || detailState_.sessionId != selected_) return;
    if (type == "image") openHistoryImage(run);
    else if (type == "team" || type == "delegated") openChildren(run);
}

void Workbench::addDetailActions(QMenu* menu)
{
    if (!details_ || selected_.isEmpty() || selected_ != detailState_.sessionId) return;
    menu->addAction(tr("会话统计与诊断…"), this, &Workbench::openStatistics)->setObjectName("LoomAiStatistics");
}

void Workbench::openStatistics()
{
    if (!details_ || selected_.isEmpty() || selected_ != detailState_.sessionId || detailDialog_) return;
    const auto generation = ++detailGeneration_;
    auto* dialog = windowFor(this, "LoomAiSessionStatistics", tr("会话统计"));
    detailDialog_ = dialog;
    auto* stack = new QVBoxLayout(dialog);
    stack->setContentsMargins(20, 16, 20, 16);
    stack->setSpacing(14);
    const auto& data = detailState_;
    stack->addWidget(line(dialog, tr("%1 个任务 · %2 次运行 · %3 次完成")
                                  .arg(data.tasks).arg(data.runs).arg(data.completedRuns)));
    auto* usage = line(dialog, tr("输入 %1 tokens · 输出 %2 tokens\n%3 / %4 次模型调用报告了用量")
                              .arg(data.inputTokens).arg(data.outputTokens).arg(data.reportedCalls).arg(data.completedCalls));
    usage->setObjectName("LoomAiStatisticsUsage");
    stack->addWidget(usage);
    if (data.reportedCalls < data.completedCalls)
        stack->addWidget(line(dialog, tr("统计只包含模型实际返回的用量。")));
    auto* open = new QPushButton(tr("查看脱敏诊断…"), dialog);
    open->setObjectName("LoomAiOpenDiagnostics");
    stack->addWidget(open);
    connect(open, &QPushButton::clicked, dialog, [this, generation, dialog] {
        if (!details_ || generation != detailGeneration_) return;
        auto* diagnostics = new ConversationDiagnosticsDialog(dialog);
        diagnostics->setProperty("confirmation", true);
        auto output = std::make_shared<ports::SessionDiagnostic>();
        diagnostics->open();
        details_->invoke([id = selected_, output](ports::SessionDetailsPort& service) {
            return service.diagnostics(id, output);
        }).thenOn(scheduler_, [view = QPointer<Workbench>(this), target = QPointer<ConversationDiagnosticsDialog>(diagnostics),
                               generation, output](const pr::Result<void>& result) {
            if (!view || !target || view->detailGeneration_ != generation || !target->isVisible()) return;
            if (result.hasValue()) target->setDiagnostic(output->document, output->codes);
            else target->setDiagnostic({}, {});
        });
    });
    dialog->resize(360, dialog->sizeHint().height());
    dialog->open();
}

void Workbench::openHistoryImage(const QString& run)
{
    const auto name = detailState_.imageNames.value(run);
    if (name.isEmpty() || !details_ || detailDialog_) return;
    historyImageRun_ = run;
    historyImageName_ = name;
    const auto generation = ++detailGeneration_;
    const auto revision = attachmentRevision_;
    auto output = std::make_shared<ports::SessionImage>();
    details_->invoke([session = selected_, run, output](ports::SessionDetailsPort& service) {
        return service.historyImage(session, run, output);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), generation, run, name, output, revision]
                          (const pr::Result<void>& result) {
        if (!view || view->detailGeneration_ != generation || view->detailState_.imageNames.value(run) != name) return;
        auto image = result.hasValue() && output->name == name ? validateImage(name, output->bytes) : std::nullopt;
        if (!image || image->mime != output->mime) {
            view->historyImageRun_.clear();
            view->showError(tr("无法读取或验证原始图片。"));
            return;
        }
        auto* dialog = windowFor(view, "LoomAiHistoryImage", tr("历史图片"));
        view->detailDialog_ = dialog;
        auto* stack = new QVBoxLayout(dialog);
        stack->addWidget(line(dialog, name));
        auto* preview = new QLabel(dialog);
        QPixmap pixels;
        pixels.loadFromData(image->bytes);
        preview->setPixmap(pixels.scaled(485, 375, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        preview->setAlignment(Qt::AlignCenter);
        stack->addWidget(preview);
        auto* use = new QPushButton(tr("加入本轮资料"), dialog);
        use->setObjectName("LoomAiReuseImage");
        use->setEnabled(view->acceptsAttachment() && view->route_.imageInputEnabled && !view->agent_);
        stack->addWidget(use);
        if (!use->isEnabled()) stack->addWidget(line(dialog, tr("在直接问答中启用图片输入后可复用。")));
        connect(use, &QPushButton::clicked, dialog, [view, dialog, generation, run, image, revision] {
            if (!view || generation != view->detailGeneration_ || !view->acceptsAttachment() ||
                revision != view->attachmentRevision_ || !view->route_.imageInputEnabled || view->agent_) return;
            view->clearAttachment();
            view->image_ = image; // Only validated bytes, never the historical approval.
            view->imageSourceRun_ = run;
            view->updateAttachment();
            view->updateActions();
            dialog->accept();
            view->editor_->setFocus();
        });
        connect(dialog, &QDialog::finished, dialog, [view] { if (view) view->historyImageRun_.clear(); });
        dialog->open();
    });
}

void Workbench::openChildren(const QString& run)
{
    if (detailDialog_) return;
    QVector<ports::SessionReport> reports;
    for (const auto& child : detailState_.reports) if (child.runId == run) reports.append(child);
    if (reports.isEmpty()) return;
    auto* dialog = windowFor(this, "LoomAiChildReports", tr("子任务报告"));
    detailDialog_ = dialog;
    childRun_ = run;
    dialog->resize(575, 490);
    auto* stack = new QVBoxLayout(dialog);
    auto* roles = new QComboBox(dialog);
    roles->setObjectName("LoomAiChildRoles");
    for (const auto& child : reports) {
        const auto label = child.role == "reviewer" ? tr("审核") : child.role == "summarizer" ? tr("总结") : tr("委派审核");
        roles->addItem(label + " · " + reportStatus(child.status));
    }
    stack->addWidget(roles);
    auto* body = new LocalMarkdownBrowser(dialog);
    body->setObjectName("LoomAiChildReportText");
    auto* info = line(dialog, {});
    stack->addWidget(info);
    stack->addWidget(body, 1);
    auto* save = new QPushButton(tr("预览或导出报告…"), dialog);
    save->setObjectName("LoomAiChildExport");
    stack->addWidget(save);
    auto display = [roles, reports, info, body, save] {
        const auto& record = reports.at(roles->currentIndex());
        info->setText(tr("%1\n%2").arg(record.model, record.prompt));
        if (!record.report.isEmpty()) body->showMarkdown(record.report);
        else body->setPlainText(record.error.isEmpty() ? reportStatus(record.status) : record.error);
        save->setEnabled(!record.report.trimmed().isEmpty());
    };
    connect(roles, qOverload<int>(&QComboBox::currentIndexChanged), dialog, display);
    connect(save, &QPushButton::clicked, dialog, [dialog, roles, reports] {
        auto* report = new Report(dialog, reports.at(roles->currentIndex()).report, {});
        report->open();
    });
    connect(dialog, &QDialog::finished, this, [this] { childRun_.clear(); });
    display();
    dialog->open();
}
} // namespace loom::chat
