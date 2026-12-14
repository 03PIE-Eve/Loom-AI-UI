#pragma once

#include "workbench.hpp"
#include <QDialog>

class QCheckBox;
class QComboBox;
class QLineEdit;

namespace loom::chat {
class ModelSettings final : public QDialog {
public:
    ModelSettings(QWidget* owner, Models models, Scheduler scheduler, ports::ModelRoute route);
    ~ModelSettings() override;
private:
    void discover();
    void save();
    void stopDiscovery();
    Models models_;
    Scheduler scheduler_;
    ports::ModelRoute route_;
    pr::CancellationSource cancel_;
    QLineEdit *endpoint_, *model_, *credential_;
    QComboBox* choices_;
    QCheckBox *clear_, *image_;
    QLabel* hint_;
    QPushButton *discover_, *apply_;
};
} // namespace loom::chat
