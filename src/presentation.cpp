#include "presentation.hpp"
#include <QApplication>
#include <QGraphicsBlurEffect>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QStyle>

namespace loom::chat {
namespace {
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

bool reduceMotion(const QWidget* widget)
{
    if (widget->window()->property("PluginRuntimeReducedMotion").toBool()) return true;
    return !QApplication::isEffectEnabled(Qt::UI_General)
        || !widget->style()->styleHint(QStyle::SH_Widget_Animate, nullptr, widget);
}

void revealComposer(QWidget* widget)
{
    if (reduceMotion(widget)) return;
    auto* effect = new Entrance(widget);
    effect->setBlurHints(QGraphicsBlurEffect::PerformanceHint);
    widget->setGraphicsEffect(effect);
    auto* anim = new QPropertyAnimation(effect, "blurRadius", effect);
    anim->setStartValue(10.0);
    anim->setEndValue(0.0);
    anim->setDuration(1000);
    anim->setEasingCurve(QEasingCurve::InOutCubic);
    QObject::connect(anim, &QPropertyAnimation::finished, effect, [effect] { effect->deleteLater(); });
    anim->start();
}

QString sheet(bool dark)
{
    // Scope the visual rules to this view. Native dialogs retain platform chrome.
    return QStringLiteral(R"(
        QFrame#LoomAiComposerCard, QFrame#LoomAiSidebar, QFrame#LoomAiMessage {
            background-color:%1; border:1px solid %2; border-radius:13px;
        }
        QFrame#LoomAiMessage { border-radius:10px; }
        QPushButton[inlineAction="true"] {
            background:transparent; color:%3; border:1px solid transparent; border-radius:7px; padding:0px;
        }
        QPushButton[inlineAction="true"]:hover, QPushButton[inlineAction="true"]:checked { background:%4; }
        QPushButton[inlineAction="true"]:pressed { background:%2; }
        QPushButton[inlineAction="true"]:focus { border:1px solid %5; }
        QPushButton#LoomAiSend, QPushButton#LoomAiStop { background:%2; border-radius:15px; }
        QPushButton#LoomAiSend:disabled { background:%4; }
        QPushButton#LoomAiModel { padding:1px 7px; border-radius:13px; border-color:%2; }
        QPushButton#LoomAiModel:hover, QPushButton#LoomAiSend:hover, QPushButton#LoomAiStop:hover { border-color:%5; }
        QPlainTextEdit#LoomAiComposer, QLineEdit#LoomAiSessionQuery, QListWidget#LoomAiSessions,
        QTextBrowser#LoomAiPrompt, QTextBrowser#LoomAiReply {
            border:none; background:transparent; color:%3; selection-background-color:%5;
        }
        QLineEdit#LoomAiSessionQuery { padding:5px; border:1px solid %2; border-radius:6px; }
        QListWidget#LoomAiSessions::item { padding:6px 4px; border-radius:6px; }
        QListWidget#LoomAiSessions::item:selected { background:%2; color:%3; }
        QListWidget#LoomAiSessions::item:hover { background:%4; }
        QListWidget#LoomAiSessions::item:disabled { color:%6; }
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
        QDialog#LoomAiModelSettings { background: %8; }
        QDialog#LoomAiModelSettings QLabel, QDialog#LoomAiModelSettings QCheckBox { color:%3; }
        QDialog#LoomAiModelSettings QComboBox, QDialog#LoomAiModelSettings > QLineEdit,
        QDialog#LoomAiModelSettings QPushButton {
            padding:5px 8px; border:1px solid %2; background:%4; color:%3; border-radius:6px;
        }
        QDialog#LoomAiModelSettings QLineEdit#LoomAiModelId { color:%3; background:transparent; }
        QDialog#LoomAiModelSettings QPushButton:hover, QDialog#LoomAiModelSettings QPushButton:focus,
        QDialog#LoomAiModelSettings > QLineEdit:focus, QDialog#LoomAiModelSettings QComboBox:focus {
            border-color:%5;
        }
        QDialog#LoomAiModelSettings QPushButton#LoomAiSaveModel { background:%5; color:white; }
    )").arg(dark ? "rgba(28,30,33,222)" : "rgba(253,253,254,234)",
             dark ? "rgba(255,255,255,46)" : "rgba(20,35,47,44)",
             dark ? "#eeeeef" : "#242930",
             dark ? "rgba(255,255,255,23)" : "rgba(20,35,47,17)",
             dark ? "#319bca" : "#1277b3",
             dark ? "#b4b6ba" : "#596370",
             dark ? "#ffb3a3" : "#a52816", dark ? "#24262a" : "#fafbfc");
}
} // namespace loom::chat
