/** @file materials.hpp
 * @brief 会话卡片只描述形状，桌面只对自己的流体底图做磨砂。
 */
#pragma once

#include <QFrame>
#include <QPointer>
#include <QVector>

namespace loom::chat {
/** @brief 一个视图一份可见区域，滚动和布局期间合并多次通知。 */
class GlassMap final : public QObject {
public:
    enum class Surface { Panel, Sidebar, Message, Floating };
    explicit GlassMap(QWidget* root);

    /** @brief 实色模式清空桌面遮罩，恢复时按最新布局重建。 */
    void setSolid(bool solid);
    bool solid() const { return solid_; }

    /** @brief 跟踪圆角区域及其所有滚动、移动和裁剪祖先。 */
    void watch(QWidget* widget, Surface surface = Surface::Panel);
    /** @brief 在控件后方绘制柔和投影，无需再次抓取控件内容。 */
    void shadows(QPainter& painter, bool dark) const;
private:
    struct Entry { QPointer<QWidget> widget; Surface surface; };
    bool eventFilter(QObject*, QEvent*) override;
    void schedule();
    void publish();
    QWidget* root_;
    QVector<Entry> items_;
    bool pending_ = false;
    bool solid_ = false;
};

/** @brief 输入区高亮跟随整个卡片内的键盘焦点。 */
class ComposerCard final : public QFrame {
public:
    explicit ComposerCard(QWidget* parent);
protected:
    void paintEvent(QPaintEvent* event) override;
};
}
