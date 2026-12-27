/** @file presentation.cpp
 * @brief 会话视图的图标、主题样式和动效偏好。
 */
#include "presentation.hpp"
#include <QApplication>
#include <QGraphicsBlurEffect>
#include <QGraphicsOpacityEffect>
#include <QDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QVBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QStyle>
#include <QTextDocument>

namespace loom::chat {
namespace {
/** @brief 在可选纯文本自身的文档上允许连续字符折行，选择和复制仍使用原文。 */
class WrappingLabel final : public QLabel {
public:
    /** @brief 鼠标和键盘共用 QLabel 的原生选择与辅助功能。 */
    WrappingLabel(QWidget* owner, const char* name) : QLabel(owner)
    {
        setObjectName(name);
        setTextFormat(Qt::PlainText);
        setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setWordWrap(true);
    }

    /** @brief Qt 5.15 在首次排版或改变宽度后会恢复按词换行，先完成排版再测量。 */
    int heightForWidth(int width) const override
    {
        const int height = QLabel::heightForWidth(width);
        auto* doc = findChild<QTextDocument*>();
        if (!doc) return height;
        auto option = doc->defaultTextOption();
        if (option.wrapMode() == QTextOption::WrapAtWordBoundaryOrAnywhere) return height;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        doc->setDefaultTextOption(option);
        return QLabel::heightForWidth(width);
    }

