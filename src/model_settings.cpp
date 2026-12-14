#include "model_settings.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace loom::chat {
ModelSettings::ModelSettings(QWidget* owner, Models models, Scheduler scheduler, ports::ModelRoute route)
    : QDialog(owner), models_(std::move(models)), scheduler_(std::move(scheduler)), route_(std::move(route))
{
    setObjectName("LoomAiModelSettings");
    setWindowTitle(tr("模型设置"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* body = new QVBoxLayout(this);
    body->setContentsMargins(18, 18, 18, 18);
    body->setSpacing(12);
    auto* form = new QFormLayout;
    form->setVerticalSpacing(10);
    endpoint_ = new QLineEdit(route_.endpoint, this);
    endpoint_->setCursorPosition(0);
    endpoint_->setObjectName("LoomAiEndpoint");
    endpoint_->setPlaceholderText("http://127.0.0.1:8000/v1/chat/completions");
    form->addRow(tr("本机端点"), endpoint_);
    choices_ = new QComboBox(this);
    choices_->setEditable(true);
    choices_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    choices_->setInsertPolicy(QComboBox::NoInsert);
    model_ = choices_->lineEdit();
    model_->setObjectName("LoomAiModelId");
    model_->setPlaceholderText(tr("输入模型 ID，或刷新列表"));
    model_->setText(route_.model);
    auto* picker = new QHBoxLayout;
    picker->addWidget(choices_, 1);
    discover_ = new QPushButton(tr("刷新列表"), this);
    discover_->setObjectName("LoomAiDiscover");
    discover_->setAutoDefault(false);
    picker->addWidget(discover_);
    form->addRow(tr("模型"), picker);
    credential_ = new QLineEdit(this);
    credential_->setObjectName("LoomAiCredential");
    credential_->setEchoMode(QLineEdit::Password);
    credential_->setPlaceholderText(route_.hasCredential ? tr("已配置，留空保留原密钥") : tr("可选"));
    form->addRow(tr("密钥"), credential_);
    clear_ = new QCheckBox(tr("移除当前端点凭据"), this);
    clear_->setVisible(route_.hasCredential);
    form->addRow(clear_);
    image_ = new QCheckBox(tr("模型支持图片输入"), this);
    image_->setObjectName("LoomAiEnableImageInput");
    image_->setChecked(route_.imageInputEnabled);
    form->addRow(image_);
    body->addLayout(form);
    hint_ = new QLabel(this);
    hint_->setObjectName("LoomAiModelHint");
    hint_->setTextFormat(Qt::PlainText);
    hint_->setWordWrap(true);
    hint_->setText(tr("模型列表来自所填端点。保存后对下一轮对话生效。"));
    body->addWidget(hint_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    apply_ = buttons->button(QDialogButtonBox::Save);
    apply_->setObjectName("LoomAiSaveModel");
    apply_->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    body->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, &ModelSettings::save);
    connect(discover_, &QPushButton::clicked, this, &ModelSettings::discover);
    connect(clear_, &QCheckBox::toggled, this, [this](bool checked) {
        credential_->clear();
        credential_->setEnabled(!checked);
    });
    connect(model_, &QLineEdit::textChanged, this, [this] { image_->setChecked(false); });
    connect(endpoint_, &QLineEdit::textChanged, this, [this] {
        image_->setChecked(false);
        stopDiscovery();
        const auto entered = model_->text();
        choices_->clear();
        model_->setText(entered);
        clear_->setChecked(false);
        const bool same = endpoint_->text().trimmed() == route_.endpoint && route_.hasCredential;
        clear_->setVisible(same);
        credential_->clear();
        credential_->setPlaceholderText(same ? tr("已配置，留空保留原密钥") : tr("可选"));
        hint_->setText(tr("请核对接收消息的端点和模型。"));
    });
    resize(qBound(300, owner->width() - 40, 485), sizeHint().height() + 10);
}

ModelSettings::~ModelSettings() { cancel_.requestCancel(); }

void ModelSettings::stopDiscovery()
{
    cancel_.requestCancel();
    discover_->setEnabled(true);
}

void ModelSettings::discover()
{
    stopDiscovery();
    cancel_ = pr::CancellationSource();
    const auto cancel = cancel_.token();
    discover_->setEnabled(false);
    hint_->setText(tr("正在获取模型列表…"));
    auto names = std::make_shared<QStringList>();
    // Keep the service lease until the typed operation and its owner-thread callback settle.
    const auto request = models_.invoke([names, scheduler = scheduler_, endpoint = endpoint_->text().trimmed(), cancel]
                                        (ports::ModelSettingsPort& models) {
        pr::Promise<void> settled;
        models.discover(endpoint, cancel).thenOn(scheduler, [settled, names](const pr::Result<QStringList>& result) {
            if (!result.hasValue()) settled.reject(result.error());
            else { *names = result.value(); settled.resolve(); }
        });
        return settled.task();
    });
    request.thenOn(scheduler_, [view = QPointer<ModelSettings>(this), names, cancel](const pr::Result<void>& result) {
        if (!view || cancel.isCancellationRequested()) return;
        view->discover_->setEnabled(true);
        if (!result.hasValue()) { view->hint_->setText(QString::fromStdString(result.error().message)); return; }
        const auto entered = view->model_->text();
        const bool imageEnabled = view->image_->isChecked();
        view->choices_->clear();
        view->choices_->addItems(*names);
        if (!entered.isEmpty()) view->model_->setText(entered);
        if (view->model_->text() == entered) view->image_->setChecked(imageEnabled);
        view->hint_->setText(names->isEmpty() ? tr("列表为空，可手动输入模型 ID。") :
                             tr("找到 %1 个模型，请选择后保存。").arg(names->size()));
    });
}

void ModelSettings::save()
{
    if (!apply_->isEnabled()) return;
    if (model_->text().trimmed().isEmpty() || endpoint_->text().trimmed().isEmpty()) {
        hint_->setText(tr("请填写端点和模型 ID。"));
        return;
    }
    stopDiscovery();
    auto selected = route_;
    selected.model = model_->text().trimmed();
    selected.endpoint = endpoint_->text().trimmed();
    selected.imageInputEnabled = image_->isChecked();
    ports::ModelSettingsChange change{selected, credential_->text().toUtf8(), clear_->isChecked()};
    credential_->clear();
    setEnabled(false);
    models_.invoke([change = std::move(change)](ports::ModelSettingsPort& models) mutable {
        return models.save(std::move(change));
    }).thenOn(scheduler_, [view = QPointer<ModelSettings>(this)](const pr::Result<void>& result) {
        if (!view) return;
        if (result.hasValue()) view->accept();
        else {
            view->setEnabled(true);
            view->hint_->setText(QString::fromStdString(result.error().message));
        }
    });
}
} // namespace loom::chat
