/** @file usage_meter.cpp
 * @brief 按 v83 的东亚文字和其他字符估算可见文本，单独汇总服务上报的用量。
 */
#include "usage_meter.hpp"
#include "presentation.hpp"
#include <loom_ai/session.hpp>
#include <QFocusEvent>
#include <QLocale>
#include <QPainter>
#include <QToolTip>
#include <limits>

namespace loom::chat {
namespace {
constexpr qint64 exampleCapacity = 32768;

qint64 estimate(const QString& text)
{
    qint64 eastAsian = 0, other = 0;
    for (int i = 0; i < text.size(); ++i) {
        uint code = text[i].unicode();
        if (QChar::isHighSurrogate(code) && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
            code = QChar::surrogateToUcs4(text[i], text[i + 1]);
            ++i;
        }
        switch (QChar::script(code)) {
        case QChar::Script_Han:
        case QChar::Script_Hiragana:
        case QChar::Script_Katakana:
        case QChar::Script_Hangul: ++eastAsian; break;
        default: ++other; break;
        }
    }
    return eastAsian + (other + 3) / 4;
}

struct Count {
    qint64 total = 0;
    bool estimated = false;
    void add(qint64 reported, qint64 fallback)
    {
        estimated |= reported <= 0 && fallback > 0;
        const auto value = reported > 0 ? reported : fallback;
        total += qMin(value, std::numeric_limits<qint64>::max() - total);
    }
    QString label() const
    {
        return (estimated ? QStringLiteral("≈ ") : QString{}) + QLocale(QLocale::Chinese).toString(total);
    }
};
}

UsageMeter::UsageMeter(QWidget* parent) : QWidget(parent)
{
    setObjectName("LoomAiUsage");
    setFocusPolicy(Qt::TabFocus);
    setCursor(Qt::WhatsThisCursor);
    auto label = font();
    label.setPixelSize(11);
    setFont(label);
    display({});
}

void UsageMeter::display(const QVector<loom_ai::ports::SessionTurn>& turns)
{
    Count in, out;
    qint64 visible = 0;
    for (const auto& turn : turns) {
        const auto prompt = estimate(turn.prompt);
        const auto answer = estimate(turn.answer);
        in.add(turn.inputTokens, prompt);
        out.add(turn.outputTokens, answer);
        visible += prompt + answer;
    }
    input_ = in.label();
    output_ = out.label();
    sweep_ = qRound(360. * 16. * qMin(visible, exampleCapacity) / exampleCapacity);
    setAccessibleName(tr("输入 %1 Token，输出 %2 Token").arg(input_, output_));
    setToolTip(accessibleName() + tr("\n圆环按可见文本估算，约 %1 Token。32,768 是示例刻度，模型上限未知。")
                  .arg(QLocale(QLocale::Chinese).toString(visible)));
    setAccessibleDescription(toolTip());
    update();
}

void UsageMeter::focusInEvent(QFocusEvent* event)
{
    QWidget::focusInEvent(event);
    QToolTip::showText(mapToGlobal(QPoint(0, -16)), toolTip(), this);
}

void UsageMeter::focusOutEvent(QFocusEvent* event)
{
    QToolTip::hideText();
    QWidget::focusOutEvent(event);
}

void UsageMeter::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const bool dark = darkSurface(this);
    const auto ink = dark ? QColor("#acadb1") : QColor("#596370");
    const int center = height() / 2;
    const int span = qMax(0, (width() - 18) / 2 - 18);
    int x = 0;
    if (span >= 12) {
        for (int direction : {-1, 1}) {
            p.setPen(QPen(ink, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(x + 5, center - 4, x + 5, center + 4);
            p.drawLine(x + 2, center + direction, x + 5, center + direction * 4);
            p.drawLine(x + 8, center + direction, x + 5, center + direction * 4);
            const auto label = fontMetrics().elidedText(direction < 0 ? input_ : output_, Qt::ElideMiddle, span);
            p.drawText(QRect(x + 12, 0, span, height()), Qt::AlignLeft | Qt::AlignVCenter, label);
            x += 18 + fontMetrics().horizontalAdvance(label);
        }
    }
    const QRectF ring(x + 1, center - 6, 12, 12);
    p.setPen(QPen(ink, 1.5));
    p.setOpacity(.5);
    p.drawEllipse(ring);
    p.setOpacity(1);
    p.setPen(QPen(dark ? QColor("#49b9e8") : QColor("#1277b3"), 1.7, Qt::SolidLine, Qt::RoundCap));
    p.drawArc(ring, 90 * 16, -sweep_);
}
}
