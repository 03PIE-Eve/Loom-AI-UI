#include "files.hpp"
#include "presentation.hpp"

#include <QBuffer>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QImageReader>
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
    document_.reset();
    excerpt_.reset();
    updateAttachment();
    updateActions();
}

void Workbench::updateAttachment()
{
    const QString name = file_ ? file_->relativeFile : image_ ? image_->name : document_ ? document_->name : search_ ?
        tr("查找 · %1").arg(search_->relativeDirectory.isEmpty() ? tr("工作区根目录") : search_->relativeDirectory) : QString{};
    attachment_->setVisible(!name.isEmpty());
    attachment_->setAccessibleName(tr("移除本轮资料 %1").arg(name));
    attachment_->setToolTip(attachment_->accessibleName().toHtmlEscaped());
    attachment_->setText(attachment_->fontMetrics().elidedText(name, Qt::ElideMiddle, qMax(36, column_->width() - 80))
                         .replace("&", "&&") + "  ×");
}

void Workbench::approveAttachment(ports::SubmitIntent intent)
{
    const auto name = file_ ? file_->relativeFile : image_ ? image_->name : document_ ? document_->name :
        QDir::toNativeSeparators(QDir(files_->scope().root.path).filePath(search_->relativeDirectory));
    QPixmap thumbnail;
    if (image_ && thumbnail.loadFromData(image_->bytes))
        thumbnail = thumbnail.scaled(128, 128, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const auto prompt = search_ ?
        tr("允许 Agent 在「%1」内请求检索吗？检索和后续读取需逐次批准，批准后的结果将发送给下列模型。\n\n%2\n%3") :
        tr("是否将「%1」的内容随本轮问题发送给下列模型？\n\n%2\n%3");
    auto* confirm = confirmation(this, search_ ? tr("确认检索范围") : tr("确认发送本轮资料"),
        prompt.arg(name, intent.route.model, intent.route.endpoint), tr("确认发送"), thumbnail);
    approval_ = confirm;
    confirm->setObjectName("LoomAiApproveAttachment");
    connect(confirm, &QDialog::finished, this,
            [this, revision = attachmentRevision_, intent = std::move(intent)](int answer) mutable {
        approval_.clear();
        if (answer != QDialog::Accepted) return;
        ports::ModelRoute current;
        const auto read = models_.withService([&current](ports::ModelSettingsPort& models) { current = models.current(); });
        if (!read.hasValue() || revision != attachmentRevision_ || submitting_ || archived_ || !activeRun_.isEmpty()
            || intent.text != editor_->toPlainText().trimmed() || intent.sessionId != selected_
            || intent.workspaceId != workspace_ || intent.agent != agent_ || (intent.agent && !agentAvailable_)
            || intent.presetId != preset_ || !validExcerpt()
            || current.model != intent.route.model
            || current.endpoint != intent.route.endpoint || current.revision != intent.route.revision
            || (intent.search && (!canSearch() || files_->scope().root.identity != intent.search->rootIdentity))
            || (intent.image && !current.imageInputEnabled) || (intent.file && !files_->available())) {
            refreshModel();
            showError(tr("会话、资料或模型已变化，请重新确认本轮消息。"));
            return;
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
        submit(std::move(intent));
    });
    confirm->open();
}
} // namespace loom::chat
