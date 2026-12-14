#include "summary.hpp"
#include <QComboBox>
#include <QCheckBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace loom::chat {
SummaryDialog::SummaryDialog(QWidget* parent, Summaries summaries, Scheduler scheduler, ports::ModelRoute route,
                             const QVector<ports::SessionTurn>& turns, const ports::SummarySnapshot& snapshot)
    : QDialog(parent), summaries_(std::move(summaries)), scheduler_(std::move(scheduler)),
      route_(std::move(route)), state_(snapshot)
{
    setObjectName("LoomAiSummary");
    setWindowTitle(tr("会话摘要"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(545, 450);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 18, 18, 18);
    layout->setSpacing(10);
    auto label = [&](const QString& text) {
        auto* item = new QLabel(this);
        item->setTextFormat(Qt::PlainText);
        item->setWordWrap(true);
        item->setText(text);
        layout->addWidget(item);
        return item;
    };
    label(tr("预览会将选定的问答发送给当前模型。应用摘要只改变后续对话的上下文，原始记录会保留。"));
    label(tr("%1 · %2").arg(route_.model, route_.endpoint))->setObjectName("LoomAiCaption");
    auto text = [&](const char* id, const QString& title) {
        auto* area = new QPlainTextEdit(this);
        area->setObjectName(id);
        area->setAccessibleName(title);
        area->setReadOnly(true);
        layout->addWidget(area, 1);
        return area;
    };
    activeLabel_ = label(tr("正在使用的摘要"));
    active_ = text("LoomAiActiveSummary", activeLabel_->text());
    auto* selection = new QHBoxLayout;
    range_ = new QComboBox(this);
    range_->setObjectName("LoomAiSummaryRange");
    range_->setAccessibleName(tr("从开头压缩到所选轮次"));
    range_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    for (const auto& turn : turns) {
        if (turn.running || turn.cancelled || !turn.error.isEmpty() || turn.answer.isEmpty()) continue;
        const auto prompt = turn.prompt.simplified();
        range_->addItem(tr("截至第 %1 轮 · %2").arg(range_->count() + 1)
                        .arg(range_->fontMetrics().elidedText(prompt, Qt::ElideRight, 210)), turn.runId);
    }
    if (range_->count()) range_->setCurrentIndex(qMax(0, range_->count() - 2));
    selection->addWidget(range_, 1);
    auto button = [&](QHBoxLayout* line, const char* id, const QString& name) {
        auto* b = new QPushButton(name, this);
        b->setObjectName(id);
        b->setAutoDefault(false);
        line->addWidget(b);
        return b;
    };
    generate_ = button(selection, "LoomAiGenerateSummary", tr("生成预览"));
    layout->addLayout(selection);
    auto* inspect = new QCheckBox(tr("核对所选问答"), this);
    inspect->setObjectName("LoomAiInspectSummary");
    layout->addWidget(inspect);
    auto* source = text("LoomAiSummarySource", inspect->text());
    source->hide();
    auto populate = [this, source, turns] {
        if (source->isHidden()) return;
        QStringList originals;
        for (const auto& turn : turns) {
            if (turn.running || turn.cancelled || !turn.error.isEmpty() || turn.answer.isEmpty()) continue;
            originals.append(tr("你\n%1\n\n助手\n%2").arg(turn.prompt, turn.answer));
            if (turn.runId == range_->currentData().toString()) break;
        }
        source->setPlainText(originals.join("\n\n"));
    };
    connect(inspect, &QCheckBox::toggled, this, [source, populate](bool show) {
        source->setVisible(show);
        populate();
    });
    connect(range_, qOverload<int>(&QComboBox::currentIndexChanged), this, populate);
    preview_ = text("LoomAiSummaryPreview", tr("摘要预览"));
    preview_->setPlaceholderText(tr("核对生成内容后再应用摘要"));
    status_ = label({});
    auto* actions = new QHBoxLayout;
    restore_ = button(actions, "LoomAiRestoreSummary", tr("恢复完整上下文"));
    actions->addStretch();
    auto* close = button(actions, "LoomAiCloseSummary", tr("关闭"));
    apply_ = button(actions, "LoomAiApplySummary", tr("应用摘要"));
    layout->addLayout(actions);

    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(generate_, &QPushButton::clicked, this, [this] { submit(Action::Preview); });
    connect(apply_, &QPushButton::clicked, this, [this] { submit(Action::Apply); });
    connect(restore_, &QPushButton::clicked, this, [this] { submit(Action::Restore); });
    connect(range_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { discard(); });
    connect(this, &QDialog::finished, this, [this] { discard(); });
    render(snapshot);
}

SummaryDialog::~SummaryDialog() { discard(); }

void SummaryDialog::discard()
{
    if (!requested_) return;
    requested_ = false;
    updateControls();
    (void)summaries_.invoke([id = state_.sessionId](ports::SessionSummaryPort& service) {
        return service.cancelPreview(id);
    });
}

void SummaryDialog::render(const ports::SummarySnapshot& snapshot)
{
    if (state_.sessionId != snapshot.sessionId) { reject(); return; }
    state_ = snapshot;
    active_->setPlainText(state_.activeText);
    activeLabel_->setVisible(!state_.activeText.isEmpty());
    active_->setVisible(!state_.activeText.isEmpty());
    restore_->setVisible(!state_.activeText.isEmpty());
    QString message = state_.error;
    if (!state_.available) message = tr("压缩插件已停用。");
    else if (state_.busy) message = tr("正在处理会话摘要…");
    else if (!range_->count()) message = tr("请先完成一轮问答。");
    else if (route_.model.isEmpty() || route_.endpoint.isEmpty()) message = tr("请先设置模型。");
    status_->setText(message);
    status_->setVisible(!message.isEmpty());
    updateControls();
}

void SummaryDialog::updateControls()
{
    const bool idle = !pending_ && !state_.busy;
    const bool ready = state_.available && requested_ && !state_.previewId.isEmpty() && !state_.previewText.isEmpty();
    preview_->setPlainText(ready ? state_.previewText : QString());
    range_->setEnabled(idle && state_.available && range_->count());
    generate_->setEnabled(range_->isEnabled() && !route_.model.isEmpty() && !route_.endpoint.isEmpty());
    apply_->setEnabled(idle && ready);
    restore_->setEnabled(idle && !state_.activeText.isEmpty());
}

void SummaryDialog::submit(Action action)
{
    if (pending_ || state_.busy) return;
    pending_ = true;
    if (action == Action::Preview) requested_ = true;
    updateControls();
    summaries_.invoke([action, id = state_.sessionId, preview = state_.previewId, route = route_,
                       end = range_->currentData().toString()](ports::SessionSummaryPort& service) {
        if (action == Action::Preview) return service.preview(id, end, route);
        if (action == Action::Apply) return service.apply(id, preview);
        return service.restore(id);
    }).thenOn(scheduler_, [dialog = QPointer<SummaryDialog>(this), action](const pr::Result<void>& result) {
        if (!dialog) return;
        dialog->pending_ = false;
        if (!result.hasValue()) {
            dialog->status_->setText(QString::fromStdString(result.error().message));
            dialog->status_->show();
        } else if (action != Action::Preview) {
            dialog->requested_ = false;
            dialog->accept();
            return;
        }
        dialog->updateControls();
    });
}
} // namespace loom::chat
