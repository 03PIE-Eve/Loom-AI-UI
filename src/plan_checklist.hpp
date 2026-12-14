#pragma once

#include <loom_ai/session.hpp>
#include <QWidget>

class QLabel;
#include <functional>

namespace loom::chat {

/** An inline view of the user's saved annotations. The controller confirms each edit through setTranscript. */
class PlanChecklist final : public QWidget {
public:
    PlanChecklist(const QVector<loom_ai::ports::SessionEvent>& steps, const std::function<void(const QString&, bool)>& change, QWidget* parent);
    const QString& plainText() const { return plain_; }
    int highlight(int start, int length);
    void clearHighlight();

private:
    struct Line { int offset; QLabel* label; };
    QVector<Line> lines_;
    QString plain_;
    QLabel* marked_ = nullptr;
};
} // namespace loom::ai::ui
