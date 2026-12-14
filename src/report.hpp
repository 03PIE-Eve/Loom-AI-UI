#pragma once
#include <QDialog>
#include <QPointer>

class QLabel;
class QFileDialog;

namespace loom::chat {
class Report final : public QDialog {
public:
    Report(QWidget* owner, const QString& text, const QStringList& references);
private:
    void exportTo(bool pdf);
    QPointer<QFileDialog> picker_;
    QLabel* status_ = nullptr;
    QString markdown_;
};
} // namespace loom::chat
