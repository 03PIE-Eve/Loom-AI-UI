#pragma once

#include <loom_ai/workspace_review_session.hpp>
#include <QDialog>
#include <QJsonObject>

class QLabel;
class QListWidget;
class QPlainTextEdit;

namespace loom::chat {
QString workspaceReviewSummary(const QString& metadata);

class WorkspaceReviewDialog final : public QDialog {
public:
    WorkspaceReviewDialog(QWidget* owner, const QString& metadata);
    void present(std::shared_ptr<const loom_ai::ports::WorkspaceReviewReport> report);
private:
    void selectFile(int index);
    QJsonObject info_;
    std::shared_ptr<const loom_ai::ports::WorkspaceReviewReport> report_;
    QLabel* status_;
    QListWidget* files_;
    QPlainTextEdit* diff_;
};
}
