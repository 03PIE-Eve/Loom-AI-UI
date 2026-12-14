#include "files.hpp"
#include "presentation.hpp"

#include <QBuffer>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QImageReader>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>

namespace loom::chat {
std::optional<ports::SessionImage> Workbench::validateImage(const QString& name, QByteArray bytes)
{
    // Bound compressed and decoded size before creating an approval thumbnail.
    constexpr qint64 byteLimit = 4 * 1024 * 1024;
    if (bytes.isEmpty() || bytes.size() > byteLimit || name.isEmpty()) return {};
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&buffer);
    const auto format = reader.format();
    if (format != "png" && format != "jpeg") return {};
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > 4096 || size.height() > 4096 ||
        qint64(size.width()) * size.height() > 8 * 1024 * 1024 || reader.read().isNull()) return {};
    return ports::SessionImage{name, bytes, format == "png" ? "image/png" : "image/jpeg", {}, {}};
}

void Workbench::chooseImage()
{
    if (archived_ || submitting_ || agent_ || !route_.imageInputEnabled) return;
    auto* picker = new QFileDialog(this, tr("选择本轮图片"));
    picker->setObjectName("LoomAiImagePicker");
    picker->setFileMode(QFileDialog::ExistingFile);
    picker->setNameFilter(tr("图片 (*.png *.jpg *.jpeg)"));
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker, &QFileDialog::fileSelected, this, [this, revision = attachmentRevision_](const QString& path) {
        if (revision != attachmentRevision_ || archived_ || submitting_ || agent_ || !route_.imageInputEnabled) return;
        constexpr qint64 byteLimit = 4 * 1024 * 1024;
        const QFileInfo source(path);
        QFile file(path);
        const auto image = source.isFile() && source.size() <= byteLimit && file.open(QIODevice::ReadOnly)
            ? validateImage(source.fileName(), file.read(byteLimit + 1)) : std::nullopt;
        if (!image || file.error() != QFile::NoError) {
            showError(tr("无法添加图片。请选择 PNG 或 JPEG，最多 4 MiB、单边 4096 像素、总计 8 百万像素。"));
            return;
        }
        clearAttachment();
        image_ = image;
        updateAttachment();
        updateActions();
        showError({});
        editor_->setFocus();
    });
    picker->open();
}

void Workbench::attachFile(const ports::WorkspaceBrowserScope& scope, const QString& path, const QByteArray& digest)
{
    if (archived_ || submitting_ || scope.workspaceId != workspace_) return;
    if (!acceptsAttachment()) { showError(tr("请先切换至默认 Agent 或直接问答。")); return; }
    clearAttachment();
    file_ = ports::SessionFile{scope.workspaceId, scope.root.identity, path, digest, {}, {}};
    updateActions();
    if (width() < 655) files_->hidePanel();
    updateAttachment();
    showError({});
    editor_->setFocus();
}

void Workbench::invalidateFile()
{
    revokeFileReview();
    invalidateDirectories();
    invalidateSearch();
    if (file_ || search_) clearAttachment();
}

void Workbench::clearAttachment()
{
    ++attachmentRevision_;
    if (approval_) approval_->reject();
    image_.reset();
    imageSourceRun_.clear();
    file_.reset();
    search_.reset();
    searchToolGeneration_.clear();
    document_.reset();
    excerpt_.reset();
    readDraft_.reset();
    updateAttachment();
    updateActions();
}

void Workbench::updateAttachment()
{
    const QString name = readDraft_ ? tr("原文节录 · %1 · %2 字节").arg(readDraft_->name).arg(readDraft_->text.toUtf8().size()) :
        file_ ? file_->relativeFile : image_ ? image_->name : document_ ? document_->name : search_ ?
        tr("查找 · %1").arg(search_->relativeDirectory.isEmpty() ? tr("工作区根目录") : search_->relativeDirectory) : QString{};
    attachment_->setVisible(!name.isEmpty());
    attachment_->setAccessibleName(tr("移除本轮资料 %1").arg(name));
    attachment_->setToolTip(attachment_->accessibleName().toHtmlEscaped());
    attachment_->setText(attachment_->fontMetrics().elidedText(name, Qt::ElideMiddle, qMax(36, column_->width() - 80))
                         .replace("&", "&&") + "  ×");
}

