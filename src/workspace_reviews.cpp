#include "files.hpp"
#include "transcript.hpp"
#include "workspace_review_dialog.hpp"
#include <QCheckBox>
#include <QDir>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
using ports::WorkspaceReviewGrant;
using ports::WorkspaceReviewInfo;
using ports::WorkspaceReviewSessionPort;

bool matches(const WorkspaceReviewGrant& selected, const std::optional<WorkspaceReviewGrant>& current)
{
    return current && selected.workspaceId == current->workspaceId && selected.rootIdentity == current->rootIdentity &&
           selected.generation == current->generation;
}

bool contains(const QVector<WorkspaceReviewInfo>& items, const WorkspaceReviewInfo& expected)
{
    return std::any_of(items.cbegin(), items.cend(), [&](const auto& item) {
        return item.historyId == expected.historyId && item.sessionId == expected.sessionId &&
               item.runId == expected.runId && item.metadata == expected.metadata;
    });
}
}

void Workbench::buildFileReview(QVBoxLayout* stack)
{
    reviewThisTurn_ = new QCheckBox(tr("记录本轮文件变更（仅本地）"), composer_);
    reviewThisTurn_->setObjectName("LoomAiReviewThisTurn");
    reviewThisTurn_->hide();
    stack->addWidget(reviewThisTurn_, 0, Qt::AlignLeft);
    reviewNotice_ = new QLabel(composer_);
    reviewNotice_->setObjectName("LoomAiWorkspaceReviewNotice");
    reviewNotice_->setTextFormat(Qt::PlainText);
    reviewNotice_->setWordWrap(true);
    reviewNotice_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    reviewNotice_->hide();
    stack->addWidget(reviewNotice_);
    connect(reviewThisTurn_, &QCheckBox::toggled, this, [this](bool checked) {
        if (!checked) { revokeFileReview(); return; }
        if (!submitting_ && !approval_ && activeRun_.isEmpty()) reviewChoice_ = fileReviewGrant();
        if (!reviewChoice_) { revokeFileReview(); return; }
        reviewNotice_->setText(tr("本轮前后仅在本机扫描工作区根目录「%1」内的文本文件，包括隐藏文件和忽略项，"
                                  "排除 .git。快照和差异正文不会发送给模型。")
                                   .arg(QDir::toNativeSeparators(files_->scope().root.path)));
        reviewNotice_->show();
    });
}

void Workbench::bindWorkspaceReviews(WorkspaceReviews source)
{
    revokeFileReview();
    closeFileReview();
    workspaceReviews_ = std::move(source);
    updateFileReviewCards();
    updateActions();
}

std::optional<WorkspaceReviewGrant> Workbench::fileReviewGrant() const
{
    if (!workspaceReviews_ || archived_ || !preset_.isEmpty() || search_ || readDraft_ ||
        (agent_ && !agentAvailable_)) return {};
    const auto& scope = files_->scope();
    if (!scope.available || workspace_.isEmpty() || workspace_ != scope.workspaceId ||
        scope.root.path.isEmpty() || scope.root.identity.isEmpty()) return {};
    QString generation;
    if (!workspaceReviews_->withService([&](WorkspaceReviewSessionPort& service) {
        generation = service.reviewGeneration();
    }).hasValue() || generation.isEmpty()) return {};
    return WorkspaceReviewGrant{workspace_, scope.root.identity, generation};
}

void Workbench::revokeFileReview()
{
    if (reviewChoice_) {
        reviewChoice_.reset();
        if (pendingScope_) pendingScope_->requestCancel();
        if (approval_) approval_->reject();
    }
    const QSignalBlocker guard(reviewThisTurn_);
    reviewThisTurn_->setChecked(false);
    reviewNotice_->hide();
}

void Workbench::refreshFileReview()
{
    const auto current = fileReviewGrant();
    if (reviewChoice_ && (!matches(*reviewChoice_, current) || (!activeRun_.isEmpty() && !submitting_)))
        revokeFileReview();
    reviewThisTurn_->setVisible(current.has_value());
    reviewThisTurn_->setEnabled(current && !submitting_ && activeRun_.isEmpty());
    if (current) {
        const auto notice = tr("比较工作区根目录「%1」中的文本，包含隐藏文件和忽略项，排除 .git。"
                               "仅限本轮在本机查看，不向模型发送变更内容。")
                                .arg(QDir::toNativeSeparators(files_->scope().root.path));
        reviewThisTurn_->setToolTip(notice.toHtmlEscaped());
        reviewThisTurn_->setAccessibleDescription(notice);
    }
}

bool Workbench::validateFileReview()
{
    if (!reviewChoice_ || matches(*reviewChoice_, fileReviewGrant())) return true;
    revokeFileReview();
    refreshFileReview();
    showError(tr("工作区目录或文件比较服务已变化，草稿已保留。请重新确认本轮选择。"));
    return false;
}

QVector<WorkspaceReviewInfo> Workbench::reviewRecords() const
{
    QVector<WorkspaceReviewInfo> records;
    if (!workspaceReviews_ || selected_.isEmpty() || !workspaceReviews_->withService([&](WorkspaceReviewSessionPort& service) {
        records = service.reviews(selected_);
    }).hasValue()) return {};
    QSet<QString> finished;
    for (const auto& turn : turns_) if (!turn.running && !turn.runId.isEmpty()) finished.insert(turn.runId);
    const auto stale = std::remove_if(records.begin(), records.end(), [&](const auto& item) {
        return item.historyId.isEmpty() || (!detailState_.historyId.isEmpty() && detailState_.historyId != item.historyId) ||
               item.sessionId != selected_ || !finished.contains(item.runId);
    });
    records.erase(stale, records.end());
    return records;
}

void Workbench::updateFileReviewCards()
{
    const auto records = reviewRecords();
    if (reviewedRun_ && !contains(records, *reviewedRun_)) closeFileReview();
    QHash<QString, QString> info;
    for (const auto& item : records) info.insert(item.runId, item.metadata);
    transcript_->updateWorkspaceReviews(info);
}

void Workbench::closeFileReview()
{
    reviewedRun_.reset();
    if (reviewDialog_) reviewDialog_->reject();
    reviewDialog_.clear();
}

void Workbench::openFileReview(const QString& run)
{
    if (!isVisible() || !workspaceReviews_) return;
    const auto records = reviewRecords();
    const auto found = std::find_if(records.cbegin(), records.cend(), [&](const auto& record) { return record.runId == run; });
    if (found == records.cend()) return;
    closeFileReview();
    reviewedRun_ = *found;
    auto* dialog = new WorkspaceReviewDialog(this, found->metadata);
    reviewDialog_ = dialog;
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (reviewDialog_ == dialog) {
            reviewedRun_.reset();
            reviewDialog_.clear();
        }
    });
    dialog->open();
    // Reopening a historical card must never cause another filesystem scan.
    if (!found->previewAvailable) { dialog->present({}); return; }
    auto report = std::make_shared<ports::WorkspaceReviewReport>();
    workspaceReviews_->invoke([item = *found, report](WorkspaceReviewSessionPort& service) {
        return service.previewReview(item, report);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), target = QPointer<WorkspaceReviewDialog>(dialog),
                           item = *found, report](const pr::Result<void>& result) {
        if (!view || !target || view->reviewDialog_.data() != target.data() || !target->isVisible()) return;
        if (!contains(view->reviewRecords(), item)) { view->closeFileReview(); return; }
        target->present(result.hasValue() ? report : nullptr);
    });
}
} // namespace loom::chat
