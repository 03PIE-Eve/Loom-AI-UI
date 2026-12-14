#include "workbench.hpp"
#include "transcript.hpp"
#include "user_question_card.hpp"
#include <loom_ai/workspace_read_artifact.hpp>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace loom::chat {
namespace {
using Preview = ports::ReadArtifactPreview;

ports::ReadArtifactSnapshot readScope(const ReadArtifacts& source, const QString& id, const QString& workspace)
{
    if (!source || id.isEmpty() || workspace.isEmpty()) return {};
    ports::ReadArtifactSnapshot state;
    const auto result = source->withService([&](ports::ReadArtifactSessionPort& port) { state = port.readArtifacts(); });
    if (!result.hasValue() || !state.available || state.sessionId != id || state.workspaceId != workspace) return {};
    return state;
}

bool sameRoute(const ports::ModelRoute& expected, const ports::ModelRoute& current)
{
    return !current.model.isEmpty() && !current.endpoint.isEmpty() && expected.model == current.model &&
           expected.endpoint == current.endpoint && expected.revision == current.revision;
}

QString selectedExcerpt(const QTextCursor& cursor, const QString& original)
{
    const int start = cursor.selectionStart(), length = cursor.selectionEnd() - start;
    if (length <= 0 || length > ports::maxWorkspaceToolResultBytes || start < 0 || start > original.size() - length)
        return {};
    const auto selected = original.mid(start, length);
    if (!selected.isValidUtf16() || selected.toUtf8().size() > ports::maxWorkspaceToolResultBytes ||
        selected != HistoryExcerpt::displayText(cursor.selectedText())) return {};
    return selected;
}
} // namespace

void Workbench::bindReadArtifacts(ReadArtifacts source)
{
    invalidateReadArtifact();
    transcript_->updateReadArtifacts({}, {});
    readArtifacts_ = std::move(source);
    updateReadArtifacts();
}

void Workbench::updateReadArtifacts()
{
    readState_ = readScope(readArtifacts_, selected_, workspace_);
    transcript_->updateReadArtifacts(readState_.pendingReads, readState_.artifacts);
    if ((readView_ && (readPreviewArchived_ != archived_ || !readState_.artifacts.contains(readPreviewRun_))) ||
        (readDraft_ && !readDraftValid()))
        invalidateReadArtifact();
}

void Workbench::invalidateReadArtifact()
{
    readPreviewRun_.clear();
    if (readView_) readView_->reject();
    if (readDraft_) {
        clearAttachment();
        if (!submitting_) showError(tr("原文节录许可已失效，请从原回答重新选取。"));
    }
}

bool Workbench::readDraftValid() const
{
    return readDraft_ && readArtifacts_ && !archived_ && !agent_ && !image_ && !file_ && !document_ && !search_ &&
           readState_.available && readState_.sessionId == selected_ && readState_.workspaceId == workspace_ &&
           readState_.artifacts.contains(readDraft_->selection.runId) && !readDraft_->selection.permit.isEmpty() &&
           sameRoute(readDraft_->route, route_);
}

bool Workbench::mayRetain(const QString& run, const QString& action) const
{
    return !archived_ && !action.isEmpty() && readState_.pendingReads.value(run) == action &&
           readScope(readArtifacts_, selected_, workspace_).pendingReads.value(run) == action;
}

