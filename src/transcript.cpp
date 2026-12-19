#include "transcript.hpp"
#include <loom_ai/platform_tools.hpp>
#include "presentation.hpp"
#include "materials.hpp"
#include "local_markdown_browser.hpp"
#include "report.hpp"
#include "plan_checklist.hpp"
#include "workspace_review_dialog.hpp"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <QtMath>
#include <algorithm>

namespace loom::chat {
namespace {
// Session searches simplified text. Translate the matched UTF-16 range back
// to the original document so a single space can span tabs or whole paragraphs.
QPair<int, int> historyMatch(const QString& source, const QString& query)
{
    const auto needle = query.simplified();
    const auto start = source.simplified().indexOf(needle, 0, Qt::CaseInsensitive);
    if (start < 0 || needle.isEmpty()) return {-1, 0};
    int position = 0;
    auto skipSpaces = [&] {
        while (position < source.size() && source.at(position).isSpace()) ++position;
    };
    skipSpaces();
    int first = position;
    for (int i = 0; i < start + needle.size() && position < source.size(); ++i) {
        if (i == start) first = position;
        if (source.at(position).isSpace()) skipSpaces();
        else ++position;
    }
    return {first, position - first};
}

class Text final : public LocalMarkdownBrowser {
public:
    Text(QWidget* parent, const char* id) : LocalMarkdownBrowser(parent)
    {
        setObjectName(id);
        setFrameShape(QFrame::NoFrame);
        setAcceptRichText(false);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        document()->setDocumentMargin(0);
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                this, [this](QSizeF size) { setFixedHeight(qMax(fontMetrics().height(), qCeil(size.height()) + 2)); });
    }
    void answer(const QString& text, bool completed)
    {
        if (completed) showMarkdown(text);
        else setPlainText(text);
    }
    bool highlight(const QString& query)
    {
        const auto cursor = document()->find(query);
        if (cursor.isNull()) return false;
        setTextCursor(cursor);
        return true;
    }
    bool highlightHistory(const QString& query)
    {
        const auto [first, length] = historyMatch(document()->toRawText(), query);
        if (first < 0) return false;
        QTextCursor cursor(document());
        cursor.setPosition(first + length);
        cursor.setPosition(first, QTextCursor::KeepAnchor);
        setTextCursor(cursor);
        return true;
    }
};

/** @brief 消息自然收窄，宽气泡由布局留出对侧一成空间，缩窗后仍能重新折行。 */
class Bubble final : public QFrame {
public:
    Bubble(QWidget* owner, QVBoxLayout* stack, GlassMap& glass, bool user) : QFrame(owner)
    {
        setObjectName(user ? "LoomAiPromptBubble" : "LoomAiReplyBubble");
        setAccessibleName(user ? tr("你") : tr("助手"));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        auto* line = new QHBoxLayout;
        line->setSpacing(0);
        if (user) line->addStretch(1);
        line->addWidget(this, 9);
        if (!user) line->addStretch(1);
        stack->addLayout(line);
        auto* body = new QVBoxLayout(this);
        body->setContentsMargins(10, 7, 10, 7);
        body->setSpacing(4);
        text = new Text(this, user ? "LoomAiPrompt" : "LoomAiReply");
        text->setAccessibleName(accessibleName());
        body->addWidget(text);
        glass.watch(this, GlassMap::Surface::Message);
    }
    /** @brief 限制自然宽度时只测量已排版文档，不重复解析 Markdown。 */
    void fit()
    {
        auto* doc = text->document();
        const auto previous = doc->textWidth();
        doc->setTextWidth(560);
        const auto natural = qCeil(doc->idealWidth()) + 25;
        doc->setTextWidth(previous);
        setMaximumWidth(qMax(38, natural));
    }
    Text* text;
};

QLabel* caption(QWidget* owner, const QString& text)
{
    auto* title = new QLabel(text, owner);
    title->setObjectName("LoomAiCaption");
    title->setTextFormat(Qt::PlainText);
    return title;
}
} // namespace

