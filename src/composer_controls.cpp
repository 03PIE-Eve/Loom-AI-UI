/** @file composer_controls.cpp
 * @brief 在输入框上方展示模型、色散、审批说明和语音状态。
 */
#include "composer_controls.hpp"
#include "materials.hpp"
#include "model_settings.hpp"
#include "presentation.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSlider>
#include <QStylePainter>
#include <QTimer>
#include <QVBoxLayout>

namespace loom::chat {
namespace {
/** @brief 与原型一致的三档轨道。保留 QSlider 的键盘与无障碍接口。 */
class Strength final : public QSlider {
public:
    explicit Strength(QWidget* parent) : QSlider(Qt::Horizontal, parent)
    {
        setObjectName("LoomAiStrength");
        setAccessibleName(tr("背景色散强度"));
        setToolTip(tr("改变 Logo 流体的色散，不修改模型推理参数。"));
        setCursor(Qt::PointingHandCursor);
        setRange(0, 2);
        setPageStep(1);
        setFixedHeight(26);
    }
protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool dark = darkSurface(this);
        p.setPen(hasFocus() ? QColor("#49b9e8") : dark ? QColor("#41464d") : QColor("#cbd2de"));
        p.setBrush(dark ? QColor("#34393f") : QColor("#e1e6ed"));
        p.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), 13, 13);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#79838e"));
        const qreal step = (width() - 26) * .5;
        for (int i = 0; i < 3; ++i) p.drawEllipse(QPointF(13 + i * step, 13), 2.5, 2.5);
        p.setBrush(dark ? QColor("#f7faff") : QColor("#315982"));
        p.drawEllipse(QPointF(13 + value() * step, 13), 11.5, 11.5);
    }
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton) return event->ignore();
        setSliderDown(true);
        moveTo(event->x());
    }
    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (isSliderDown()) moveTo(event->x());
    }
    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && isSliderDown()) {
            moveTo(event->x());
            setSliderDown(false);
        }
    }
private:
    void moveTo(int x) { setValue(QStyle::sliderValueFromPosition(0, 2, x - 13, qMax(1, width() - 26))); }
};

/** @brief 模型名与档位分色，窄窗口只省略模型名。 */
class ModelPill final : public QPushButton {
public:
    explicit ModelPill(QWidget* parent) : QPushButton(parent) {}
    QString level;
protected:
    void paintEvent(QPaintEvent*) override
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        QStylePainter p(this);
        p.drawControl(QStyle::CE_PushButton, option);
        const auto metrics = fontMetrics();
        const auto gap = metrics.horizontalAdvance(level) + 5;
        const auto left = (width() - gap - metrics.horizontalAdvance(text())) / 2;
        p.setPen(palette().color(QPalette::ButtonText));
        p.drawText(rect().adjusted(left, 0, -gap, 0), Qt::AlignLeft | Qt::AlignVCenter, text());
        p.setOpacity(.70);
        p.drawText(rect().adjusted(0, 0, -left, 0), Qt::AlignRight | Qt::AlignVCenter, level);
    }
};

QPushButton* action(QWidget* parent, const char* id, const QString& text = {})
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(id);
    button->setProperty("inlineAction", true);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QFrame* popup(Workbench& view, GlassMap& glass, const char* id)
{
    auto* panel = new QFrame(&view);
    panel->setObjectName(id);
    panel->setProperty("composerPopup", true);
    panel->setFocusPolicy(Qt::StrongFocus);
    panel->hide();
    glass.watch(panel, GlassMap::Surface::Floating);
    return panel;
}

/** @brief 仅引用视图固定的控件及其提示文字，不读取编辑内容。 */
struct Label {
    QWidget* widget;
    QString text;
};

