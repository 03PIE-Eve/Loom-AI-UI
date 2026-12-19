/** @file materials.cpp
 * @brief 将控件映射到视图逻辑坐标，保持玻璃边缘与输入区、消息同步。
 */
#include "materials.hpp"
#include "presentation.hpp"

#include <QApplication>
#include <QEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QVariant>
#include <algorithm>

namespace loom::chat {
namespace {
QRegion rounded(QRect box, GlassMap::Surface surface)
{
    const int radius = surface == GlassMap::Surface::Message ? 8 : 12;
    QPainterPath path;
    path.addRoundedRect(box, radius, radius);
    auto region = QRegion(path.toFillPolygon().toPolygon());
    if (surface == GlassMap::Surface::Sidebar)
        region |= QRect(box.topLeft(), QSize(radius, box.height()));
    return region;
}
}

GlassMap::GlassMap(QWidget* root) : QObject(root), root_(root)
{
    root->installEventFilter(this);
}

void GlassMap::setSolid(bool solid)
{
    if (solid_ == solid) return;
    solid_ = solid;
    schedule();
}

void GlassMap::watch(QWidget* widget, Surface surface)
{
    items_.append({widget, surface});
    for (auto* ancestor = widget; ancestor && ancestor != root_; ancestor = ancestor->parentWidget())
        ancestor->installEventFilter(this);
    schedule();
}

bool GlassMap::eventFilter(QObject*, QEvent* event)
{
    switch (event->type()) {
    case QEvent::Show:
    case QEvent::Hide:
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::ParentChange:
    case QEvent::Destroy:
        schedule();
        break;
    default: break;
    }
    return false;
}

void GlassMap::schedule()
{
    if (pending_) return;
    pending_ = true;
    QTimer::singleShot(0, this, [this] { publish(); });
}

void GlassMap::publish()
{
    pending_ = false;
    items_.erase(std::remove_if(items_.begin(), items_.end(),
                                [](const Entry& item) { return !item.widget; }), items_.end());
    QRegion panels, messages;
    for (const auto& item : items_) {
        if (solid_) break;
        auto* widget = item.widget.data();
        if (!widget->isVisible() || !root_->isAncestorOf(widget) || widget->window() != root_->window()) continue;
        const QRect box(widget->mapTo(root_, QPoint()), widget->size());
        auto visible = root_->rect().intersected(box);
        for (auto* clip = widget->parentWidget(); clip != root_ && !visible.isEmpty(); clip = clip->parentWidget()) {
            visible &= QRect(clip->mapTo(root_, QPoint()), clip->size());
        }
        if (visible.isEmpty()) continue;
        auto& layer = item.surface == Surface::Message ? messages : panels;
        layer |= rounded(box, item.surface) & visible;
    }
    const auto send = [this](const char* name, const QRegion& mask) {
        if (root_->property(name).value<QRegion>() != mask)
            root_->setProperty(name, QVariant::fromValue(mask));
    };
    send("PluginRuntimeStartPageGlass", panels);
    send("PluginRuntimeStartPageBubbles", messages);
}

void GlassMap::shadows(QPainter& painter, bool dark) const
{
    painter.setRenderHint(QPainter::Antialiasing);
    for (const auto& item : items_) {
        if (item.surface == Surface::Message) continue;
        auto* widget = item.widget.data();
        if (!widget || !widget->isVisible() || !root_->isAncestorOf(widget) || widget->window() != root_->window())
            continue;
        const QRect box(widget->mapTo(root_, QPoint()), widget->size());
        if (box.isEmpty()) continue;
        const bool floating = item.surface == Surface::Floating;
        painter.save();
        painter.setClipRegion(QRegion(root_->rect()) - rounded(box, item.surface));
        painter.setPen(Qt::NoPen);
        for (int i = 1; i <= 12; ++i) {
            auto shadow = box.adjusted(-i, -i, i, i).translated(0, floating ? 10 : 8);
            painter.setBrush(QColor(0, 0, 0, (dark ? 3 : 1) + (floating ? 2 : 0)));
            painter.drawRoundedRect(shadow, 12 + i, 12 + i);
        }
        painter.restore();
    }
}

ComposerCard::ComposerCard(QWidget* parent) : QFrame(parent)
{
    setObjectName("LoomAiComposerCard");
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget* old, QWidget* next) {
        if ((old && isAncestorOf(old)) || (next && isAncestorOf(next))) update();
    });
}

void ComposerCard::paintEvent(QPaintEvent* event)
{
    QFrame::paintEvent(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const bool dark = darkSurface(this);
    auto* focus = QApplication::focusWidget();
    if (focus && isAncestorOf(focus)) {
        painter.setPen(dark ? QColor(255, 255, 255, 48) : QColor(0, 0, 0, 45));
        painter.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), 11.5, 11.5);
    }
    if (dark) {
        painter.setPen(QColor(255, 255, 255, 12));
        painter.drawLine(12, 1, width() - 12, 1);
    }
}
}