class Transcript::Turn final : public QFrame {
public:
    Turn(Transcript* log, const loom_ai::ports::SessionTurn& turn)
        : QFrame(log->widget()), run(turn.runId)
    {
        setObjectName("LoomAiMessage");
        auto* stack = new QVBoxLayout(this);
        stack->setContentsMargins(0, 0, 0, 0);
        stack->setSpacing(7);
        auto* question = new Bubble(this, stack, log->glass_, true);
        prompt = question->text;
        prompt->setPlainText(turn.prompt);
        question->fit();
        material = caption(this, {});
        material->setWordWrap(true);
        stack->addWidget(material);
        attached = new QVBoxLayout;
        stack->addLayout(attached);
        auto* header = new QHBoxLayout;
        header->setSpacing(3);
        author = caption(this, {});
        header->addWidget(author);
        header->addStretch();
        report = iconButton(this, "LoomAiReport", tr("查看报告或导出 Markdown、PDF"), Glyph::Export);
        branch = iconButton(this, "LoomAiBranch", tr("从此处创建分支"), Glyph::Branch);
        copy = iconButton(this, "LoomAiCopy", tr("复制回答"), Glyph::Copy);
        report->setFixedSize(24, 24);
        branch->setFixedSize(24, 24);
        copy->setFixedSize(24, 24);
        header->addWidget(report);
        header->addWidget(branch);
        header->addWidget(copy);

        activity = new QPushButton(this);
        activity->setObjectName("LoomAiRunActivity");
        activity->setProperty("inlineAction", true);
        activity->setCheckable(true);
        activity->setCursor(Qt::PointingHandCursor);
        activity->setMaximumHeight(26);
        stack->addWidget(activity, 0, Qt::AlignLeft);
        log->glass_.watch(activity, GlassMap::Surface::Message);
        events = caption(this, {});
        events->setObjectName("LoomAiEvents");
        events->setWordWrap(true);
        events->setTextInteractionFlags(Qt::TextSelectableByMouse);
        stack->addWidget(events);
        log->glass_.watch(events, GlassMap::Surface::Message);
        connect(activity, &QPushButton::toggled, this, [this](bool open) {
            events->setVisible(open);
            activity->setText((open ? QStringLiteral("⌄  ") : QStringLiteral("›  ")) + activityLabel);
            if (open) revealPanel(events);
        });
        approval = new QFrame(this);
        approval->setObjectName("LoomAiToolApproval");
        log->glass_.watch(approval);
        auto* request = new QVBoxLayout(approval);
        request->setContentsMargins(11, 9, 11, 9);
        request->setSpacing(7);
        details = new QLabel(approval);
        details->setObjectName("LoomAiToolSummary");
        details->setWordWrap(true);
        details->setTextFormat(Qt::PlainText);
        details->setTextInteractionFlags(Qt::TextSelectableByMouse);
        request->addWidget(details);
        retain = new QCheckBox(tr("仅在本地保留文件原文"), approval);
        retain->setObjectName("LoomAiRetainWorkspaceReadArtifact");
        retain->setToolTip(tr("模型仅收到获准的节录。保留超过 4 KiB 的原文后，可在本轮结束后查看。"));
        retain->hide();
        request->addWidget(retain);
        connect(retain, &QCheckBox::toggled, this, [this] { pressedDecision = nullptr; });
        auto* actions = new QHBoxLayout;
        actions->addStretch();
        auto button = [&](const char* id, const QString& name, bool allow) {
            auto* b = new QPushButton(name, approval);
            b->setObjectName(id);
            b->setAutoDefault(false);
            actions->addWidget(b);
            connect(b, &QPushButton::pressed, this, [this, b] { pressedDecision = b; });
            connect(b, &QPushButton::clicked, this, [this, log, b, allow] {
                if (pressedDecision != b || action.isEmpty() || !approval->isEnabled()) return;
                pressedDecision = nullptr;
                approval->setEnabled(false);
                log->decision_(run, action, allow, allow && !retain->isHidden() && retain->isChecked());
            });
        };
        button("LoomAiDenyTool", tr("拒绝"), false);
        button("LoomAiAllowTool", tr("允许一次"), true);
        request->addLayout(actions);
        stack->addWidget(approval);
        response = new Bubble(this, stack, log->glass_, false);
        reply = response->text;

        plan = new QVBoxLayout;
        stack->addLayout(plan);
        stack->addLayout(header);
        cited = new QVBoxLayout;
        stack->addLayout(cited);
        planAction = [log, runId = run](const QString& step, bool value) { log->step_(runId, step, value); };
        search = new QPushButton(tr("查看工作区检索结果"), this);
        search->setObjectName("LoomAiSearchResults");
        search->setProperty("inlineAction", true);
        search->setCursor(Qt::PointingHandCursor);
        stack->addWidget(search, 0, Qt::AlignLeft);
        connect(search, &QPushButton::clicked, this, [this, log] { log->showResults_(run); });
        original = new QPushButton(tr("查看本地文件原文"), this);
        original->setObjectName("LoomAiOpenWorkspaceReadArtifact");
        original->setProperty("inlineAction", true);
        original->setCursor(Qt::PointingHandCursor);
        original->hide();
        stack->addWidget(original, 0, Qt::AlignLeft);
        connect(original, &QPushButton::clicked, this, [this, log] { log->resource_(run, "read-artifact"); });
        resource = new QPushButton(this);
        resource->setObjectName("LoomAiTurnResource");
        resource->setProperty("runId", run);
        resource->setProperty("inlineAction", true);
        resource->setCursor(Qt::PointingHandCursor);
        resource->hide();
        stack->addWidget(resource, 0, Qt::AlignLeft);
        connect(resource, &QPushButton::clicked, this, [this, log] {
            log->resource_(run, resource->property("resourceType").toString());
        });
        metadata = caption(this, {});
        metadata->setObjectName("LoomAiTurnMetadata");
        metadata->setWordWrap(true);
        metadata->setTextInteractionFlags(Qt::TextSelectableByMouse);
        stack->addWidget(metadata);
        reviewArea = new QVBoxLayout;
        stack->addLayout(reviewArea);
        status = caption(this, {});
        status->setObjectName("LoomAiTurnStatus");
        status->setWordWrap(true);
        stack->addWidget(status);
        retry = new QPushButton(tr("重试"), this);
        retry->setObjectName("LoomAiRetryTurn");
        retry->setProperty("runId", run);
        retry->setProperty("inlineAction", true);
        retry->setCursor(Qt::PointingHandCursor);
        retry->setToolTip(tr("核对原任务的提问和资料后重试"));
        retry->hide();
        stack->addWidget(retry, 0, Qt::AlignLeft);
        connect(retry, &QPushButton::clicked, this, [this, log] { log->resource_(run, "retry"); });
        connect(branch, &QPushButton::clicked, log, [log, id = log->session_, runId = run] {
            log->branch_(id, runId);
        });
        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(raw); });
        connect(report, &QPushButton::clicked, this, [this] { showReport(this); });
        refresh(turn);
    }

    QDialog* showReport(QWidget* owner)
    {
        if (!complete || raw.isEmpty() || preview) return nullptr;
        auto names = references;
        for (auto& id : names) {
            for (const auto& entry : sources) {
                if (!activeCitations.contains(id) || entry.materialId != id) continue;
                id = entry.name + " · " + id;
                break;
            }
        }
        preview = new Report(owner, raw, names);
        preview->open();
        return preview;
    }

    void refresh(const loom_ai::ports::SessionTurn& turn)
    {
        if (!std::equal(references.cbegin(), references.cend(), turn.references.cbegin(), turn.references.cend())) {
            references = turn.references;
            if (preview) preview->reject();
        }
        author->setText(turn.agent ? tr("Agent") : tr("助手"));
        material->setText(tr("本轮资料 · %1").arg(turn.materialName));
        hasAttachment = !turn.materialName.isEmpty();
        material->setVisible(sources.isEmpty() && hasAttachment);
        QStringList timeline;
        QString platformStatus;
        QVector<loom_ai::ports::SessionEvent> steps;
        for (const auto& event : turn.events) {
            if (event.text.isEmpty()) continue;
            if (event.kind == "plan_step" && !event.id.isEmpty()) { steps.append(event); continue; }
            if (turn.presetId == loom_ai::ports::platformPreset && event.kind == "progress") {
                platformStatus = event.text;
                timeline.append(platformStatus);
            } else timeline.append(event.kind.isEmpty() ? event.text : event.kind + " · " + event.text);
        }
        if (!std::equal(steps.cbegin(), steps.cend(), planSteps.cbegin(), planSteps.cend(), [](const auto& a, const auto& b) {
                return a.id == b.id && a.text == b.text && a.checked == b.checked;
            })) {
            planSteps = steps;
            delete checklist;
            checklist = planSteps.isEmpty() ? nullptr : new PlanChecklist(planSteps, planAction, this);
            if (checklist) plan->addWidget(checklist);
        }
        if (checklist) checklist->setEnabled(!turn.running && !turn.cancelled && turn.error.isEmpty());
        activityLabel = tr("执行过程（%1）").arg(timeline.size());
        activity->setText((activity->isChecked() ? QStringLiteral("⌄  ") : QStringLiteral("›  ")) + activityLabel);
        activity->setVisible(!timeline.isEmpty());
        events->setVisible(!timeline.isEmpty() && activity->isChecked());
        events->setText(timeline.join('\n'));
        const auto next = hasLiveApproval(turn) ? turn.pendingActionId : QString{};
        // A progress update can replace the request between press and release.
        // Discard that gesture even if the previous request later reappears.
        if (next != action || approvalSummary != turn.pendingActionSummary ||
            approvalModel != turn.model || approvalEndpoint != turn.endpoint) {
            pressedDecision = nullptr;
            retain->setChecked(false);
            action = next;
            approvalSummary = turn.pendingActionSummary;
            approvalModel = turn.model;
            approvalEndpoint = turn.endpoint;
            approval->setEnabled(true);
        }
        approval->setVisible(!action.isEmpty());
        auto summary = turn.pendingActionSummary;
        QStringList missing;
        if (!turn.model.isEmpty() && !summary.contains(turn.model)) missing.append(turn.model);
        if (!turn.endpoint.isEmpty() && !summary.contains(turn.endpoint)) missing.append(turn.endpoint);
        if (!missing.isEmpty()) summary += "\n\n" + missing.join(" · ");
        details->setText(tr("等待审批\n%1").arg(summary));
        QStringList info;
        if (!turn.model.isEmpty() && action.isEmpty()) info.append(turn.model);
        if (turn.inputTokens > 0 || turn.outputTokens > 0)
            info.append(tr("输入 %1 · 输出 %2 tokens").arg(turn.inputTokens).arg(turn.outputTokens));
        if (!references.isEmpty()) info.append(tr("引用资料 · %1").arg(references.join("、")));
        metadata->setText(info.join("  ·  "));
        metadata->setToolTip(turn.endpoint.toHtmlEscaped());
        metadata->setVisible(!info.isEmpty());
        const bool final = !turn.running && !turn.cancelled && turn.error.isEmpty() && !turn.question;
        search->setVisible(!turn.running && !turn.searchMetadata.isEmpty());
        if (turn.answer != raw || final != complete) {
            if (preview) preview->reject();
            complete = final;
            raw = turn.answer;
            reply->answer(raw, final);
            response->fit();
        }
        response->setVisible(!raw.isEmpty() && !checklist);
        author->setVisible(!raw.isEmpty());
        branch->setVisible(final && !raw.isEmpty());
        report->setVisible(final && !raw.isEmpty());
        copy->setVisible(!raw.isEmpty());
        const auto message = turn.question ? tr("等待你的答复") :
            turn.cancelled ? (turn.error.isEmpty() ? tr("已停止") : turn.error) :
            turn.running && !platformStatus.isEmpty() ? platformStatus : turn.running ?
            (raw.isEmpty() ? tr("正在等待回复…") : tr("正在生成…")) : turn.error;
        status->setText(message);
        status->setVisible(!message.isEmpty() && action.isEmpty());
    }

    void showFileReview(Transcript* log, const QString& value)
    {
        if (reviewMetadata == value) return;
        reviewMetadata = value;
        while (auto* item = reviewArea->takeAt(0)) {
            delete item->widget();
            delete item;
        }
        if (value.isEmpty()) return;
        const auto text = workspaceReviewSummary(value);
        if (text.isEmpty()) return;
        auto* summary = caption(this, text);
        summary->setObjectName("LoomAiWorkspaceReviewSummary");
        summary->setProperty("runId", run);
        summary->setWordWrap(true);
        summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
        reviewArea->addWidget(summary);
        auto* open = new QPushButton(tr("查看本轮文件变更"), this);
        open->setObjectName("LoomAiOpenWorkspaceReview");
        open->setProperty("runId", run);
        open->setProperty("inlineAction", true);
        open->setCursor(Qt::PointingHandCursor);
        connect(open, &QPushButton::clicked, this, [this, log] { log->resource_(run, "file-review"); });
        reviewArea->addWidget(open, 0, Qt::AlignLeft);
    }

    void setMaterials(QVector<Material> items, const std::function<void(Material)>& open)
    {
        QStringList citations;
        for (const auto& item : items)
            if (item.cited && complete && references.contains(item.materialId)) citations.append(item.materialId);
        if (activeCitations == citations &&
            std::equal(items.cbegin(), items.cend(), sources.cbegin(), sources.cend(), sameMaterial)) return;
        activeCitations = std::move(citations);
        if (preview) preview->reject();
        for (auto* group : {attached, cited}) {
            while (auto* item = group->takeAt(0)) {
                delete item->widget();
                delete item;
            }
        }
        sources = std::move(items);
        material->setVisible(sources.isEmpty() && hasAttachment);
        for (const auto& entry : sources) {
            const auto add = [&](QVBoxLayout* group, const QString& side, const QString& label) {
                auto* button = new QPushButton(this);
                button->setObjectName("LoomAiMaterialReference");
                button->setProperty("inlineAction", true);
                button->setProperty("runId", entry.runId);
                button->setProperty("materialId", entry.materialId);
                button->setProperty("side", side);
                button->setText(button->fontMetrics().elidedText(label, Qt::ElideMiddle, 260).replace("&", "&&"));
                button->setAccessibleName(label);
                button->setToolTip((label + " · " + entry.materialId).toHtmlEscaped());
                button->setCursor(Qt::PointingHandCursor);
                connect(button, &QPushButton::clicked, this, [entry, open] { open(entry); });
                group->addWidget(button, 0, Qt::AlignLeft);
            };
            add(attached, "prompt", tr("本轮资料 · %1").arg(entry.name));
            if (activeCitations.contains(entry.materialId)) add(cited, "answer", tr("引用资料 · %1").arg(entry.name));
        }
    }

    QVBoxLayout *attached, *cited;
    QVBoxLayout* reviewArea;
    QString reviewMetadata;
    QVector<Material> sources;
    QStringList activeCitations;
    bool hasAttachment = false;
    QString run, raw, action;
    QString approvalSummary, approvalModel, approvalEndpoint;
    QPushButton* pressedDecision = nullptr;
    QCheckBox* retain;
    QPushButton* original;
    bool complete = false;
    Text *prompt, *reply;
    Bubble* response;
    QLabel *status, *material, *metadata, *events, *details, *author;
    QPushButton *branch, *copy, *report, *activity, *search, *resource, *retry;
    QFrame* approval;
    QString activityLabel;
    QStringList references;
    QPointer<Report> preview;
    QVBoxLayout* plan;
    QVector<loom_ai::ports::SessionEvent> planSteps;
    std::function<void(const QString&, bool)> planAction;
    PlanChecklist* checklist = nullptr;
};