/** @brief 在窗口可见时分批填充 Qt 字宽缓存，不触发隐藏面板的布局。 */
void measureLabels(QFrame* panel, QVector<Label> labels)
{
    auto* timer = new QTimer(panel);
    timer->setObjectName("LoomAiMeasureLabels");
    QObject::connect(timer, &QTimer::timeout, timer, [timer, panel, labels, offset = 0]() mutable {
        if (panel->window()->isVisible() && !panel->layout()->isEnabled()) {
            QElapsedTimer budget;
            budget.start();
            const auto& label = labels.first();
            const auto metrics = label.widget->fontMetrics();
            while (offset < label.text.size()) {
                const int length = label.text.at(offset).isHighSurrogate() ? 2 : 1;
                metrics.horizontalAdvance(label.text.mid(offset, length));
                offset += length;
                // 单次系统字体查询不可中断。超过一毫秒就把剩余字符留给下一次。
                if (budget.elapsed() >= 1) break;
            }
            if (offset < label.text.size()) return;
            labels.removeFirst();
            offset = 0;
            if (!labels.isEmpty()) return;
        }
        timer->stop();
        timer->deleteLater();
    });
    timer->start(16);
}
}

ComposerControls::ComposerControls(Workbench& view, QPushButton* add, QVBoxLayout* stack)
    : QObject(&view), view_(view), add_(add)
{
    auto* card = view_.composer_;
    policy_ = action(card, "LoomAiPolicy", tr("请求批准"));
    policy_->setToolTip(tr("操作审批与 Agent 模式"));
    policy_->setFixedHeight(27);
    auto* model = new ModelPill(card);
    view_.model_ = model;
    model->setObjectName("LoomAiModel");
    model->setProperty("inlineAction", true);
    model->setCursor(Qt::PointingHandCursor);
    mic_ = iconButton(card, "LoomAiMic", tr("语音输入"), Glyph::Mic);
    view_.send_ = iconButton(card, "LoomAiSend", tr("发送 (Enter)"), Glyph::Send);
    view_.stop_ = iconButton(card, "LoomAiStop", tr("停止生成"), Glyph::Stop);
    connect(view_.send_, &QPushButton::clicked, &view_, &Workbench::send);
    connect(view_.stop_, &QPushButton::clicked, &view_, &Workbench::stop);
    auto* left = new QHBoxLayout;
    left->setSpacing(5);
    left->addWidget(add);
    left->addWidget(policy_);
    left->addStretch();
    auto* right = new QHBoxLayout;
    right->setSpacing(5);
    right->addStretch();
    for (auto* button : {view_.model_, mic_, view_.send_, view_.stop_}) right->addWidget(button);
    actions_ = new QBoxLayout(QBoxLayout::LeftToRight);
    actions_->setSpacing(3);
    actions_->addLayout(left);
    actions_->addLayout(right);
    stack->addLayout(actions_);
    buildModel();
    buildPolicy();
    voicePanel_ = popup(view_, *view_.glass_, "LoomAiVoicePanel");
    auto* layout = new QVBoxLayout(voicePanel_);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->addWidget(new QLabel(tr("语音输入尚未接入"), voicePanel_));
    // Qt 5 为输入框模糊取图时也会向隐藏子控件派发尺寸事件。浮层到首次定位时才排版。
    for (auto* panel : {policyPanel_, modelPanel_, voicePanel_}) panel->layout()->setEnabled(false);
    for (auto* button : {policy_, view_.model_, mic_}) button->setCheckable(true);
    connect(model, &QPushButton::clicked, this, [this] {
        if (active_ != modelPanel_) view_.refreshModel();
        toggle(modelPanel_, view_.model_);
    });
    connect(policy_, &QPushButton::clicked, this, [this] { toggle(policyPanel_, policy_); });
    connect(mic_, &QPushButton::clicked, this, [this] { toggle(voicePanel_, mic_); });
}

ComposerControls::~ComposerControls() { dismiss(); }

