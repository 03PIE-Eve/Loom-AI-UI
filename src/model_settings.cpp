#include "model_settings.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace loom::chat {
namespace {
// Service callbacks can be copied. Transfer the buffer once, and scrub it
// here if the service retires before dispatch.
struct PendingCredential {
    QByteArray bytes;
    ~PendingCredential() { bytes.fill('\0'); }
};
}

ModelSettings::ModelSettings(QWidget* owner, Models models, Scheduler scheduler, ports::ModelRoute route,
                             ModelCatalog catalog)
    : QDialog(owner), models_(std::move(models)), catalog_(std::move(catalog)),
      scheduler_(std::move(scheduler)), route_(std::move(route))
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
    choices_->setObjectName("LoomAiModelChoices");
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
    clear_->setObjectName("LoomAiClearCredential");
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
    connect(this, &QDialog::finished, this, [this] {
        cancel_.requestCancel();
        const QSignalBlocker quiet(credential_);
        credential_->clear();
    });
    connect(credential_, &QLineEdit::textChanged, this, &ModelSettings::invalidateCatalog);
    connect(clear_, &QCheckBox::toggled, this, [this](bool checked) {
        const QSignalBlocker quiet(credential_);
        credential_->clear();
        credential_->setEnabled(!checked);
        invalidateCatalog();
    });
    connect(model_, &QLineEdit::textChanged, this, [this] { image_->setChecked(false); });
    connect(endpoint_, &QLineEdit::textChanged, this, [this] {
        image_->setChecked(false);
        const QSignalBlocker quiet(clear_), noKey(credential_);
        clear_->setChecked(false);
        credential_->setEnabled(true);
        const bool same = endpoint_->text().trimmed() == route_.endpoint && route_.hasCredential;
        clear_->setVisible(same);
        credential_->clear();
        credential_->setPlaceholderText(same ? tr("已配置，留空保留原密钥") : tr("可选"));
        invalidateCatalog();
    });
    refreshAvailability();
    resize(qBound(300, owner->width() - 40, 485), sizeHint().height() + 10);
}

ModelSettings::~ModelSettings() { cancel_.requestCancel(); }

void ModelSettings::bindCatalog(ModelCatalog catalog)
{
    catalog_ = std::move(catalog);
    invalidateCatalog();
}

void ModelSettings::refreshAvailability()
{
    const auto endpoint = endpoint_->text().trimmed();
    bool supported = false;
    if (catalog_) {
        const auto read = catalog_->withService([&](ports::ModelCatalogPort& source) {
            supported = source.supports(endpoint);
        });
        supported = read.hasValue() && supported;
    } else {
        supported = !endpoint.isEmpty() && endpoint == route_.endpoint &&
                    credential_->text().isEmpty() && !clear_->isChecked();
    }
    discover_->setEnabled(!discovering_ && supported);
    apply_->setEnabled(!discovering_);
    if (!supported) hint_->setText(tr("当前设置无法刷新列表，可手动输入模型 ID。"));
}

void ModelSettings::setChoices(const QStringList& names)
{
    const auto entered = model_->text();
    const int cursor = model_->cursorPosition();
    const QSignalBlocker quiet(model_), list(choices_);
    choices_->clear();
    choices_->addItems(names);
    choices_->setCurrentIndex(choices_->findText(entered));
    model_->setText(entered);
    model_->setCursorPosition(cursor);
}

void ModelSettings::invalidateCatalog()
{
    cancel_.requestCancel();
    if (choices_->count()) setChoices({});
    hint_->setText(clear_->isChecked() ? tr("本次刷新不使用密钥。保存后才会移除原凭据。") :
                   credential_->text().isEmpty() ? tr("请核对接收请求的端点和模型。") :
                   tr("本次刷新使用输入的密钥，保存后才会更新配置。"));
    refreshAvailability();
}

pr::Task<void> ModelQuery::request(Models& models, ModelCatalog& catalog, const Scheduler& scheduler)
{
    // 列表在调度线程写入。服务租约必须覆盖异步请求和列表写入。
    const auto collect = [names = names, scheduler](pr::Task<QStringList> pending) {
        pr::Promise<void> settled;
        pending.thenOn(scheduler, [settled, names](const pr::Result<QStringList>& result) {
            if (!result.hasValue()) settled.reject(result.error());
            else { *names = result.value(); settled.resolve(); }
        });
        return settled.task();
    };
    const auto key = std::make_shared<PendingCredential>();
    const bool useSaved = !credential.has_value();
    if (credential) key->bytes = std::move(*credential);
    return catalog ?
        catalog->invoke([collect, endpoint = endpoint, cancel = cancel, key, useSaved, revision = revision]
                        (ports::ModelCatalogPort& source) {
            std::optional<QByteArray> input;
            if (!useSaved) input.emplace(std::move(key->bytes));
            return collect(source.discover(endpoint, revision, std::move(input), cancel));
        }) :
        models.invoke([collect, endpoint = endpoint, cancel = cancel](ports::ModelSettingsPort& source) {
            return collect(source.discover(endpoint, cancel));
        });
}

void ModelSettings::discover()
{
    refreshAvailability();
    if (!discover_->isEnabled()) return;
    cancel_ = pr::CancellationSource();
    const auto cancel = cancel_.token();
    discovering_ = true;
    refreshAvailability();
    hint_->setText(tr("正在获取模型列表…"));
    const auto endpoint = endpoint_->text().trimmed();
    auto names = std::make_shared<QStringList>();
    ModelQuery query{endpoint, route_.revision, credential_->text().toUtf8(), cancel, names};
    if (endpoint == route_.endpoint && route_.hasCredential && !clear_->isChecked() && query.credential->isEmpty())
        query.credential.reset();
    const auto request = query.request(models_, catalog_, scheduler_);
    request.thenOn(scheduler_, [view = QPointer<ModelSettings>(this), names, cancel](const pr::Result<void>& result) {
        if (!view) return;
        view->discovering_ = false;
        view->refreshAvailability();
        if (cancel.isCancellationRequested()) return;
        if (!result.hasValue()) { view->hint_->setText(QString::fromStdString(result.error().message)); return; }
        view->setChoices(*names);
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
    cancel_.requestCancel();
    auto selected = route_;
    selected.model = model_->text().trimmed();
    selected.endpoint = endpoint_->text().trimmed();
    selected.imageInputEnabled = image_->isChecked();
    const auto key = std::make_shared<PendingCredential>();
    key->bytes = credential_->text().toUtf8();
    const QSignalBlocker quiet(credential_);
    credential_->clear();
    setEnabled(false);
    models_.invoke([selected, key, clear = clear_->isChecked()](ports::ModelSettingsPort& models) {
        return models.save({selected, std::move(key->bytes), clear});
    }).thenOn(scheduler_, [view = QPointer<ModelSettings>(this)](const pr::Result<void>& result) {
        if (!view) return;
        if (result.hasValue()) view->accept();
        else {
            view->setEnabled(true);
            view->invalidateCatalog();
            view->hint_->setText(QString::fromStdString(result.error().message));
        }
    });
}
} // namespace loom::chat