Transcript::Transcript(QWidget* owner, GlassMap& glass, std::function<void(QString, QString)> branch, ToolDecision decide,
                       std::function<void(QString)> showResults, Decision step,
                       std::function<void(QString, QString)> openResource)
    : QScrollArea(owner), glass_(glass), branch_(std::move(branch)), decision_(std::move(decide)),
      showResults_(std::move(showResults)), step_(std::move(step)), resource_(std::move(openResource))
{
    setObjectName("LoomAiTranscript");
    setAccessibleName(tr("对话记录"));
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* log = new QWidget;
    log->setObjectName("LoomAiLog");
    layout_ = new QVBoxLayout(log);
    layout_->setContentsMargins(5, 4, 5, 4);
    layout_->setSpacing(7);
    layout_->addStretch();
    setWidget(log);
    viewport()->setAutoFillBackground(false);
    log->setAutoFillBackground(false);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int position) {
        following_ = position + 16 >= verticalScrollBar()->maximum();
    });
    connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] {
        if (following_) restore(-1);
    });
}

void Transcript::updateRetries(const QSet<QString>& runs)
{
    for (auto* row : rows_) row->retry->setVisible(runs.contains(row->run));
}

void Transcript::updateMaterials(const QVector<Material>& items, std::function<void(Material)> preview)
{
    QHash<QString, QVector<Material>> byRun;
    for (const auto& item : items) byRun[item.runId].append(item);
    for (auto* row : rows_) row->setMaterials(byRun.value(row->run), preview);
}