void ComposerControls::buildModel()
{
    modelPanel_ = popup(view_, *view_.glass_, "LoomAiModelPanel");
    modelPanel_->setAccessibleName(tr("模型与强度"));
    auto* layout = new QVBoxLayout(modelPanel_);
    layout->setContentsMargins(10, 8, 10, 10);
    layout->setSpacing(5);
    auto* header = new QHBoxLayout;
    auto* reset = iconButton(modelPanel_, "LoomAiStrengthReset", tr("恢复标准强度"), Glyph::Reset);
    auto* manage = iconButton(modelPanel_, "LoomAiModelManage", tr("管理模型"), Glyph::Settings);
    reset->setFixedSize(28, 24);
    manage->setFixedSize(28, 24);
    title_ = new QLabel(modelPanel_);
    title_->setObjectName("LoomAiStrengthTitle");
    title_->setAlignment(Qt::AlignCenter);
    header->addWidget(reset);
    header->addWidget(title_, 1);
    header->addWidget(manage);
    layout->addLayout(header);
    models_ = action(modelPanel_, "LoomAiModelsToggle");
    models_->setCheckable(true);
    models_->setFixedHeight(24);
    models_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    layout->addWidget(models_);
    choices_ = new QListWidget(modelPanel_);
    choices_->setObjectName("LoomAiQuickModels");
    choices_->setAccessibleName(tr("可用模型"));
    choices_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    choices_->setTextElideMode(Qt::ElideMiddle);
    choices_->hide();
    layout->addWidget(choices_);
    notice_ = new QLabel(modelPanel_);
    notice_->setWordWrap(true);
    notice_->setTextFormat(Qt::PlainText);
    notice_->hide();
    layout->addWidget(notice_);
    strength_ = new Strength(modelPanel_);
    layout->addWidget(strength_);
    connect(strength_, &QSlider::valueChanged, this, &ComposerControls::setStrength);
    strength_->setValue(1);
    connect(reset, &QPushButton::clicked, this, [this] { strength_->setValue(1); });
    connect(manage, &QPushButton::clicked, this, [this] { dismiss(); view_.openSettings(); });
    connect(models_, &QPushButton::clicked, this, &ComposerControls::listModels);
    const auto select = [this](QListWidgetItem* item) { chooseModel(item->text()); };
    connect(choices_, &QListWidget::itemClicked, this, select);
    connect(choices_, &QListWidget::itemActivated, this, select);
}

void ComposerControls::setStrength(int index)
{
    static constexpr const char* levels[] = {"light", "normal", "strong"};
    const auto label = index == 0 ? tr("轻度") : index == 1 ? tr("标准") : tr("强");
    title_->setText(label);
    strength_->setAccessibleDescription(label);
    static_cast<ModelPill*>(view_.model_)->level = label;
    view_.setProperty("PluginRuntimeStartPageStrength", QString::fromLatin1(levels[index]));
    if (view_.column_->width() > 0) arrange(view_.column_->width());
}

void ComposerControls::buildPolicy()
{
    policyPanel_ = popup(view_, *view_.glass_, "LoomAiPolicyPanel");
    auto* layout = new QVBoxLayout(policyPanel_);
    layout->setSpacing(3);
    layout->setContentsMargins(7, 7, 7, 7);
    auto* title = new QHBoxLayout;
    title->setContentsMargins(4, 0, 4, 0);
    auto* heading = new QLabel(tr("如何批准 Loom 的操作？"), policyPanel_);
    title->addWidget(heading, 1);
    auto* info = action(policyPanel_, "LoomAiPolicyInfo", tr("了解更多"));
    title->addWidget(info);
    layout->addLayout(title);
    auto* note = new QLabel(tr("审批由会话服务执行。切换 Agent 模式不会授予文件或网络访问权限。"), policyPanel_);
    note->setWordWrap(true);
    note->hide();
    layout->addWidget(note);
    connect(info, &QPushButton::clicked, this, [this, note] {
        note->setVisible(note->isHidden());
        position();
    });
    auto* ask = action(policyPanel_, "LoomAiAsk", tr("请求批准    ✓\n操作前由你确认"));
    auto* assisted = action(policyPanel_, "LoomAiAssisted", tr("帮我批准\n当前服务不支持自动审批"));
    auto* full = action(policyPanel_, "LoomAiFullAccess", tr("完全访问权限\n当前服务不允许跳过审批"));
    for (auto* choice : {ask, assisted, full}) {
        choice->setProperty("policyChoice", true);
        choice->setFixedHeight(45);
        layout->addWidget(choice);
    }
    ask->setCheckable(true);
    ask->setChecked(true);
    connect(ask, &QPushButton::clicked, this, [this, ask] { ask->setChecked(true); dismiss(); });
    assisted->setEnabled(false);
    full->setEnabled(false);
    auto* mode = action(policyPanel_, "LoomAiMode");
    view_.mode_ = mode;
    mode->setFixedHeight(28);
    mode->setCheckable(true);
    mode->hide();
    connect(mode, &QPushButton::clicked, this, [this] { dismiss(); view_.setAgent(!view_.agent_); });
    layout->addWidget(mode);
    measureLabels(policyPanel_, {{view_.editor_, view_.editor_->placeholderText()}, {heading, heading->text()},
                                 {info, info->text()}, {ask, ask->text()}, {assisted, assisted->text()},
                                 {full, full->text()}});
}

