#include "workbench.hpp"

#include <QFileDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
constexpr int limit = 4 * 1024 * 1024;

bool validText(const QByteArray& bytes)
{
    return !bytes.isEmpty() && bytes.size() <= limit && !bytes.contains('\0') && QString::fromUtf8(bytes).toUtf8() == bytes;
}

bool completed(const ports::SessionTurn& turn)
{
    return !turn.running && !turn.cancelled && turn.error.isEmpty() && !turn.question && !turn.answer.isEmpty();
}
} // namespace

bool Workbench::acceptsAttachment() const
{
    return !submitting_ && !archived_ && !approval_ && (preset_.isEmpty() || preset_ == "material-workflow") && !search_;
}

std::optional<ports::SessionDocument> Workbench::readDocument(const QString& path, QString& error)
{
    const QFileInfo source(path);
    QFile input(path);
    if (!source.isFile() || source.size() > limit || !input.open(QIODevice::ReadOnly)) {
        error = tr("请选择不超过 4 MiB 的可读文本文件。");
        return {};
    }
    auto bytes = input.read(limit + 1);
    if (bytes.startsWith("\xef\xbb\xbf")) bytes.remove(0, 3);
    if (input.error() != QFile::NoError || !validText(bytes)) {
        error = tr("文档为空、超过 4 MiB 或不是有效的 UTF-8 文本。");
        return {};
    }
    return ports::SessionDocument{source.fileName(), bytes, {}, {}};
}

void Workbench::chooseDocument()
{
    if (!acceptsAttachment()) return;
    auto* dialog = new QFileDialog(this, tr("选择本轮 UTF-8 文档"));
    dialog->setObjectName("LoomAiDocumentPicker");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::ExistingFile);
    dialog->setNameFilter(tr("文本文件 (*.txt *.md *.csv *.tsv *.json *.log *.xml *.yaml *.yml);;所有文件 (*)"));
    connect(dialog, &QFileDialog::fileSelected, this, [this, revision = attachmentRevision_](const QString& path) {
        if (revision != attachmentRevision_ || !acceptsAttachment()) return;
        QString error;
        auto document = readDocument(path, error);
        if (!document) { showError(error); return; }
        clearAttachment();
        document_ = std::move(document);
        updateAttachment();
        updateActions();
        editor_->setFocus();
        showError({});
    });
    dialog->open();
}

bool Workbench::validExcerpt() const
{
    if (!excerpt_) return true;
    return document_ && std::any_of(turns_.cbegin(), turns_.cend(), [this](const auto& turn) {
        return completed(turn) && turn.runId == excerpt_->runId && excerpt_->textFrom(turn.answer).toUtf8() == document_->utf8;
    });
}

void Workbench::chooseExcerpt(const QString& run)
{
    if (!acceptsAttachment()) return;
    const auto found = std::find_if(turns_.cbegin(), turns_.cend(), [&](const auto& turn) {
        return completed(turn) && turn.runId == run;
    });
    if (found == turns_.cend()) { showError(tr("未找到该条公开回答。")); return; }
    auto* dialog = new QDialog(this);
    dialog->setObjectName("LoomAiExcerptPicker");
    dialog->setProperty("confirmation", true);
    dialog->setWindowTitle(tr("选取公开回答节录"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(535, 405);
    auto* stack = new QVBoxLayout(dialog);
    stack->addWidget(new QLabel(tr("选择本轮要引用的文字。原始回答不会被修改。"), dialog));
    auto* text = new QPlainTextEdit(HistoryExcerpt::displayText(found->answer), dialog);
    text->setObjectName("LoomAiExcerptSource");
    text->setReadOnly(true);
    stack->addWidget(text, 1);
    auto* add = new QPushButton(tr("引用选中文本"), dialog);
    add->setObjectName("LoomAiUseExcerpt");
    add->setEnabled(false);
    connect(text, &QPlainTextEdit::copyAvailable, add, &QPushButton::setEnabled);
    stack->addWidget(add, 0, Qt::AlignRight);
    connect(add, &QPushButton::clicked, dialog,
            [this, text, run, dialog, original = found->answer, revision = attachmentRevision_] {
        const auto cursor = text->textCursor();
        const HistoryExcerpt selection{run, cursor.selectionStart(), cursor.selectionEnd() - cursor.selectionStart()};
        const auto bytes = selection.textFrom(original).toUtf8();
        if (revision != attachmentRevision_ || !acceptsAttachment() || !validText(bytes) ||
            std::none_of(turns_.cbegin(), turns_.cend(), [&](const auto& turn) {
                return completed(turn) && turn.runId == run && turn.answer == original;
            })) {
            dialog->reject();
            showError(tr("所选回答已变化或节录超过 4 MiB，请重新选择。"));
            return;
        }
        clearAttachment();
        excerpt_ = selection;
        document_ = ports::SessionDocument{selection.materialName(), bytes, {}, {}};
        updateAttachment();
        updateActions();
        dialog->accept();
        editor_->setFocus();
        showError({});
    });
    dialog->open();
}
} // namespace loom::chat