void Transcript::updateWorkspaceReviews(const QHash<QString, QString>& info)
{
    for (auto* row : rows_) row->showFileReview(this, info.value(row->run));
}

void Transcript::updateResources(const QHash<QString, QString>& types)
{
    for (auto* row : rows_) {
        const auto type = types.value(row->run);
        if (type == row->resource->property("resourceType").toString()) continue;
        row->resource->setProperty("resourceType", type);
        row->resource->setVisible(!type.isEmpty());
        if (!type.isEmpty())
            row->resource->setText(type == "image" ? tr("预览本轮图片") : type == "workflow" ? tr("查看工作流")
                                   : type == "team" ? tr("查看团队报告") : tr("查看委派报告"));
    }
}

void Transcript::retryDecision(const QString& runId, const QString& actionId)
{
    for (auto* row : rows_) {
        if (row->run != runId || row->action != actionId) continue;
        row->retain->setChecked(false);
        row->approval->setEnabled(true);
    }
}

void Transcript::updateReadArtifacts(const QHash<QString, QString>& pending, const QStringList& artifacts)
{
    for (auto* row : rows_) {
        const bool eligible = !row->action.isEmpty() && pending.value(row->run) == row->action;
        if (row->retain->isHidden() == eligible) {
            row->pressedDecision = nullptr;
            row->retain->setChecked(false);
            row->retain->setVisible(eligible);
        }
        row->original->setVisible(row->complete && artifacts.contains(row->run));
    }
}

