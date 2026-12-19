#pragma once

#include "workbench.hpp"
#include <QDialog>

class QCheckBox;
class QComboBox;
class QLineEdit;

namespace loom::chat {
/** @brief 同一个发现请求支持设置页的临时凭据和模型面板的已保存配置。 */
struct ModelQuery {
    QString endpoint;
    quint64 revision;
    std::optional<QByteArray> credential;
    pr::CancellationToken cancel;
    std::shared_ptr<QStringList> names;
    pr::Task<void> request(Models& models, ModelCatalog& catalog, const Scheduler& scheduler);
};

class ModelSettings final : public QDialog {
public:
    ModelSettings(QWidget* owner, Models models, Scheduler scheduler, ports::ModelRoute route,
                  ModelCatalog catalog);
    ~ModelSettings() override;
    void bindCatalog(ModelCatalog catalog);
private:
    void discover();
    void save();
    void invalidateCatalog();
    void refreshAvailability();
    void setChoices(const QStringList&);
    Models models_;
    ModelCatalog catalog_;
    bool discovering_ = false;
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