void ComposerControls::updateMode(const QString& label)
{
    policy_->setText(view_.agent_ ? tr("Agent · 请求批准") : tr("请求批准"));
    policy_->setAccessibleName(view_.agent_ ? tr("%1 · 请求批准").arg(label) : policy_->text());
    policy_->setToolTip(view_.agent_ ? tr("%1 · 操作审批与模式").arg(label.toHtmlEscaped()) : tr("操作审批与 Agent 模式"));
    view_.mode_->setText(view_.agent_ ? tr("%1 · 切换为直接问答").arg(label.left(14)).replace("&", "&&") :
                                      tr("切换为 Agent 模式"));
    if (active_ == policyPanel_) position();
}

void ComposerControls::arrange(int span)
{
    const bool compact = span <= 320;
    const int diameter = compact ? 27 : 32;
    for (auto* button : {add_, mic_, view_.send_, view_.stop_}) button->setFixedSize(diameter, diameter);
    const int left = diameter + 5 + policy_->sizeHint().width();
    const int reserve = 22 + diameter * 2 + 10;
    const bool wrap = compact || span < left + reserve + 103;
    actions_->setDirection(wrap ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    auto* model = static_cast<ModelPill*>(view_.model_);
    const auto metrics = model->fontMetrics();
    const auto name = view_.route_.model.isEmpty() ? tr("选择模型") : view_.route_.model;
    const int extra = (compact ? 19 : 27) + metrics.horizontalAdvance(model->level);
    const int available = qBound(1, span - reserve - (wrap ? 0 : left + 4) - extra, 238);
    model->setText(metrics.elidedText(name, Qt::ElideMiddle, available));
    model->setFixedSize(extra + metrics.horizontalAdvance(model->text()), diameter);
    model->setAccessibleName(tr("模型与强度 · %1 · %2").arg(name, model->level));
    model->setToolTip(model->accessibleName().toHtmlEscaped());
    models_->setText(models_->fontMetrics().elidedText(name, Qt::ElideMiddle, 173).replace("&", "&&") +
                     (models_->isChecked() ? QStringLiteral("  ⌄") : QStringLiteral("  ›")));
    models_->setToolTip(tr("从已保存的端点刷新模型列表 · %1").arg(name.toHtmlEscaped()));
    position();
}

void ComposerControls::position()
{
    if (!active_) return;
    const auto corner = view_.composer_->mapTo(&view_, QPoint());
    const int cardRight = corner.x() + view_.composer_->width();
    const int margin = 8;
    const int limit = qMax(1, view_.width() - 2 * margin);
    const int desired = active_ == modelPanel_ ? 232 : active_ == policyPanel_ ? 252 : 146;
    const int width = qMin(desired, limit);
    const int left = active_ == policyPanel_ ? corner.x() + 36 :
                     cardRight - width - (active_ == voicePanel_ ? 46 : 12);
    const int bottom = anchor_->mapTo(&view_, QPoint()).y() - 7;
    active_->layout()->activate();
    const int height = active_->hasHeightForWidth() ? active_->heightForWidth(width) : active_->sizeHint().height();
    active_->setGeometry(qBound(margin, left, margin + limit - width), qMax(margin, bottom - height), width, height);
}

void ComposerControls::toggle(QFrame* panel, QPushButton* anchor)
{
    const bool hide = active_ == panel;
    dismiss();
    if (hide) return;
    active_ = panel;
    anchor_ = anchor;
    anchor->setChecked(true);
    panel->layout()->setEnabled(true);
    position();
    panel->raise();
    panel->show();
    panel->setFocus(Qt::PopupFocusReason);
    qApp->installEventFilter(this);
    revealPanel(panel);
}

void ComposerControls::dismiss()
{
    if (!active_) return;
    qApp->removeEventFilter(this);
    auto* panel = active_;
    active_ = nullptr;
    panel->hide();
    anchor_->setChecked(false);
    anchor_ = nullptr;
    if (panel == modelPanel_) resetChoices();
}

bool ComposerControls::eventFilter(QObject* object, QEvent* event)
{
    if (!active_) return false;
    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::TouchBegin) {
        auto* target = qobject_cast<QWidget*>(object);
        if (target && target != anchor_ && target != active_ && !active_->isAncestorOf(target)) dismiss();
    } else if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        // 只处理投递给本窗口的按键，避免在切换窗口时吞掉其他对话框的 Esc。
        const auto* target = qobject_cast<QWidget*>(object);
        if (!target || target->window() != view_.window()) return false;
        auto* anchor = anchor_;
        dismiss();
        anchor->setFocus(Qt::ShortcutFocusReason);
        return true;
    } else if (event->type() == QEvent::WindowDeactivate && object == view_.window()) {
        dismiss();
    } else if (event->type() == QEvent::LayoutRequest && object == active_) {
        position();
    }
    return false;
}