QVBoxLayout* Transcript::planArea(const QString& run) const
{
    for (auto* row : rows_)
        if (row->run == run && row->complete) return row->plan;
    return nullptr;
}

void Transcript::restore(int position)
{
    const auto revision = ++scrollRevision_;
    QTimer::singleShot(0, this, [this, revision, position] {
        if (revision != scrollRevision_) return;
        auto* bar = verticalScrollBar();
        bar->setValue(position < 0 ? bar->maximum() : position);
        following_ = bar->value() + 16 >= bar->maximum();
    });
}

void Transcript::display(const QString& id, const QVector<loom_ai::ports::SessionTurn>& turns, bool archived)
{
    const bool changed = session_ != id;
    if (changed) {
        if (directory_) directory_->reject();
        positions_[session_] = following_ ? -1 : verticalScrollBar()->value();
        session_ = id;
        selection_ = -1;
    }
    int keep = 0;
    while (!changed && keep < turns.size() && keep < rows_.size() && rows_[keep]->run == turns[keep].runId) {
        rows_[keep]->refresh(turns[keep]);
        ++keep;
    }
    while (rows_.size() > keep) delete rows_.takeLast();
    for (int i = keep; i < turns.size(); ++i) {
        auto* row = new Turn(this, turns[i]);
        rows_.append(row);
        layout_->insertWidget(i + 1, row);
    }
    if (archived) {
        for (auto* row : rows_) {
            row->approval->hide();
            if (row->checklist) row->checklist->setEnabled(false);
        }
    }
    if (changed) restore(positions_.value(id, -1));
    else if (following_) restore(-1);
}

