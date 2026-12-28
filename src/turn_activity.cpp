/** @file turn_activity.cpp
 * @brief 将会话公开事件折叠为按实际操作排列的明细，并呈现实时阶段。
 */
#include "turn_activity.hpp"
#include "materials.hpp"
#include "presentation.hpp"
#include <loom_ai/goal_control.hpp>
#include <loom_ai/platform_tools.hpp>
#include <loom_ai/workspace_query_tool.hpp>
#include <loom_ai/workspace_read_tool.hpp>
#include <QBasicTimer>
#include <QDynamicPropertyChangeEvent>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
/** @brief 只省略绘制内容，辅助功能和进度观察者仍能读到完整原文。 */
class Preview final : public QLabel {
public:
    /** @brief 标题与说明的自然宽度均不能撑开消息列。 */
    Preview(QWidget* parent, const char* name) : QLabel(parent)
    {
        setObjectName(name);
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    /** @brief 未知工具名称可能没有断点，让状态和展开箭头始终留在可见区域。 */
    QSize minimumSizeHint() const override
    {
        return {0, fontMetrics().height()};
    }
    /** @brief 保留路径末尾和百分比，避免把富文本标记解释为样式。 */
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(rect(), Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                         fontMetrics().elidedText(text(), Qt::ElideMiddle, width()));
    }
};

/** @brief 已知工具沿用契约名称匹配。未知工具保留公开名称。 */
QString toolTitle(const QString& name)
{
    using namespace loom_ai::ports;
    if (name == "read_material") return QObject::tr("读取资料");
    if (name == getCurrentGoalToolName) return QObject::tr("查看当前目标");
    if (name == proposeGoalPauseToolName) return QObject::tr("提议暂停目标");
    if (name == userQuestionToolName) return QObject::tr("询问用户");
    if (name == workspaceReadToolName) return QObject::tr("读取工作区文件");
    if (name == workspaceSearchToolName) return QObject::tr("搜索工作区");
    if (name == workspaceGlobToolName) return QObject::tr("查找路径");
    if (name == workspaceRegexToolName) return QObject::tr("正则搜索");
    return name;
}
} // namespace

/** @brief 过程标题和动作共用一行布局。仅存在可展开内容时才接收键盘和点击。 */
class TurnActivity::Line final : public QPushButton {
public:
    /** @brief 图标和展开箭头按逻辑像素绘制，标签由布局独立分配宽度。 */
    Line(QWidget* owner, bool heading) : QPushButton(owner), heading_(heading)
    {
        setObjectName(heading ? "LoomAiRunActivity" : "LoomAiActivityStep");
        setAutoDefault(false);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(heading ? 34 : 29);
        auto* row = new QHBoxLayout(this);
        row->setSpacing(8);
        title_ = new Preview(this, heading ? "LoomAiTurnStatus" : "LoomAiStepTitle");
        hint_ = new Preview(this, "LoomAiActivityHint");
        badge_ = new QLabel(this);
        badge_->setTextFormat(Qt::PlainText);
        badge_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        badge_->setObjectName("LoomAiActivityBadge");
        badge_->setAttribute(Qt::WA_TransparentForMouseEvents);
        row->addWidget(title_);
        row->addWidget(hint_, 1);
        row->addWidget(badge_);
        if (!heading) connect(this, &QPushButton::toggled, this, [this](bool open) {
            hint_->setVisible(!open && !hint_->text().isEmpty());
        });
    }