    /** @brief 最终分配的宽度可能与布局试算不同，保持绘制与测量一致。 */
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        heightForWidth(width());
    }
};

class IconButton final : public QPushButton {
public:
    using QPushButton::QPushButton;
    Glyph glyph = Glyph::New;
protected:
    void paintEvent(QPaintEvent* event) override
    {
        QPushButton::paintEvent(event);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.translate(width() * 0.5, height() * 0.5);
        const auto color = palette().color(QPalette::ButtonText);
        p.setPen(QPen(color, 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        if (!isEnabled()) p.setOpacity(0.38);
        switch (glyph) {
        case Glyph::Expand:
        case Glyph::Collapse:
        case Glyph::Send:
            if (glyph == Glyph::Collapse) p.rotate(180);
            if (glyph == Glyph::Send) p.rotate(-90);
            p.drawLine(-6, 0, 6, 0);
            p.drawLine(1, -5, 6, 0);
            p.drawLine(1, 5, 6, 0);
            break;
        case Glyph::Stop:
            p.setBrush(color);
            p.drawRoundedRect(QRectF(-4, -4, 8, 8), 1.2, 1.2);
            break;
        case Glyph::New:
            p.drawRoundedRect(QRectF(-7, -7, 14, 14), 3, 3);
            p.drawLine(-3, 0, 3, 0);
            p.drawLine(0, -3, 0, 3);
            break;
        case Glyph::Add:
            p.drawLine(-6, 0, 6, 0);
            p.drawLine(0, -6, 0, 6);
            break;
        case Glyph::Search:
            p.drawEllipse(QRectF(-6.5, -6.5, 10, 10));
            p.drawLine(2, 2, 6, 6);
            break;
        case Glyph::Settings:
            p.drawEllipse(QPointF(), 5.5, 5.5);
            p.drawEllipse(QPointF(), 2.0, 2.0);
            for (int i = 0; i < 8; ++i) {
                p.drawLine(6, 0, 7, 0);
                p.rotate(45);
            }
            break;
        case Glyph::More:
            p.setBrush(color);
            for (int i : {-5, 0, 5}) p.drawEllipse(QPointF(i, 0), 0.8, 0.8);
            break;
        case Glyph::Copy:
            p.drawRoundedRect(QRectF(-2, -2, 9, 9), 2, 2);
            p.drawPolyline(QPolygonF({QPointF(-5, 3), QPointF(-7, 3), QPointF(-7, -7),
                                       QPointF(3, -7), QPointF(3, -5)}));
            break;
        case Glyph::Folder: {
            QPainterPath path(QPointF(-7, -5));
            path.lineTo(-2, -5);
            path.lineTo(0, -3);
            path.lineTo(7, -3);
            path.lineTo(7, 6);
            path.lineTo(-7, 6);
            path.closeSubpath();
            p.drawPath(path);
            p.drawLine(-6, 0, 6, 0);
            break;
        }
        case Glyph::Report: {
            QPainterPath sheet(QPointF(-5, -7));
            sheet.lineTo(1, -7);
            sheet.lineTo(5, -3);
            sheet.lineTo(5, 7);
            sheet.lineTo(-5, 7);
            sheet.closeSubpath();
            p.drawPath(sheet);
            p.drawLine(1, -7, 1, -3);
            p.drawLine(1, -3, 5, -3);
            p.drawLine(-2, 2, -1, 3);
            p.drawLine(-1, 3, 2, 0);
            break;
        }
        case Glyph::Mic:
            p.drawRoundedRect(QRectF(-2.3, -7, 4.6, 9), 2.3, 2.3);
            p.drawArc(QRectF(-5, -5, 10, 10), 180 * 16, 180 * 16);
            p.drawLine(0, 5, 0, 7);
            break;
        case Glyph::Reset:
            p.drawArc(QRectF(-6, -6, 12, 12), 210 * 16, 300 * 16);
            p.drawLine(-6, -7, -6, -2);
            p.drawLine(-6, -2, -2, -2);
            break;
        case Glyph::Close:
            p.drawLine(-4, -4, 4, 4);
            p.drawLine(-4, 4, 4, -4);
            break;
        case Glyph::Export:
            p.drawLine(0, -7, 0, 2);
            p.drawLine(-4, -2, 0, 2);
            p.drawLine(4, -2, 0, 2);
            p.drawPolyline(QPolygonF({QPointF(-6, 2), QPointF(-6, 6), QPointF(6, 6), QPointF(6, 2)}));
            break;
        case Glyph::Branch: {
            p.drawEllipse(QPointF(-4, -5), 1.8, 1.8);
            p.drawEllipse(QPointF(-4, 5), 1.8, 1.8);
            p.drawEllipse(QPointF(5, -5), 1.8, 1.8);
            p.drawLine(-4, -3, -4, 3);
            QPainterPath path(QPointF(-4, 2));
            path.cubicTo(-4, -1, 5, 2, 5, -3);
            p.drawPath(path);
            break;
        }
        }
        const int count = property("count").toInt();
        if (count > 0) {
            p.resetTransform();
            auto label = font();
            label.setPixelSize(9);
            p.setFont(label);
            const auto text = count > 99 ? QStringLiteral("99+") : QString::number(count);
            const auto span = qMax(13, p.fontMetrics().horizontalAdvance(text) + 4);
            const QRectF box(width() - span - 1, 1, span, 13);
            p.setBrush(darkSurface(this) ? QColor("#282829") : QColor("#f2f4f8"));
            p.setPen(darkSurface(this) ? QColor("#3e3e41") : QColor("#cbd2de"));
            p.drawRoundedRect(box, 6.5, 6.5);
            p.setPen(color);
            p.drawText(box, Qt::AlignCenter, text);
        }
    }
};

class Entrance final : public QGraphicsBlurEffect {
public:
    using QGraphicsBlurEffect::QGraphicsBlurEffect;
protected:
    void draw(QPainter* p) override
    {
        p->save();
        p->setOpacity(1.0 - 0.064 * blurRadius());
        QGraphicsBlurEffect::draw(p);
        p->restore();
    }
};
} // namespace

void setGlyph(QPushButton* button, Glyph glyph, const QString& label)
{
    static_cast<IconButton*>(button)->glyph = glyph;
    button->setToolTip(label);
    button->setAccessibleName(label);
    button->update();
}

QLabel* wrappingLabel(QWidget* owner, const char* name)
{
    return new WrappingLabel(owner, name);
}

QPushButton* iconButton(QWidget* parent, const char* id, const QString& label, Glyph glyph)
{
    auto* button = new IconButton(parent);
    button->setObjectName(QString::fromLatin1(id));
    button->setProperty("inlineAction", true);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedSize(30, 30);
    button->setAutoDefault(false);
    setGlyph(button, glyph, label);
    return button;
}

bool darkSurface(const QWidget* widget)
{
    for (auto* parent = widget; parent; parent = parent->parentWidget()) {
        const auto theme = parent->property("loomAiDark");
        if (theme.isValid()) return theme.toBool();
    }
    return widget->palette().color(QPalette::Window).lightness() < 128;
}

bool reduceMotion(const QWidget* widget)
{
    if (widget->window()->property("PluginRuntimeReducedMotion").toBool()) return true;
    return !QApplication::isEffectEnabled(Qt::UI_General)
        || !widget->style()->styleHint(QStyle::SH_Widget_Animate, nullptr, widget);
}

void revealComposer(QWidget* widget)
{
    widget->setGraphicsEffect(nullptr);
    if (reduceMotion(widget) || widget->window()->property("PluginRuntimeReducedTransparency").toBool()) return;
    auto* effect = new Entrance(widget);
    effect->setBlurHints(QGraphicsBlurEffect::PerformanceHint);
    widget->setGraphicsEffect(effect);
    auto* anim = new QPropertyAnimation(effect, "blurRadius", effect);
    anim->setStartValue(10.0);
    anim->setEndValue(0.0);
    anim->setDuration(1000);
    QEasingCurve ease(QEasingCurve::BezierSpline);
    ease.addCubicBezierSegment({.32, .35}, {.38, 1.}, {1., 1.});
    anim->setEasingCurve(ease);
    QObject::connect(anim, &QPropertyAnimation::finished, effect, [effect] { effect->deleteLater(); });
    anim->start();
}

void revealPanel(QWidget* panel)
{
    panel->setGraphicsEffect(nullptr);
    if (reduceMotion(panel) || panel->window()->property("PluginRuntimeReducedTransparency").toBool()) return;
    auto* effect = new QGraphicsOpacityEffect(panel);
    panel->setGraphicsEffect(effect);
    auto* fade = new QPropertyAnimation(effect, "opacity", effect);
    fade->setStartValue(.35);
    fade->setEndValue(1.);
    fade->setDuration(150);
    fade->setEasingCurve(QEasingCurve::OutCubic);
    QObject::connect(fade, &QPropertyAnimation::finished, effect, &QObject::deleteLater);
    fade->start();
}

QDialog* confirmation(QWidget* owner, const QString& title, const QString& body, const QString& action,
                      const QPixmap& thumbnail, bool offerCurrentOnly, const QString& previewText)
{
    auto* dialog = new QDialog(owner);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title);
    dialog->setProperty("confirmation", true);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(18, 18, 18, 18);
    layout->setSpacing(15);
    if (!thumbnail.isNull()) {
        auto* preview = new QLabel(dialog);
        preview->setAlignment(Qt::AlignCenter);
        preview->setPixmap(thumbnail);
        layout->addWidget(preview);
    }
    auto* message = new QLabel(dialog);
    message->setObjectName("LoomAiConfirmMessage");
    message->setTextFormat(Qt::PlainText);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    message->setWordWrap(true);
    message->setText(body);
    layout->addWidget(message);
    if (!previewText.isEmpty()) {
        auto* selected = new QPlainTextEdit(previewText, dialog);
        selected->setObjectName("LoomAiConfirmExcerpt");
        selected->setAccessibleName(QDialog::tr("即将发送的节录"));
        selected->setReadOnly(true);
        selected->setMaximumHeight(105);
        layout->addWidget(selected);
    }
    auto* row = new QHBoxLayout;
    row->addStretch();
    auto* dismiss = new QPushButton(QDialog::tr("取消"), dialog);
    dismiss->setObjectName("LoomAiReject");
    dismiss->setDefault(true);
    dismiss->setFocus();
    auto* allow = new QPushButton(action, dialog);
    allow->setObjectName("LoomAiApprove");
    allow->setAutoDefault(false);
    row->addWidget(dismiss);
    if (offerCurrentOnly) {
        auto* only = new QPushButton(QDialog::tr("仅发送本轮"), dialog);
        only->setObjectName("LoomAiCurrentOnly");
        only->setAutoDefault(false);
        row->addWidget(only);
        QObject::connect(only, &QPushButton::clicked, dialog, [dialog] { dialog->done(CurrentOnly); });
    }
    row->addWidget(allow);
    layout->addLayout(row);
    QObject::connect(dismiss, &QPushButton::clicked, dialog, &QDialog::reject);
    QObject::connect(allow, &QPushButton::clicked, dialog, &QDialog::accept);
    dialog->resize(qMin(460, qMax(300, owner->width() - 40)), dialog->sizeHint().height());
    return dialog;
}

QString sheet(bool dark, bool solid)
{
    const auto surface = dark ? "#292929" : "#ffffff";
    // 所有样式限定在会话控件，保留系统对话框的窗口边框。
    const auto base = QStringLiteral(R"(
        QFrame#LoomAiPlanReview, QFrame#LoomAiUserQuestion {
            background-color:%1; border:1px solid %2; border-radius:13px;
        }
        QFrame#LoomAiMessage { border:none; background:transparent; }
        QLabel#LoomAiTurnMetadata, QLabel#LoomAiCaption {
            color:%6; font-size:11px;
        }
        QFrame#LoomAiTurnActivity QPushButton {
            background:transparent; border:1px solid transparent; border-radius:7px; padding:0px;
        }
        QFrame#LoomAiTurnActivity QPushButton[checkable="true"]:hover { background:%4; }
        QFrame#LoomAiTurnActivity QPushButton[checkable="true"]:focus { border-color:%5; }
        QFrame#LoomAiTurnActivity QLabel { background:transparent; border:none; color:%6; font-size:12px; }
        QFrame#LoomAiTurnActivity QLabel#LoomAiTurnStatus { color:%3; font-size:13px; font-weight:600; }
        QFrame#LoomAiTurnActivity QLabel#LoomAiStepTitle { color:%3; }
        QLabel#LoomAiTurnError { color:%7; font-size:13px; padding:4px; }
        QPushButton[inlineAction="true"] {
            background:transparent; color:%3; border:1px solid transparent; border-radius:7px; padding:0px;
        }
        QPushButton[inlineAction="true"]:hover, QPushButton[inlineAction="true"]:checked { background:%4; }
        QPushButton[inlineAction="true"]:pressed { background:%2; }
        QPushButton[inlineAction="true"]:focus { border:1px solid %5; }
        QPushButton#LoomAiSend, QPushButton#LoomAiStop { background:%2; border-radius:13px; }
        QPushButton#LoomAiSend:disabled { background:%4; }
        QPushButton#LoomAiModel { padding:0; border-radius:13px; border-color:%2; font-size:12px; }
        QPushButton#LoomAiRemoveAttachment { padding:1px 7px; border-radius:13px; border-color:%2; }
        QPushButton#LoomAiPolicy { color:%6; border-radius:13px; font-size:12px; padding:0 8px; }
        QPushButton#LoomAiPolicy:checked, QPushButton#LoomAiPolicy:hover { color:%3; border-color:%2; }
        QPushButton#LoomAiMore, QPushButton#LoomAiMic { border-radius:13px; }
        QPushButton#LoomAiMore:hover, QPushButton#LoomAiMic:hover { background:%2; }
        QPushButton#LoomAiSessionsToggle, QPushButton#LoomAiFiles, QPushButton#LoomAiDeliverables,
        QPushButton#LoomAiDirectory { color:%6; border-radius:8px; }
        QPushButton#LoomAiSessionsToggle:checked, QPushButton#LoomAiFiles:checked,
        QPushButton#LoomAiDeliverables:checked { color:%3; background:%4; }
        QFrame[composerPopup="true"] QLabel { color:%3; font-size:12px; }
        QFrame[composerPopup="true"] QPushButton { font-size:12px; }
        QFrame[composerPopup="true"] QPushButton[policyChoice="true"] { text-align:left; padding-left:10px; }
        QFrame[composerPopup="true"] QPushButton:disabled { color:%6; }
        QLabel#LoomAiStrengthTitle { color:%3; font-size:15px; font-weight:600; }
        QPushButton#LoomAiModelsToggle { color:%6; font-size:13px; }
        QPushButton#LoomAiPolicyInfo { text-decoration:underline; color:%6; }
        QListWidget#LoomAiQuickModels { background:transparent; border:0; color:%3; font-size:13px; }
        QListWidget#LoomAiQuickModels::item { padding:5px 8px; border-radius:5px; }
        QListWidget#LoomAiQuickModels::item:hover, QListWidget#LoomAiQuickModels::item:selected {
            background:%4; color:%3;
        }
        QMenu { background:%8; color:%3; border:1px solid %2; border-radius:8px; padding:4px; font-size:12px; }
        QMenu::item { padding:7px 21px 7px 16px; border-radius:5px; }
        QMenu::item:selected { background:%4; }
        QMenu::item:disabled { color:%6; }
        QMenu::separator { background:%2; height:1px; margin:3px 8px; }
        QPushButton#LoomAiMode { padding:1px 4px; }
        QPushButton#LoomAiMode:checked { color:%5; }
        QFrame#LoomAiToolApproval QLabel, QFrame#LoomAiUserQuestion QLabel,
        QFrame#LoomAiUserQuestion QCheckBox, QFrame#LoomAiUserQuestion QRadioButton { color:%3; }
        QFrame#LoomAiToolApproval QPushButton, QFrame#LoomAiPlanReview QPushButton, QFrame#LoomAiUserQuestion QPushButton {
            padding:4px 6px; border:1px solid %2; border-radius:6px; color:%3;
        }
        QPushButton#LoomAiAllowTool:enabled, QPushButton#LoomAiSubmitQuestion:enabled,
        QPushButton#LoomAiApprovePlanReview:enabled { background:%5; color:white; }
        QFrame#LoomAiPlanReview QPushButton:disabled { color:%6; }
        QPushButton#LoomAiModel:checked, QPushButton#LoomAiModel:hover, QPushButton#LoomAiSend:hover, QPushButton#LoomAiStop:hover { border-color:%5; }
        QPlainTextEdit#LoomAiComposer, QLineEdit#LoomAiSessionQuery, QListWidget#LoomAiSessions,
        QTextBrowser#LoomAiPrompt, QTextBrowser#LoomAiReply, QPlainTextEdit#LoomAiPlanReviewSteps {
            border:none; background:transparent; color:%3; selection-background-color:%5;
        }
        QPlainTextEdit#LoomAiComposer { font-size:14px; }
        QTextBrowser#LoomAiPrompt, QTextBrowser#LoomAiReply { font-size:14px; }
        QLineEdit#LoomAiSessionQuery, QListWidget#LoomAiSessions { font-size:13px; }
        QLineEdit#LoomAiSessionQuery { padding:5px; border:1px solid %2; border-radius:6px; }
        QListWidget#LoomAiComposerMenu { border:1px solid %2; background:%8; color:%3; border-radius:6px; }
        QListWidget#LoomAiComposerMenu::item { padding:4px; }
        QListWidget#LoomAiComposerMenu::item:selected, QListWidget#LoomAiComposerMenu::item:hover { background:%2; color:%3; }
        QListWidget#LoomAiSessions::item { padding:6px 4px; border-radius:6px; }
        QListWidget#LoomAiSessions::item:selected { background:%2; color:%3; }
        QListWidget#LoomAiSessions::item:hover { background:%4; }
        QListWidget#LoomAiSessions::item:disabled { color:%6; }
        QWidget[workspaceSidePanel="true"] { border:1px solid %2; border-radius:13px; background:%8; }
        QWidget[workspaceSidePanel="true"] QLabel, QWidget[workspaceSidePanel="true"] QCheckBox {
            color:%3; font-size:12px;
        }
        QWidget[workspaceSidePanel="true"] QLabel#LoomAiDeliverablesTitle { font-size:17px; font-weight:600; }
        QWidget[workspaceSidePanel="true"] QPushButton {
            border:1px solid %2; border-radius:7px; background:%4; color:%3; padding:5px 7px; font-size:12px;
        }
        QWidget[workspaceSidePanel="true"] QPushButton:hover { border-color:%5; }
        QWidget[workspaceSidePanel="true"] QPushButton:disabled { color:%6; background:transparent; }
        QWidget[workspaceSidePanel="true"] QPushButton#LoomAiDeliverablesClose { border:0; background:transparent; }
        QWidget[workspaceSidePanel="true"] QLineEdit, QWidget[workspaceSidePanel="true"] QTreeWidget,
        QWidget[workspaceSidePanel="true"] QTextBrowser, QWidget[workspaceSidePanel="true"] QPlainTextEdit,
        QWidget[workspaceSidePanel="true"] QListWidget, QWidget[workspaceSidePanel="true"] QComboBox {
            background:transparent; color:%3; font-size:12px; border:1px solid %2; border-radius:7px; padding:6px;
        }
        QWidget[workspaceSidePanel="true"] QComboBox { background:%4; padding:5px 9px; }
        QWidget[workspaceSidePanel="true"] QComboBox:hover,
        QWidget[workspaceSidePanel="true"] QComboBox:focus { border-color:%5; }
        QWidget[workspaceSidePanel="true"] QComboBox QAbstractItemView {
            background:%8; color:%3; border:1px solid %2; selection-color:%3; selection-background-color:%4;
        }
        QWidget[workspaceSidePanel="true"] QHeaderView,
        QWidget[workspaceSidePanel="true"] QHeaderView::section {
            color:%6; font-size:12px; background:transparent; border:none; padding:2px;
        }
        QWidget[workspaceSidePanel="true"] QTreeWidget::item { min-height:22px; border-radius:5px; }
        QWidget[workspaceSidePanel="true"] QTreeWidget::item:hover { background:%4; }
        QWidget[workspaceSidePanel="true"] QTreeWidget::item:selected { background:%2; color:%3; }
        QWidget[workspaceSidePanel="true"] QSplitter::handle { background:transparent; }
        QListWidget#LoomAiDeliverableList::item { padding:7px; border-radius:6px; }
        QListWidget#LoomAiDeliverableList::item:selected { background:%2; color:%3; }
        QListWidget#LoomAiDeliverableList::item:hover { background:%4; }
        QDialog#LoomAiHistorySearchDialog QLineEdit, QListWidget#LoomAiHistoryHits {
            padding:5px; background:%4; color:%3; border:1px solid %2; border-radius:6px;
        }
        QCheckBox#LoomAiIndexedHistorySearch { color:%3; }
        QListWidget#LoomAiHistoryHits::item { padding:6px; border-radius:5px; }
        QListWidget#LoomAiHistoryHits::item:selected { background:%5; color:white; }
        QScrollArea#LoomAiTranscript, QWidget#LoomAiLog { border:0; background:transparent; }
        QWidget#LoomAiStartConversation QScrollBar:vertical { background:transparent; width:7px; margin:0; }
        QWidget#LoomAiStartConversation QScrollBar::handle:vertical { background:%6; border-radius:3px; min-height:24px; }
        QWidget#LoomAiStartConversation QScrollBar::handle:vertical:hover { background:%3; }
        QWidget#LoomAiStartConversation QScrollBar::add-page:vertical, QWidget#LoomAiStartConversation QScrollBar::sub-page:vertical,
        QWidget#LoomAiStartConversation QScrollBar::add-line:vertical, QWidget#LoomAiStartConversation QScrollBar::sub-line:vertical {
            height:0; background:transparent;
        }
        QLabel#LoomAiCaption { color:%6; }
        QLabel#LoomAiError { color:%7; background:%1; border-radius:6px; padding:5px; }
        QDialog#LoomAiModelSettings, QDialog#LoomAiSummary, QDialog[confirmation="true"] { background: %8; }
        QDialog#LoomAiModelSettings QLabel, QDialog#LoomAiModelSettings QCheckBox,
        QDialog#LoomAiSummary QLabel, QDialog[confirmation="true"] QLabel { color:%3; }
        QDialog#LoomAiModelSettings QComboBox, QDialog#LoomAiModelSettings > QLineEdit,
        QDialog#LoomAiSummary QComboBox, QDialog#LoomAiSummary QPlainTextEdit, QDialog#LoomAiSummary QPushButton,
        QDialog#LoomAiModelSettings QPushButton, QDialog[confirmation="true"] QPushButton {
            padding:5px 8px; border:1px solid %2; background:%4; color:%3; border-radius:6px;
        }
        QDialog#LoomAiModelSettings QLineEdit#LoomAiModelId { color:%3; background:transparent; }
        QDialog#LoomAiModelSettings QPushButton:hover, QDialog#LoomAiModelSettings QPushButton:focus,
        QDialog#LoomAiModelSettings > QLineEdit:focus, QDialog#LoomAiModelSettings QComboBox:focus {
            border-color:%5;
        }
        QDialog#LoomAiModelSettings QPushButton#LoomAiSaveModel, QDialog#LoomAiSummary QPushButton#LoomAiApplySummary:enabled,
        QDialog[confirmation="true"] QPushButton#LoomAiApprove { background:%5; color:white; }
        QDialog#LoomAiSummary QPushButton:disabled, QDialog#LoomAiSummary QComboBox:disabled { color:%6; background:transparent; }
    )").arg(solid ? surface : dark ? "rgba(28,30,33,222)" : "rgba(253,253,254,234)",
             dark ? "rgba(255,255,255,46)" : "rgba(20,35,47,44)",
             dark ? "#e9e9eb" : "#242930",
             dark ? "rgba(255,255,255,23)" : "rgba(20,35,47,17)",
             dark ? "#319bca" : "#1277b3",
             dark ? "#acadb1" : "#596370",
             dark ? "#ffb3a3" : "#a52816", dark ? "#24262a" : "#fafbfc");
    return base + QStringLiteral(R"(
        QFrame#LoomAiComposerCard, QFrame#LoomAiSidebar {
            background:%1; border:1px solid %2; border-radius:12px;
        }
        QFrame#LoomAiSidebar { border:0; border-top-left-radius:0; border-bottom-left-radius:0; }
        QFrame#LoomAiPromptBubble, QFrame#LoomAiReplyBubble {
            background:%3; border:1px solid %4; border-radius:8px;
        }
        QFrame#LoomAiTurnActivity { background:%3; border:1px solid %4; border-radius:8px; }
        QFrame[composerPopup="true"] { background:%5; border:1px solid %6; border-radius:14px; }
        QFrame#LoomAiVoicePanel { border-radius:9px; }
        QPushButton#LoomAiPolicy { background:%7; }
        QFrame#LoomAiToolApproval { background:%8; border:1px solid #cf9a57; border-radius:9px; }
        QPushButton#LoomAiFullAccess:disabled { color:%9; }
    )").arg(solid ? surface : dark ? "rgba(14,14,14,59)" : "rgba(255,255,255,133)",
             dark ? "rgba(255,255,255,46)" : "rgba(0,0,0,38)",
             solid ? surface : dark ? "rgba(18,18,18,110)" : "rgba(255,255,255,163)",
             dark ? "rgba(255,255,255,38)" : "rgba(0,0,0,33)",
             solid ? surface : dark ? "rgba(33,37,43,245)" : "rgba(247,248,251,245)",
             dark ? "#41464d" : "#cbd2de",
             dark ? "rgba(40,40,41,184)" : "rgba(237,240,244,184)",
             solid ? (dark ? "#2e2820" : "#fff8eb") : dark ? "rgba(46,40,32,218)" : "rgba(255,248,235,224)",
             dark ? "#e8ba91" : "#96572c");
}
} // namespace loom::chat