void Workbench::openReadArtifact(const QString& run)
{
    if (readView_ || approval_ || submitting_ || !readArtifacts_ || !readState_.artifacts.contains(run)) return;
    if (!readScope(readArtifacts_, selected_, workspace_).artifacts.contains(run)) {
        updateReadArtifacts();
        showError(tr("本地文件原文已不可用。"));
        return;
    }
    // A new preview replaces the preceding single-use permit, even for the same file.
    if (readDraft_) clearAttachment();
    refreshModel();
    auto* dialog = new QDialog(this);
    readView_ = dialog;
    readPreviewRun_ = run;
    readPreviewArchived_ = archived_;
    dialog->setObjectName("LoomAiWorkspaceReadArtifact");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setProperty("confirmation", true);
    dialog->setWindowTitle(tr("本地文件原文"));
    dialog->resize(660, 475);
    auto* stack = new QVBoxLayout(dialog);
    auto* status = new QLabel(tr("正在核验本地原文…"), dialog);
    status->setObjectName("LoomAiWorkspaceReadArtifactStatus");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    stack->addWidget(status);
    auto* original = new QPlainTextEdit(dialog);
    original->setObjectName("LoomAiWorkspaceReadArtifactText");
    original->setAccessibleName(dialog->windowTitle());
    original->setReadOnly(true);
    original->setLineWrapMode(QPlainTextEdit::NoWrap);
    stack->addWidget(original, 1);
    auto* note = new QLabel(dialog);
    note->setTextFormat(Qt::PlainText);
    note->setWordWrap(true);
    stack->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    auto* use = buttons->addButton(agent_ ? tr("切换为直接问答并引用节录") : tr("引用选中的节录"), QDialogButtonBox::ActionRole);
    use->setObjectName("LoomAiUseWorkspaceReadArtifact");
    use->setEnabled(false);
    use->setAutoDefault(false);
    stack->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (readView_ != dialog) return;
        readPreviewRun_.clear();
        readView_.clear();
    });
    dialog->open();
    auto data = std::make_shared<Preview>();
    readArtifacts_->invoke([session = selected_, run, data](ports::ReadArtifactSessionPort& port) {
        return port.openReadArtifact(session, run, data);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), target = QPointer<QDialog>(dialog), run,
                            original, use, note, status, data](const pr::Result<void>& result) {
        if (!view || !target || !target->isVisible() || view->readView_ != target || view->readPreviewRun_ != run) return;
        if (!result.hasValue() || data->sessionId != view->selected_ || data->workspaceId != view->workspace_ ||
            data->runId != run || data->archived != view->archived_ || !view->readState_.artifacts.contains(run) ||
            data->fileSha256.size() != 64 || data->name.isEmpty() || data->text.isEmpty() ||
            data->text.size() > ports::maxWorkspaceReadArtifactBytes || !data->text.isValidUtf16() ||
            data->text.contains(QChar::Null)) {
            status->setText(tr("无法验证或读取这份本地文件原文。"));
            return;
        }
        status->setText(tr("%1 · 保存在本机的原文").arg(data->name));
        status->setToolTip(QString::fromLatin1(data->fileSha256));
        original->setPlainText(data->text);
        if (data->archived || data->permit.isEmpty() || !sameRoute(data->route, view->route_)) {
            note->setText(tr("当前仅可在本机查看。"));
            return;
        }
        auto update = [view, original, data, use, note] {
            if (!view) return;
            const auto cursor = original->textCursor();
            const auto text = selectedExcerpt(cursor, data->text);
            use->setEnabled(!text.isEmpty() && !view->archived_ && !view->submitting_ && view->activeRun_.isEmpty() &&
                            !view->questions_->ownsComposer() && sameRoute(data->route, view->route_));
            if (!cursor.hasSelection()) note->setText(tr("选取要引用的文字，按 UTF-8 计算最多 4 KiB。"));
            else if (text.isEmpty()) note->setText(tr("选区超过 4 KiB 或包含不完整字符，请重新选择。"));
            else note->setText(tr("已选 %1 字节。发送时只包含问题和这段文字。").arg(text.toUtf8().size()));
        };
        connect(original, &QPlainTextEdit::selectionChanged, target, update);
        update();
        connect(use, &QPushButton::clicked, target, [view, target, original, data, note] {
            if (!view || !target || !target->isVisible() || view->readView_ != target || view->approval_) return;
            const auto cursor = original->textCursor();
            const auto text = selectedExcerpt(cursor, data->text);
            if (text.isEmpty()) return;
            view->refreshModel();
            if (!sameRoute(data->route, view->route_) || data->sessionId != view->selected_ ||
                data->workspaceId != view->workspace_ || view->archived_ || view->submitting_ ||
                view->questions_->ownsComposer() || !view->activeRun_.isEmpty() ||
                !readScope(view->readArtifacts_, view->selected_, view->workspace_).artifacts.contains(data->runId)) {
                note->setText(tr("原文许可、模型或会话已变化，请重新选择。"));
                return;
            }
            const auto digest = QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex();
            const ports::ReadArtifactExcerpt selection{data->runId, data->permit, digest,
                cursor.selectionStart(), cursor.selectionEnd() - cursor.selectionStart()};
            view->clearAttachment();
            if (view->agent_) view->setAgent(false);
            view->readDraft_ = ReadDraft{selection, data->route, data->name, text};
            view->updateAttachment();
            view->updateActions();
            target->accept();
            view->editor_->setFocus();
        });
    });
}
} // namespace loom::chat