void ComposerControls::resetChoices()
{
    cancel_.requestCancel();
    choices_->clear();
    choices_->hide();
    notice_->hide();
    models_->setChecked(false);
    arrange(view_.column_->width());
}

void ComposerControls::showNotice(const QString& text)
{
    choices_->hide();
    notice_->setText(notice_->fontMetrics().elidedText(text, Qt::ElideRight, 355));
    notice_->setToolTip(text.toHtmlEscaped());
    notice_->show();
    position();
}

void ComposerControls::listModels()
{
    if (!models_->isChecked()) return resetChoices();
    arrange(view_.column_->width());
    const auto current = view_.route_;
    if (current.endpoint.isEmpty() || !view_.routeCurrent(current))
        return showNotice(tr("先在设置中核对模型端点。"));
    if (view_.modelCatalog_) {
        bool supported = false;
        const auto check = view_.modelCatalog_->withService([&](ports::ModelCatalogPort& source) {
            supported = source.supports(current.endpoint);
        });
        if (!check.hasValue() || !supported) return showNotice(tr("此端点不支持列出模型，请在设置中填写。"));
    }
    showNotice(tr("正在获取模型列表…"));
    cancel_ = pr::CancellationSource();
    auto names = std::make_shared<QStringList>();
    const auto token = cancel_.token();
    ModelQuery query{current.endpoint, current.revision, std::nullopt, token, names};
    auto task = query.request(view_.models_, view_.modelCatalog_, view_.scheduler_);
    task.thenOn(view_.scheduler_, [self = QPointer<ComposerControls>(this), current, names, token]
                                    (const pr::Result<void>& result) {
        if (!self || token.isCancellationRequested()) return;
        if (!self->view_.routeCurrent(current)) return self->showNotice(tr("模型设置已变化，请重新打开面板。"));
        if (!result.hasValue()) return self->showNotice(QString::fromStdString(result.error().message));
        if (names->isEmpty()) return self->showNotice(tr("列表为空，可在设置中填写模型 ID。"));
        self->notice_->hide();
        self->choices_->addItems(*names);
        self->choices_->setCurrentRow(names->indexOf(current.model));
        self->choices_->setFixedHeight(qMin(112, self->choices_->sizeHintForRow(0) * qMin(names->size(), 4) + 4));
        self->choices_->show();
        self->position();
    });
}

void ComposerControls::chooseModel(const QString& name)
{
    if (saving_ || view_.submitting_ || name.trimmed().isEmpty() || active_ != modelPanel_) return;
    auto selected = view_.route_;
    if (name == selected.model) return dismiss();
    if (!view_.routeCurrent(selected)) return showNotice(tr("模型设置已变化，请重新打开面板。"));
    selected.model = name;
    // 新模型的图片能力须单独确认，不能沿用上一模型的声明。
    selected.imageInputEnabled = false;
    saving_ = true;
    modelPanel_->setEnabled(false);
    view_.models_.invoke([selected](ports::ModelSettingsPort& port) {
        return port.save({selected, {}, false});
    }).thenOn(view_.scheduler_, [self = QPointer<ComposerControls>(this)](const pr::Result<void>& result) {
        if (!self) return;
        self->saving_ = false;
        self->modelPanel_->setEnabled(true);
        if (self->active_ == self->modelPanel_) self->dismiss();
        if (!result.hasValue()) self->view_.showError(QString::fromStdString(result.error().message));
        self->view_.refreshModel(result.hasValue());
    });
}
}
