#include "report.hpp"
#include "local_markdown_browser.hpp"
#include "report_pdf.hpp"

#include <QFileDialog>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QVBoxLayout>

namespace loom::chat {
namespace {
bool writeText(const QString& path, const QString& markdown)
{
    QSaveFile output(path);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly)) return false;
    const auto bytes = markdown.toUtf8();
    return output.write(bytes) == bytes.size() && output.commit();
}
} // namespace

Report::Report(QWidget* owner, const QString& text, const QStringList& references) : QDialog(owner), markdown_(text)
{
    setObjectName("LoomAiReportPreview");
    setProperty("confirmation", true);
    setWindowTitle(tr("报告预览"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(660, 520);
    if (!markdown_.endsWith('\n')) markdown_ += '\n';
    if (!references.isEmpty()) {
        markdown_ += "\n## " + tr("引用资料") + "\n\n";
        for (const auto& label : references) markdown_ += "    " + label.simplified() + '\n';
    }
    auto* stack = new QVBoxLayout(this);
    auto* content = new LocalMarkdownBrowser(this);
    content->setObjectName("LoomAiReportContent");
    content->setAccessibleName(windowTitle());
    content->showMarkdown(markdown_);
    stack->addWidget(content, 1);
    status_ = new QLabel(this);
    status_->setObjectName("LoomAiReportStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    stack->addWidget(status_);
    auto* actions = new QHBoxLayout;
    auto* markdown = new QPushButton(tr("导出 Markdown…"), this);
    markdown->setObjectName("LoomAiExportMarkdown");
    auto* pdf = new QPushButton(tr("导出 PDF…"), this);
    pdf->setObjectName("LoomAiExportPdf");
    auto* close = new QPushButton(tr("关闭"), this);
    close->setDefault(true);
    actions->addWidget(markdown);
    actions->addWidget(pdf);
    actions->addStretch();
    actions->addWidget(close);
    stack->addLayout(actions);
    connect(markdown, &QPushButton::clicked, this, [this] { exportTo(false); });
    connect(pdf, &QPushButton::clicked, this, [this] { exportTo(true); });
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(this, &QDialog::finished, this, [this] { if (picker_) picker_->reject(); });
}

void Report::exportTo(bool pdf)
{
    if (picker_) return;
    auto* picker = new QFileDialog(this, pdf ? tr("导出 PDF") : tr("导出 Markdown"));
    picker_ = picker;
    picker->setObjectName("LoomAiReportPicker");
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setAcceptMode(QFileDialog::AcceptSave);
    picker->setDefaultSuffix(pdf ? "pdf" : "md");
    picker->selectFile(pdf ? "report.pdf" : "report.md");
    picker->setNameFilter(pdf ? "PDF (*.pdf)" : "Markdown (*.md)");
    connect(picker, &QDialog::rejected, this, [this, picker] {
        if (picker_ == picker) picker_.clear();
    });
    connect(picker, &QFileDialog::fileSelected, this, [this, picker, pdf](const QString& path) {
        if (picker_ != picker || !isVisible()) return;
        picker_.clear();
        const auto ok = QFileInfo(path).isAbsolute() && (pdf ? saveReportPdf(path, markdown_) : writeText(path, markdown_));
        status_->setText(ok ? tr("已导出到 %1").arg(QDir::toNativeSeparators(path))
                            : tr("导出失败，请选择可写的位置后重试。"));
    });
    picker->open();
}
} // namespace loom::chat