void Workbench::approveScope(ports::SubmitIntent intent)
{
    const bool history = !intent.historyApproval.isEmpty();
    const bool skill = ports::isWorkspaceSearchSkillPreset(intent.presetId);
    const auto generation = skill ? searchToolGeneration_ : QString{};
    if (skill && (!currentSearchSkill(intent, generation) || !routeCurrent(intent.route))) {
        refreshModel();
        showError(tr("模型、检索技能或工具已变化，请重新选择技能版本。"));
        return;
    }
    const auto compaction = intent.agent ? ports::AutoCompactionState{} : autoCompactionState(intent.route);
    const auto name = file_ ? file_->relativeFile : image_ ? image_->name : document_ ? document_->name : QString{};
    QPixmap thumbnail;
    if (image_ && thumbnail.loadFromData(image_->bytes))
        thumbnail = thumbnail.scaled(128, 128, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QStringList lines;
    if (reviewChoice_) lines << reviewNotice_->text() << QString{};
    if (search_) {
        const auto root = QDir::toNativeSeparators(QDir(files_->scope().root.path).filePath(search_->relativeDirectory));
        if (skill) {
            lines << tr("技能版本　%1").arg(presetLabel()) << tr("检索目录　%1").arg(root)
                  << tr("仅发送本轮问题和技能指令，不附加历史或资料。每次文本检索需单独批准，"
                        "匹配片段将发给下列模型。此技能不能读取原文件。");
        } else {
            lines << tr("允许 Agent 在「%1」内请求检索吗？检索和后续读取需逐次批准，批准后的结果将发送给下列模型。").arg(root);
        }
    } else if (readDraft_) {
        lines << tr("仅发送本轮问题和「%1」中选中的原文节录（%2 字节）。其余原文和历史留在本机。")
                 .arg(readDraft_->name).arg(readDraft_->text.toUtf8().size());
    } else if (excerpt_) {
        lines << tr("仅发送本轮问题和所选回答节录，不附带其他历史内容。");
    } else if (!name.isEmpty()) {
        lines << tr("本轮将发送问题和「%1」的内容。").arg(name);
    }
    if (history) lines << tr("此前问答可能涉及资料、图片、工作区检索结果或本地工件。"
                             "是否同时发送历史问答文字及已应用的摘要？其中可能包含原文节录。旧附件和工件保留在本机。");
    if (compaction.enabled && compaction.supported) {
        if (file_ || image_ || document_ || readDraft_)
            lines << tr("已开启自动压缩。允许同一服务通过 /tokenize 计量本轮问题和获准的本轮附件，仅发送本轮时也允许计量。");
        else if (history)
            lines << tr("包含历史时，同一服务可通过 /tokenize 计量获准的问答文字并自动压缩较早的问答。");
    }
    lines << QString{} << intent.route.model << intent.route.endpoint;
    const auto title = skill ? tr("确认工作区检索技能") :
        history ? tr("本轮历史范围") : search_ ? tr("确认检索范围") : tr("确认发送本轮资料");
    auto* confirm = confirmation(this, title, lines.join('\n'), history ? tr("包含历史发送") : tr("确认发送"),
                                 thumbnail, history, readDraft_ ? readDraft_->text : QString{});
    approval_ = confirm;
    confirm->setObjectName(skill ? "LoomAiApproveSearchSkill" : history ? "LoomAiHistoryConsent" : "LoomAiApproveAttachment");
    if (skill) confirm->setToolTip(intent.presetId);
    connect(confirm, &QDialog::finished, this,
            [this, confirm, history, compaction, generation, revision = attachmentRevision_, intent = std::move(intent)](int answer) mutable {
        if (approval_ != confirm) return;
        approval_.clear();
        if (answer != QDialog::Accepted && !(history && answer == CurrentOnly)) return;
        ports::ModelRoute current;
        const auto read = models_.withService([&current](ports::ModelSettingsPort& models) { current = models.current(); });
        if (!read.hasValue() || revision != attachmentRevision_ || submitting_ || archived_ || !activeRun_.isEmpty()
            || intent.text != editor_->toPlainText().trimmed() || intent.sessionId != selected_
            || intent.workspaceId != workspace_ || intent.agent != agent_ || (intent.agent && !agentAvailable_)
            || intent.presetId != preset_ || !validExcerpt() || (history && intent.historyApproval != historyApproval_)
            || (readDraft_ && (!readDraftValid() || !intent.currentOnly || intent.agent))
            || current.model != intent.route.model
            || current.endpoint != intent.route.endpoint || current.revision != intent.route.revision
            || (!intent.agent && !matchesAutoCompaction(compaction, intent.route))
            || (intent.search && (!canSearch() || files_->scope().root.identity != intent.search->rootIdentity))
            || (intent.image && !current.imageInputEnabled) || (intent.file && !files_->available())) {
            refreshModel();
            showError(tr("会话、资料、模型或压缩设置已变化，请重新确认本轮消息。"));
            return;
        }
        if (answer == CurrentOnly) {
            intent.currentOnly = true;
            intent.historyApproval.clear();
        }
        if (intent.file) {
            intent.file->approvedEndpoint = current.endpoint;
            intent.file->approvedModel = current.model;
        }
        if (intent.image) {
            intent.image->approvedEndpoint = current.endpoint;
            intent.image->approvedModel = current.model;
        }
        if (intent.document) {
            intent.document->approvedEndpoint = current.endpoint;
            intent.document->approvedModel = current.model;
        }
        submit(std::move(intent), generation);
    });
    confirm->open();
}
} // namespace loom::chat
