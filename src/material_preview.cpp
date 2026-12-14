#include "workbench.hpp"
#include "transcript.hpp"
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTextCodec>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
using ports::MaterialReference;

QVector<MaterialReference> references(const MaterialPreviews& provider, const QString& session, const QString& history)
{
    QVector<MaterialReference> items;
    if (!provider || session.isEmpty() || !provider->withService([&](ports::MaterialPreviewSessionPort& port) {
        items = port.materials(session);
    }).hasValue()) return {};
    const auto invalid = std::remove_if(items.begin(), items.end(), [&](const MaterialReference& item) {
        return item.sessionId != session || item.historyId.isEmpty() || (!history.isEmpty() && history != item.historyId) ||
               item.runId.isEmpty() || item.materialId.isEmpty() || item.name.isEmpty() || item.sha256.size() != 64;
    });
    items.erase(invalid, items.end());
    return items;
}

bool contains(const QVector<MaterialReference>& items, const MaterialReference& expected)
{
    return std::any_of(items.cbegin(), items.cend(), [&](const auto& item) { return sameMaterial(item, expected); });
}
}

void Workbench::bindMaterialPreviews(MaterialPreviews source)
{
    closeMaterialPreview();
    materialPreviews_ = std::move(source);
    updateMaterials();
}

void Workbench::closeMaterialPreview()
{
    materialSource_.reset();
    if (materialDialog_) materialDialog_->reject();
    materialDialog_.clear();
}

void Workbench::updateMaterials()
{
    const auto items = references(materialPreviews_, selected_, detailState_.historyId);
    if (materialSource_ && (!contains(items, *materialSource_) ||
        std::none_of(turns_.cbegin(), turns_.cend(), [&](const auto& turn) { return turn.runId == materialSource_->runId; })))
        closeMaterialPreview();
    transcript_->updateMaterials(items, [this](const auto& item) { previewMaterial(item); });
}

bool Workbench::currentMaterial(const MaterialReference& item) const
{
    return isVisible() && item.sessionId == selected_ && std::any_of(turns_.cbegin(), turns_.cend(), [&](const auto& turn) {
        return turn.runId == item.runId;
    }) && contains(references(materialPreviews_, selected_, detailState_.historyId), item);
}

void Workbench::previewMaterial(MaterialReference item)
{
    if (!currentMaterial(item)) { showError(tr("资料已变化，请重新选择。")); return; }
    closeMaterialPreview();
    auto* dialog = new QDialog(this);
    dialog->setObjectName("LoomAiReferencePreview");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("资料快照 · %1").arg(item.name));
    dialog->resize(620, 400);
    materialSource_ = item;
    materialDialog_ = dialog;
    auto* layout = new QVBoxLayout(dialog);
    auto* digest = new QLabel(dialog);
    digest->setObjectName("LoomAiReferenceDigest");
    digest->setTextFormat(Qt::PlainText);
    digest->setWordWrap(true);
    digest->setTextInteractionFlags(Qt::TextSelectableByMouse);
    digest->setText(tr("%1 · %2\nSHA-256  %3").arg(item.name, item.materialId, QString::fromLatin1(item.sha256)));
    layout->addWidget(digest);
    auto* status = new QLabel(tr("正在读取本轮资料快照…"), dialog);
    status->setObjectName("LoomAiReferenceStatus");
    status->setWordWrap(true);
    layout->addWidget(status, 1);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (materialDialog_ == dialog) {
            materialDialog_.clear();
            materialSource_.reset();
        }
    });
    dialog->open();
    const auto bytes = std::make_shared<QByteArray>();
    materialPreviews_->invoke([item, bytes](ports::MaterialPreviewSessionPort& service) {
        return service.preview(item, bytes);
    }).thenOn(scheduler_, [view = QPointer<Workbench>(this), target = QPointer<QDialog>(dialog),
                           status, layout, item, bytes](const pr::Result<void>& result) {
        if (!view || !target || view->materialDialog_ != target || !target->isVisible()) return;
        if (!view->currentMaterial(item)) { view->closeMaterialPreview(); return; }
        if (!result.hasValue() || bytes->size() > 4 * 1024 * 1024 ||
            QCryptographicHash::hash(*bytes, QCryptographicHash::Sha256).toHex() != item.sha256) {
            status->setText(tr("无法核实该资料快照。请重新打开原会话。"));
            return;
        }
        QTextCodec::ConverterState decode;
        const auto text = QTextCodec::codecForName("UTF-8")->toUnicode(bytes->constData(), bytes->size(), &decode);
        if (decode.invalidChars || decode.remainingChars || text.contains(QChar::Null)) {
            status->setText(tr("资料快照不是有效的 UTF-8 文本。"));
            return;
        }
        status->hide();
        auto* body = new QPlainTextEdit(target);
        body->setObjectName("LoomAiReferenceText");
        body->setReadOnly(true);
        body->setLineWrapMode(QPlainTextEdit::NoWrap);
        body->setPlainText(text);
        body->setAccessibleName(item.name);
        layout->insertWidget(1, body, 1);
    });
}
} // namespace loom::chat