    /** @brief 显示当前动作。明细只有在展开时才占用高度。 */
    void describe(const QString& title, const QString& hint, const QString& badge, Mark mark, bool foldable)
    {
        if (mark == mark_ && title_->text() == title && hint_->text() == hint &&
            badge_->text() == badge && isCheckable() == foldable) return;
        if (isCheckable() != foldable) {
            if (!foldable) setChecked(false);
            setCheckable(foldable);
        }
        setFocusPolicy(foldable ? Qt::StrongFocus : Qt::NoFocus);
        setAttribute(Qt::WA_TransparentForMouseEvents, !foldable);
        setCursor(foldable ? Qt::PointingHandCursor : Qt::ArrowCursor);
        layout()->setContentsMargins(31, 0, foldable ? 28 : 10, 0);
        title_->setText(title);
        title_->setSizePolicy(hint.isEmpty() ? QSizePolicy::Ignored : QSizePolicy::Preferred, QSizePolicy::Preferred);
        hint_->setText(hint);
        hint_->setVisible(!hint.isEmpty() && (heading_ || !isChecked()));
        badge_->setText(badge);
        badge_->setVisible(!badge.isEmpty());
        QStringList description{title};
        if (!hint.isEmpty()) description.append(hint);
        if (!badge.isEmpty()) description.append(badge);
        setAccessibleName(description.join(QStringLiteral("，")));
        setToolTip(description.join('\n').toHtmlEscaped());
        mark_ = mark;
        syncMotion();
        update();
    }

private:
    /** @brief 只在当前标题可见且正在工作时订阅窗口的动效偏好。 */
    void syncMotion()
    {
        auto* host = heading_ && mark_ == Mark::Working && isVisible() ? window() : nullptr;
        if (host != host_) {
            if (host_) host_->removeEventFilter(this);
            host_ = host;
            if (host) host->installEventFilter(this);
        }
        if (host && !reduceMotion(this)) {
            if (!timer_.isActive()) timer_.start(40, this);
        } else {
            timer_.stop();
            angle_ = 0;
        }
    }
    /** @brief 用户改变系统偏好后立即停用或恢复动画。 */
    bool eventFilter(QObject* object, QEvent* event) override
    {
        if (object == host_ && event->type() == QEvent::DynamicPropertyChange &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "PluginRuntimeReducedMotion") {
            syncMotion();
            update();
        }
        return QPushButton::eventFilter(object, event);
    }
    /** @brief 抽屉重新打开时依据现有阶段恢复动效。 */
    void showEvent(QShowEvent* event) override
    {
        QPushButton::showEvent(event);
        syncMotion();
    }
    /** @brief 抽屉关闭后停止刷新。 */
    void hideEvent(QHideEvent* event) override
    {
        QPushButton::hideEvent(event);
        syncMotion();
    }
    /** @brief 局部重绘状态环，不触发布局和背景遮罩更新。 */
    void timerEvent(QTimerEvent* event) override
    {
        if (event->timerId() != timer_.timerId()) return QPushButton::timerEvent(event);
        angle_ = (angle_ + 12) % 360;
        update(5, 0, 20, height());
    }
    /** @brief 静态图形同时区分完成、等待、停止和失败，关闭动效仍保留状态。 */
    void paintEvent(QPaintEvent* event) override
    {
        QPushButton::paintEvent(event);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.translate(15, height() * .5);
        const auto muted = badge_->palette().color(QPalette::WindowText);
        p.setPen(QPen(muted, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        if (isCheckable()) {
            p.save();
            p.translate(width() - 30, 0);
            if (isChecked()) p.rotate(90);
            p.drawPolyline(QPolygonF({QPointF(-1.5, -3.5), QPointF(2, 0), QPointF(-1.5, 3.5)}));
            p.restore();
        }
        const auto dark = darkSurface(this);
        const auto color = mark_ == Mark::Done ? QColor(dark ? "#76ccb1" : "#218268") :
                           mark_ == Mark::Failed ? QColor(dark ? "#ff9a92" : "#ba3e35") :
                           mark_ == Mark::Waiting ? QColor(dark ? "#f1b875" : "#9a600a") :
                           mark_ == Mark::Working ? QColor(dark ? "#87c5ff" : "#286acd") : muted;
        p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        if (mark_ == Mark::Note) {
            p.drawEllipse(QPointF(), 3.3, 3.3);
        } else if (mark_ == Mark::Model) {
            p.drawPolygon(QPolygonF({QPointF(0, -6), QPointF(1.8, -1.8), QPointF(6, 0), QPointF(1.8, 1.8),
                                     QPointF(0, 6), QPointF(-1.8, 1.8), QPointF(-6, 0), QPointF(-1.8, -1.8)}));
        } else if (mark_ == Mark::Working) {
            p.setOpacity(.23);
            p.drawEllipse(QPointF(), 6, 6);
            p.setOpacity(1);
            p.drawArc(QRectF(-6, -6, 12, 12), (90 - angle_) * 16, -116 * 16);
        } else if (mark_ == Mark::Done) {
            p.drawPolyline(QPolygonF({QPointF(-5, 0), QPointF(-1, 4), QPointF(5, -4)}));
        } else {
            p.drawEllipse(QPointF(), 6, 6);
            if (mark_ == Mark::Waiting) {
                p.drawLine(0, -3, 0, 0);
                p.drawLine(0, 0, 2, 1);
            } else if (mark_ == Mark::Failed) {
                p.drawLine(0, -3, 0, 0);
                p.drawPoint(0, 3);
            } else {
                p.fillRect(QRect(-2, -2, 4, 4), color);
            }
        }
    }

    bool heading_;
    Preview *title_, *hint_;
    QLabel* badge_;
    Mark mark_ = Mark::Note;
    QBasicTimer timer_;
    QPointer<QWidget> host_;
    int angle_ = 0;
};

TurnActivity::TurnActivity(QWidget* parent, GlassMap& glass) : QFrame(parent)
{
    setObjectName("LoomAiTurnActivity");
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* stack = new QVBoxLayout(this);
    stack->setContentsMargins(1, 1, 1, 1);
    stack->setSpacing(0);
    heading_ = new Line(this, true);
    stack->addWidget(heading_);
    rows_ = new QVBoxLayout;
    rows_->setSpacing(0);
    rows_->setContentsMargins(12, 0, 4, 2);
    stack->addLayout(rows_);
    connect(heading_, &QPushButton::toggled, this, [this](bool open) {
        showSteps();
        if (open) Q_EMIT expanded(heading_);
    });
    glass.watch(this, GlassMap::Surface::Message);
}

void TurnActivity::project()
{
    steps_.clear();
    latest_ = -1;
    int calls = 0;
    int platformPhase = -1;
    QHash<QString, int> indices;
    auto entry = [&](const QString& key) -> Step& {
        latest_ = indices.value(key, steps_.size());
        if (latest_ == steps_.size()) {
            indices.insert(key, latest_);
            steps_.append(Step{key});
        }
        return steps_[latest_];
    };
    for (const auto& event : qAsConst(events_)) {
        const auto& kind = event.kind;
        const auto& id = event.id;
        const auto text = event.text.trimmed();
        if (kind == "plan_step" || kind == "agent_preset" || text.isEmpty()) continue;
        if (kind == "approval_requested" || kind == "decision_allowed" || kind == "decision_denied") {
            const bool request = kind == "approval_requested";
            const bool denied = kind == "decision_denied";
            // 普通审批和检索技能由各自的会话写入方在首个斜线后保留完整动作标识。
            const auto action = request ? id : id.section('/', 1);
            auto& step = entry(action.isEmpty() ? "event/" + id : "action/" + action);
            step.title = tr("工具请求");
            step.detail = text;
            step.result = request ? tr("已申请") : denied ? tr("已拒绝") : tr("已批准");
            step.mark = denied ? Mark::Stopped : Mark::Note;
        } else if (kind.startsWith("tool_")) {
            const auto outcome = kind.mid(5);
            const auto suffix = " · " + outcome;
            auto& step = entry("action/" + (id.endsWith('/' + outcome) ? id.left(id.size() - outcome.size() - 1) : id));
            // 工具回执只替换结果，范围与之前收到的决定可在详情中复核。
            if (!step.result.isEmpty() && step.mark != Mark::Stopped && outcome != "denied")
                step.detail += '\n' + step.result;
            step.title = toolTitle(text.endsWith(suffix) ? text.left(text.size() - suffix.size()) : text);
            if (outcome == "completed") {
                step.mark = Mark::Done;
                step.result = tr("已完成");
            } else if (outcome == "denied" || outcome == "cancelled") {
                step.mark = Mark::Stopped;
                step.result = outcome == "denied" ? tr("已拒绝") : tr("已取消");
            } else if (outcome == "failed" || outcome == "unavailable") {
                step.mark = Mark::Failed;
                step.result = outcome == "unavailable" ? tr("不可用") : tr("执行失败");
            }
        } else if (kind == "progress" && id.startsWith("workflow.")) {
            auto& step = entry(id.section('.', 0, -2));
            step.title = text.section(" · ", 0, 0);
            step.result = text.section(" · ", 1);
            step.mark = id.endsWith(".started") ? Mark::Working : Mark::Done;
        } else if (kind == "progress" && id.startsWith("agent.model.")) {
            auto& step = entry(id);
            step.title = tr("调用模型");
            step.result = tr("第 %1 次").arg(++calls);
            step.mark = Mark::Model;
        } else if (kind == "progress" && platform_ && id.startsWith("platform.")) {
            // 每轮只派发一个平台操作。按等待、0 到 100、终态排序，避免晚到的记录覆盖进展。
            bool measured = false;
            const int percent = id.section('.', 1).toInt(&measured);
            const int phase = measured ? percent : id == "platform.awaiting" ? -1 : 101;
            if (phase < platformPhase) continue;
            platformPhase = phase;
            auto& step = entry("platform");
            step.title = tr("平台操作");
            step.detail = text;
            step.mark = id == "platform.awaiting" ? Mark::Waiting : id == "platform.unknown" ? Mark::Failed :
                        id == "platform.completed" || id == "platform.withheld" ? Mark::Done : Mark::Working;
        } else if (kind == "delegation_started" || kind == "delegation_completed") {
            auto& step = entry("delegation/" + text);
            step.title = tr("委派审阅");
            step.detail = text;
            step.mark = kind == "delegation_started" ? Mark::Working : Mark::Done;
        } else {
            auto& step = entry("event/" + id);
            step.title = kind == "skill_activated" ? tr("启用技能") : tr("进度");
            step.detail = text;
        }
    }
    // 收起后最多展示两类动作。失败、拒绝或取消优先保留具体结果。
    summary_.clear();
    outcome_ = Mark::Done;
    QStringList kinds;
    QHash<QString, int> counts;
    for (const auto& step : qAsConst(steps_)) {
        if (step.mark == Mark::Model) continue;
        // 平台回执区分业务完成、未发送和结果待核实，收起时仍需保留这层区别。
        const auto& title = step.key == "platform" ? step.detail : step.title;
        if (step.mark == Mark::Failed || (step.mark == Mark::Stopped && outcome_ != Mark::Failed)) {
            outcome_ = step.mark;
            summary_ = title;
            if (!step.result.isEmpty()) summary_ += " · " + step.result;
        }
        if (++counts[title] == 1 && kinds.size() < 2) kinds.append(title);
    }
    if (outcome_ == Mark::Done) {
        for (auto& kind : kinds) {
            const auto count = counts.value(kind);
            if (count > 1) kind += tr(" %1 次").arg(count);
        }
        summary_ = kinds.join(tr("、"));
    }
}

void TurnActivity::showSteps()
{
    const int count = heading_->isChecked() ? steps_.size() : 0;
    while (visibleRows_.size() > count) {
        const auto row = visibleRows_.takeLast();
        delete row.line;
        delete row.detail;
    }
    for (int i = 0; i < count; ++i) {
        const auto& step = steps_.at(i);
        if (i == visibleRows_.size()) {
            auto* line = new Line(this, false);
            auto* detail = wrappingLabel(this, "LoomAiActionDetail");
            detail->setContentsMargins(31, 2, 12, 7);
            detail->hide();
            connect(line, &QPushButton::toggled, detail, [this, line, detail](bool open) {
                detail->setVisible(open);
                if (open) Q_EMIT expanded(line);
            });
            rows_->addWidget(line);
            rows_->addWidget(detail);
            visibleRows_.append(Row{step.key, line, detail});
        }
        auto& row = visibleRows_[i];
        if (row.key != step.key) {
            row.line->setChecked(false);
            row.key = step.key;
        }
        row.line->describe(step.title, step.detail.section('\n', 0, 0), step.result, step.mark, !step.detail.isEmpty());
        if (row.detail->text() != step.detail) row.detail->setText(step.detail);
    }
}

void TurnActivity::display(const loom_ai::ports::SessionTurn& turn, bool awaitingApproval, bool archived)
{
    const bool platform = turn.presetId == loom_ai::ports::platformPreset;
    if (platform != platform_ || (!turn.events.isSharedWith(events_) &&
        !std::equal(events_.cbegin(), events_.cend(), turn.events.cbegin(), turn.events.cend(),
            [](const auto& a, const auto& b) { return a.id == b.id && a.kind == b.kind && a.text == b.text; }))) {
        events_ = turn.events;
        platform_ = platform;
        project();
        if (steps_.isEmpty()) heading_->setChecked(false);
        else if (heading_->isChecked()) showSteps();
    }

    const bool active = !archived && (turn.running || turn.question.has_value());
    const auto* last = latest_ < 0 ? nullptr : &steps_.at(latest_);
    if (!last && !active && !turn.cancelled && turn.error.isEmpty()) {
        hide();
        return;
    }
    Mark mark = Mark::Working;
    QString label, preview;
    if (turn.cancelled) {
        label = tr("已停止");
        mark = Mark::Stopped;
    } else if (!turn.error.isEmpty()) {
        label = tr("运行失败");
        mark = Mark::Failed;
    } else if (!active) {
        mark = outcome_;
        label = mark == Mark::Failed ? tr("部分操作失败") : tr("处理过程");
        preview = summary_;
    } else if (turn.question || awaitingApproval) {
        label = turn.question ? tr("等待你的答复") : tr("等待审批");
        mark = Mark::Waiting;
    } else if (last && last->key == "platform" && (turn.answer.isEmpty() || last->mark != Mark::Done)) {
        label = last->detail;
        mark = last->mark;
    } else if (!turn.answer.isEmpty()) {
        label = tr("正在生成");
    } else if (!last || last->mark == Mark::Model) {
        label = tr("思考中");
        preview = turn.model;
    } else {
        label = tr("正在处理");
        preview = last->key.startsWith("event/") ? last->detail.section('\n', 0, 0) :
                  last->title + (last->result.isEmpty() ? QString{} : " · " + last->result);
    }
    heading_->describe(label, preview, last ? tr("%1 步").arg(steps_.size()) : QString{}, mark, last != nullptr);
    show();
}
} // namespace loom::chat
