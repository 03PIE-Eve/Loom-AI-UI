/** @file usage_meter.hpp
 * @brief 会话底栏的输入、输出和可见文本估算。
 */
#pragma once
#include <QWidget>

namespace loom_ai::ports { struct SessionTurn; }
namespace loom::chat {
/** @brief 展示收到的用量并清楚区分估算值，不触发任何模型请求。 */
class UsageMeter final : public QWidget {
public:
    explicit UsageMeter(QWidget* parent);
    void display(const QVector<loom_ai::ports::SessionTurn>& turns);
protected:
    void paintEvent(QPaintEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
private:
    QString input_, output_;
    int sweep_ = 0;
};
}
