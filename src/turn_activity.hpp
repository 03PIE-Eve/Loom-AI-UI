/** @file turn_activity.hpp
 * @brief 在回答上方呈现本轮公开活动。控件只读，不持有工具或审批权限。
 */
#pragma once

#include <loom_ai/session.hpp>
#include <QFrame>

class QLabel;
class QVBoxLayout;

namespace loom::chat {
class GlassMap;

/** @brief 每轮独立折叠。回答、计划和待操作卡片始终位于过程栏之外。 */
class TurnActivity final : public QFrame {
    Q_OBJECT
public:
    /** @brief 消息行拥有控件，玻璃背景只跟踪过程栏整体。 */
    TurnActivity(QWidget* parent, GlassMap& glass);
    /** @brief 从当前快照派生阶段和进展。只有外层已核验的实时审批可显示待批准状态。 */
    void display(const loom_ai::ports::SessionTurn& turn, bool awaitingApproval, bool archived);

Q_SIGNALS:
    /** @brief 展开时通知消息列保留当前入口，避免新增内容挤走正在阅读的一行。 */
    void expanded(QWidget* source);

private:
    enum class Mark { Note, Model, Working, Waiting, Done, Failed, Stopped };
    /** @brief 按事件身份合并一次操作的多个回执，保留可供核对的公开内容。 */
    struct Step {
        QString key;
        QString title;
        QString detail;
        QString result;
        Mark mark = Mark::Note;
    };
    class Line;
    /** @brief 布局拥有控件，标识用于保护当前展开的步骤不被后续事件冒用。 */
    struct Row {
        QString key;
        Line* line;
        QLabel* detail;
    };
    /** @brief 跳过已由计划和模式控件呈现的事件，保留其余动作的首次出现顺序。 */
    void project();
    /** @brief 明细按需装配。重复快照不替换阅读中的文本或焦点。 */
    void showSteps();

    QVector<loom_ai::ports::SessionEvent> events_;
    QVector<Step> steps_;
    bool platform_ = false;
    int latest_ = -1;
    QString summary_;
    Mark outcome_ = Mark::Done;
    QVector<Row> visibleRows_;
    Line* heading_;
    QVBoxLayout* rows_;
};
} // namespace loom::chat