void Transcript::findNext(const QString& query)
{
    if (query.isEmpty()) return;
    if (query_ != query) { query_ = query; selection_ = -1; }
    const int count = rows_.size() * 2;
    for (int i = 0; i < count; ++i) {
        selection_ = (selection_ + 1) % count;
        auto* row = rows_[selection_ / 2];
        if (selection_ % 2 && row->complete && row->checklist) {
            const auto at = row->checklist->plainText().indexOf(query, 0, Qt::CaseInsensitive);
            if (at < 0) continue;
            ++scrollRevision_;
            row->checklist->highlight(at, query.size());
            ensureWidgetVisible(row->checklist, 0, 8);
            return;
        }
        auto* text = selection_ % 2 == 0 ? row->prompt : row->reply;
        if ((selection_ % 2 == 0 || row->complete) && text->highlight(query)) {
            ++scrollRevision_;
            ensureWidgetVisible(text, 0, 8);
            text->setFocus(Qt::ShortcutFocusReason);
            return;
        }
    }
}

bool Transcript::revealMessage(const QString& session, const QString& run, bool answer, const QString& query,
                               bool simplifyWhitespace)
{
    if (session != session_ || run.isEmpty()) return false;
    for (auto* row : rows_) {
        if (row->run != run || (answer && (!row->complete || row->raw.isEmpty()))) continue;
        QWidget* target = nullptr;
        int offset = 0;
        if (answer && row->checklist) {
            target = row->checklist;
            const auto plain = row->checklist->plainText();
            const auto [at, length] = simplifyWhitespace ? historyMatch(plain, query)
                : qMakePair(plain.indexOf(query, 0, Qt::CaseInsensitive), query.size());
            if (at >= 0 && length) offset = row->checklist->highlight(at, length);
        } else {
            auto* text = answer ? row->reply : row->prompt;
            target = text;
            text->setFocus(Qt::ShortcutFocusReason);
            if (!query.isEmpty() && (simplifyWhitespace ? text->highlightHistory(query) : text->highlight(query)))
                offset = text->cursorRect().top();
        }
        // Selection can mount a completely new transcript. Supersede its queued
        // scroll restore and let the document and checklist finish layout.
        following_ = false;
        const auto revision = ++scrollRevision_;
        QTimer::singleShot(0, this, [this, guard = QPointer<QWidget>(target), offset, revision] {
            if (guard && scrollRevision_ == revision)
                ensureVisible(0, guard->mapTo(widget(), QPoint(0, offset)).y(), 0, 40);
        });
        return true;
    }
    return false;
}

