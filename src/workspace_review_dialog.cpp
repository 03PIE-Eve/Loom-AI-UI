#include "workspace_review_dialog.hpp"
#include "workspace_directory_reference.hpp"
#include <QDateTime>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QVBoxLayout>

namespace loom::chat {
namespace {
using Kind = loom_ai::ports::WorkspaceReviewKind;
using Report = loom_ai::ports::WorkspaceReviewReport;

QString code(Kind kind)
{
    switch (kind) {
    case Kind::Added: return "added";
    case Kind::Removed: return "removed";
    case Kind::Modified: return "modified";
    case Kind::Unavailable: return "unavailable";
    }
    return {};
}

QJsonObject readInfo(const QString& metadata)
{
    if (metadata.size() > 512 * 1024) return {};
    const auto info = QJsonDocument::fromJson(metadata.toUtf8()).object();
    const auto state = info.value("state").toString();
    if (!info.value("files").isArray() || (state != "complete" && state != "partial" && state != "unavailable")) return {};
    const auto files = info.value("files").toArray();
    if (files.size() > 512 || (state == "unavailable" && !files.isEmpty())) return {};
    QSet<QString> seen;
    for (const auto& value : files) {
        const auto file = value.toObject();
        const auto path = file.value("path").toString();
        const auto kind = file.value("kind").toString();
        if (!isWorkspaceDirectoryPath(path) || path.split('/').contains(".git", Qt::CaseInsensitive) || seen.contains(path) ||
            (kind != "added" && kind != "removed" && kind != "modified" && kind != "unavailable") ||
            file.value("added").toInt(-1) < 0 || file.value("removed").toInt(-1) < 0 || !file.value("truncated").isBool()) return {};
        seen.insert(path);
    }
    return info;
}

QString label(const QJsonObject& file)
{
    const auto kind = file.value("kind").toString();
    const auto type = kind == "added" ? QObject::tr("新增") : kind == "removed" ? QObject::tr("删除") :
                      kind == "modified" ? QObject::tr("修改") : QObject::tr("无法判断");
    auto text = file.value("path").toString() + "  " + type;
    if (kind != "unavailable") text += QString("  +%1 / −%2").arg(file.value("added").toInt()).arg(file.value("removed").toInt());
    return text;
}

QString heading(const QJsonObject& info)
{
    const auto files = info.value("files").toArray();
    if (info.value("state") == "unavailable") return QObject::tr("未取得两次采集结果，无法判断文件变更。");
    int added = 0, removed = 0, modified = 0;
    for (const auto& value : files) {
        const auto kind = value.toObject().value("kind").toString();
        if (kind == "added") ++added;
        if (kind == "removed") ++removed;
        if (kind == "modified") ++modified;
    }
    if (files.isEmpty() && info.value("state") == "complete") return QObject::tr("本轮两次采集之间未发现文件变更。");
    auto title = QObject::tr("文件变更 · 新增 %1 · 修改 %2 · 删除 %3").arg(added).arg(modified).arg(removed);
    if (info.value("state") == "partial") title += QObject::tr("\n仅完成部分比较，未列出的文件也可能有变更。");
    return title;
}

bool matches(const QJsonObject& info, const Report& report)
{
    const auto rows = info.value("files").toArray();
    if (report.changes.size() != rows.size() || (info.value("state") == "partial") != report.incomplete) return false;
    for (int i = 0; i < rows.size(); ++i) {
        const auto row = rows.at(i).toObject();
        const auto& change = report.changes.at(i);
        if (change.relativeFile != row.value("path").toString() || code(change.kind) != row.value("kind").toString() ||
            change.added != row.value("added").toInt() || change.removed != row.value("removed").toInt() ||
            change.previewTruncated != row.value("truncated").toBool()) return false;
    }
    return true;
}
}

QString workspaceReviewSummary(const QString& metadata)
{
    const auto info = readInfo(metadata);
    if (info.isEmpty()) return {};
    const auto files = info.value("files").toArray();
    QStringList lines{heading(info)};
    for (int i = 0; i < qMin(files.size(), 5); ++i) lines.append(label(files.at(i).toObject()));
    if (files.size() > 5) lines.append(QObject::tr("另有 %1 个文件").arg(files.size() - 5));
    return lines.join('\n');
}

WorkspaceReviewDialog::WorkspaceReviewDialog(QWidget* owner, const QString& metadata)
    : QDialog(owner), info_(readInfo(metadata))
{
    setObjectName("LoomAiWorkspaceReview");
    setWindowTitle(tr("本轮文件变更 · 仅本地"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(690, 520);
    auto* stack = new QVBoxLayout(this);
    status_ = new QLabel(tr("正在打开本次采集结果…"), this);
    status_->setObjectName("LoomAiWorkspaceReviewStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    stack->addWidget(status_);
    files_ = new QListWidget(this);
    files_->setObjectName("LoomAiWorkspaceReviewFiles");
    files_->setAccessibleName(tr("采集到变更的文件"));
    files_->hide();
    stack->addWidget(files_, 1);
    diff_ = new QPlainTextEdit(this);
    diff_->setObjectName("LoomAiWorkspaceReviewDiff");
    diff_->setAccessibleName(tr("只读文件差异，列为原行号、新行号和内容"));
    diff_->setReadOnly(true);
    diff_->setLineWrapMode(QPlainTextEdit::NoWrap);
    diff_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diff_->hide();
    stack->addWidget(diff_, 2);
    auto* close = new QPushButton(tr("关闭"), this);
    close->setObjectName("LoomAiCloseWorkspaceReview");
    stack->addWidget(close, 0, Qt::AlignRight);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(files_, &QListWidget::currentRowChanged, this, &WorkspaceReviewDialog::selectFile);
}

void WorkspaceReviewDialog::present(std::shared_ptr<const Report> report)
{
    if (info_.isEmpty()) { status_->setText(tr("无法核对本轮文件清单。")); return; }
    const auto rows = info_.value("files").toArray();
    auto status = heading(info_);
    if (info_.contains("startedAtUtcMs") && info_.contains("endedAtUtcMs")) {
        const auto local = [this](const char* field) {
            return QDateTime::fromMSecsSinceEpoch(info_.value(field).toVariant().toLongLong()).toString("yyyy-MM-dd HH:mm:ss");
        };
        status += tr("\n本地采集时间 %1 至 %2").arg(local("startedAtUtcMs"), local("endedAtUtcMs"));
    }
    if (report && matches(info_, *report)) report_ = std::move(report);
    if (!rows.isEmpty() && !report_) status += tr("\n已保留历史清单，差异正文已释放。");
    status_->setText(status);
    for (const auto& value : rows) {
        const auto file = value.toObject();
        auto* item = new QListWidgetItem(label(file), files_);
        item->setData(Qt::UserRole, file.value("path").toString());
        item->setData(Qt::UserRole + 1, file.value("kind").toString());
        item->setData(Qt::UserRole + 2, file.value("added").toInt());
        item->setData(Qt::UserRole + 3, file.value("removed").toInt());
        item->setToolTip(item->text().toHtmlEscaped());
    }
    if (rows.isEmpty()) return;
    files_->show();
    diff_->show();
    files_->setCurrentRow(0);
}

void WorkspaceReviewDialog::selectFile(int index)
{
    if (index < 0) { diff_->clear(); return; }
    if (files_->item(index)->data(Qt::UserRole + 1).toString() == "unavailable") {
        diff_->setPlainText(tr("此文件未能比较。"));
        return;
    }
    if (!report_) { diff_->setPlainText(tr("此文件的差异正文已释放。")); return; }
    const auto& change = report_->changes.at(index);
    QStringList lines;
    int before = 0, after = 0;
    for (const auto& line : change.lines) {
        if ((line.before && line.before > before + 1) || (line.after && line.after > after + 1))
            lines.append(QStringLiteral("…"));
        if (line.before) before = line.before;
        if (line.after) after = line.after;
        lines.append(QString("%1\t%2\t%3 %4").arg(line.before ? QString::number(line.before) : QString{},
            line.after ? QString::number(line.after) : QString{}, !line.before ? "+" : !line.after ? "-" : " ", line.text));
    }
    if (change.previewTruncated) lines.append(tr("… 差异预览已截断"));
    if (lines.isEmpty()) lines.append(tr("没有可显示的差异行。"));
    diff_->setPlainText(lines.join('\n'));
}
} // namespace loom::chat
