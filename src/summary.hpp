#pragma once

#include "workbench.hpp"
#include <QDialog>

class QComboBox;

namespace loom::chat {
class SummaryDialog final : public QDialog {
public:
    SummaryDialog(QWidget* parent, Summaries summaries, Scheduler scheduler, ports::ModelRoute route,
                  const QVector<ports::SessionTurn>& turns, const ports::SummarySnapshot& snapshot);
    ~SummaryDialog() override;
    void render(const ports::SummarySnapshot& snapshot);

private:
    enum class Action { Preview, Apply, Restore };
    void submit(Action action);
    void discard();
    void updateControls();

    Summaries summaries_;
    Scheduler scheduler_;
    ports::ModelRoute route_;
    ports::SummarySnapshot state_;
    bool pending_ = false;
    bool requested_ = false;
    QComboBox* range_;
    QLabel *status_, *activeLabel_;
    QPlainTextEdit *active_, *preview_;
    QPushButton *generate_, *apply_, *restore_;
};
} // namespace loom::chat