QDialog* Transcript::previewReport(const QString& session, const QString& run, QWidget* owner)
{
    if (session.isEmpty() || session_ != session) return nullptr;
    for (auto* row : rows_) if (row->run == run) return row->showReport(owner);
    return nullptr;
}

void Transcript::closeReports()
{
    for (auto* row : rows_) if (row->preview) row->preview->reject();
}

void Transcript::navigate(const QString& query)
{
    if (directory_) { directory_->raise(); directory_->activateWindow(); return; }
    auto* dialog = new QDialog(this);
    directory_ = dialog;
    dialog->setObjectName("LoomAiMessageDirectory");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("目录与查找"));
    dialog->resize(470, 390);
    auto* stack = new QVBoxLayout(dialog);
    auto* search = new QLineEdit(dialog);
    search->setObjectName("LoomAiFindText");
    search->setPlaceholderText(tr("查找本会话的提问和回答"));
    search->setClearButtonEnabled(true);
    search->setText(query);
    stack->addWidget(search);
    auto* results = new QListWidget(dialog);
    results->setObjectName("LoomAiMessageList");
    results->setWordWrap(true);
    results->setSpacing(5);
    stack->addWidget(results);
    auto populate = [this, results, search] {
        results->clear();
        const auto term = search->text().trimmed();
        for (auto* row : rows_) {
            for (auto* message : {row->prompt, row->reply}) {
                const bool answer = message == row->reply;
                if (answer && !row->complete) continue;
                const auto text = answer && row->checklist ? row->checklist->plainText() : message->toPlainText();
                const int match = text.indexOf(term, 0, Qt::CaseInsensitive);
                if (match < 0 || text.isEmpty()) continue;
                auto label = text.mid(qMax(0, match - 30), 105).simplified();
                if (match > 30) label.prepend("…");
                auto* item = new QListWidgetItem((answer ? tr("助手") : tr("你")) + "  ·  " + label, results);
                item->setData(Qt::UserRole, row->run);
                item->setData(Qt::UserRole + 1, answer);
            }
        }
        if (results->count()) results->setCurrentRow(0);
    };
    connect(search, &QLineEdit::textChanged, dialog, populate);
    populate();
    auto activate = [this, search, results, dialog] {
        auto* item = results->currentItem();
        if (!item) return;
        const auto run = item->data(Qt::UserRole).toString();
        const bool answer = item->data(Qt::UserRole + 1).toBool();
        const auto term = search->text().trimmed();
        dialog->accept();
        revealMessage(session_, run, answer, term, false);
    };
    connect(results, &QListWidget::itemActivated, dialog, activate);
    connect(search, &QLineEdit::returnPressed, dialog, activate);
    dialog->open();
}
} // namespace loom::chat
