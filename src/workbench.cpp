/** @file workbench.cpp
 * @brief 连接会话、工具、输入框与工作台页面的生命周期。
 */
#include "workbench.hpp"
#include "files.hpp"
#include "composer_menu.hpp"
#include "composer_controls.hpp"
#include "materials.hpp"
#include "usage_meter.hpp"
#include <QPainter>
#include "model_settings.hpp"
#include "presentation.hpp"
#include "sidebar.hpp"
#include "summary.hpp"
#include "transcript.hpp"
#include "user_question_card.hpp"

#include <QAbstractTextDocumentLayout>
#include <QDynamicPropertyChangeEvent>
#include <QFrame>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTimer>
#include <QUuid>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
class Editor final : public QPlainTextEdit {
public:
    Editor(QWidget* owner, std::function<void()> submit) : QPlainTextEdit(owner), submit_(std::move(submit))
    {
        setObjectName("LoomAiComposer");
        setAccessibleName(tr("输入消息"));
        setPlaceholderText(tr("想聊点什么？"));
        setFrameShape(QFrame::NoFrame);
        setTabChangesFocus(true);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        auto updateHeight = [this] {
            const int height = int(document()->size().height() * fontMetrics().lineSpacing() + 12);
            setFixedHeight(qBound(53, height, 130));
        };
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this, updateHeight);
        updateHeight();
    }
protected:
    void inputMethodEvent(QInputMethodEvent* event) override
    {
        composing_ = !event->preeditString().isEmpty();
        setProperty("composing", composing_);
        QPlainTextEdit::inputMethodEvent(event);
    }
    void keyPressEvent(QKeyEvent* event) override
    {
        if (!composing_ && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
            && !(event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
            if (!event->isAutoRepeat()) submit_();
            event->accept();
            return;
        }
        QPlainTextEdit::keyPressEvent(event);
    }
private:
    std::function<void()> submit_;
    bool composing_ = false;
};
} // namespace

Workbench::Workbench(Sessions sessions, Models models, Summaries summaries, Scheduler scheduler,
                     std::shared_ptr<ComposerDrafts> drafts)
    : sessions_(std::move(sessions)), models_(std::move(models)), summaries_(std::move(summaries)),
      scheduler_(std::move(scheduler)), drafts_(std::move(drafts)), submitting_(drafts_->submitting)
{
    drafts_->mounted = this;
    setObjectName("LoomAiStartConversation");
    setAccessibleName(tr("会话"));
    setAutoFillBackground(false);
    setProperty("PluginRuntimeStartPageFooter", 24);
    setProperty("PluginRuntimeStartPageOverview", true);
    glass_ = new GlassMap(this);
    usage_ = new UsageMeter(this);
    conversation_ = new QWidget(this);
    auto* stack = new QVBoxLayout(conversation_);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setSpacing(9);
    stack->setSizeConstraint(QLayout::SetNoConstraint);
    transcript_ = new Transcript(conversation_, *glass_, [this](QString session, QString run) {
        command({ports::SessionAction::Branch, session, run});
    }, [this](QString run, QString action, bool allow, bool retain) { decide(run, action, allow, retain); },
       [this](const QString& run) { openSearch(run); },
       [this](QString run, QString step, bool checked) { checkStep(run, step, checked); },
       [this](QString run, QString type) { openResource(run, type); });
    stack->addWidget(transcript_, 1);
    column_ = new QWidget(conversation_);
    stack->addWidget(column_, 0, Qt::AlignLeft);
    auto* column = new QVBoxLayout(column_);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(9);
    column->setSizeConstraint(QLayout::SetNoConstraint);
    error_ = new QLabel(column_);
    error_->setObjectName("LoomAiError");
    error_->setWordWrap(true);
    error_->setTextFormat(Qt::PlainText);
    error_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    error_->hide();
    column->addWidget(error_);
    questions_ = new UserQuestionCard(column_);
    questions_->submitted = [this](const QString& run, const ports::UserQuestionSubmission& answer) {
        answerQuestion(run, answer.batchSha256, answer);
    };
    questions_->cancelled = [this](const QString& run, const QByteArray& digest) {
        answerQuestion(run, digest, {});
    };
    column->addWidget(questions_);
    sidebar_ = new Sidebar(this, [this](ports::SessionCommand input) { command(std::move(input)); },
                           [this](QMenu* menu) { addSessionSettings(menu); });
    sidebar_->hide();
    // 收起时只更新侧栏外框和会话数据，内部布局从首次展开开始工作。
    sidebar_->layout()->setEnabled(false);
    glass_->watch(sidebar_, GlassMap::Surface::Sidebar);
    glass_->watch(questions_);
    buildComposer();
    column->addWidget(composer_);
    conversation_->installEventFilter(this);
    column_->installEventFilter(this);
    composer_->installEventFilter(this);
    toggle_ = iconButton(this, "LoomAiSessionsToggle", tr("展开会话侧栏"), Glyph::Expand);
    toggle_->setFixedSize(32, 32);
    toggle_->setCheckable(true);
    toggle_->setFocusPolicy(Qt::TabFocus);
    connect(toggle_, &QPushButton::clicked, this, [this] { setSidebar(!open_); });
    files_ = std::make_unique<Files>(this);
    directory_ = iconButton(this, "LoomAiDirectory", tr("目录与查找 (Ctrl+F)"), Glyph::Search);
    connect(directory_, &QPushButton::clicked, this, &Workbench::navigate);
    directory_->hide();
    scopeSearch_ = new QPushButton(tr("在此查找"), this);
    scopeSearch_->setObjectName("LoomAiSearchInDirectory");
    scopeSearch_->setProperty("inlineAction", true);
    scopeSearch_->setCursor(Qt::PointingHandCursor);
    scopeSearch_->setFixedSize(80, 28);
    scopeSearch_->setToolTip(tr("由 Agent 查找此工作区的所选目录"));
    scopeSearch_->hide();
    connect(scopeSearch_, &QPushButton::clicked, this, &Workbench::prepareSearch);
    goalButton_ = new QPushButton(this);
    goalButton_->setObjectName("LoomAiGoal");
    goalButton_->setProperty("inlineAction", true);
    goalButton_->setCursor(Qt::PointingHandCursor);
    goalButton_->setFixedHeight(28);
    goalButton_->hide();
    connect(goalButton_, &QPushButton::clicked, this, &Workbench::openGoal);
    buildResults();
    slide_ = new QVariantAnimation(this);
    slide_->setDuration(380);
    QEasingCurve ease(QEasingCurve::BezierSpline);
    ease.addCubicBezierSegment({.24, .73}, {.25, 1.}, {1., 1.});
    slide_->setEasingCurve(ease);
    connect(slide_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        if (reduceMotion(this)) {
            slide_->stop();
            progress_ = open_ ? 1. : 0.;
        } else progress_ = value.toReal();
        layoutContent();
    });

    auto shortcut = [this](QKeySequence key, auto action) {
        auto* command = new QShortcut(key, this);
        command->setContext(Qt::WidgetWithChildrenShortcut);
        connect(command, &QShortcut::activated, this, action);
    };
    shortcut(QKeySequence::New, [this] { sidebar_->createSession(); });
    shortcut(QKeySequence(Qt::CTRL | Qt::Key_K), [this] { setSidebar(true, false); sidebar_->focusSearch(); });
    shortcut(QKeySequence::Find, [this] { navigate(); });
    setFocusProxy(editor_);
    applyTheme();
    refreshModel();
    const auto connected = sessions_.withService([this](ports::SessionPort& service) {
        subscription_ = service.subscribe([view = QPointer<Workbench>(this)](const ports::SessionSnapshot& snapshot) {
            if (view) view->render(snapshot);
        });
    });
    if (!connected.hasValue()) subscription_.reset();
    const auto watching = summaries_.withService([this](ports::SessionSummaryPort& service) {
        summarySubscription_ = service.watch([view = QPointer<Workbench>(this)](const ports::SummarySnapshot& state) {
            if (!view) return;
            if (view->summaryState_.available != state.available) view->invalidateAutoCompaction();
            const bool direct = bool(view->directAdmission_);
            if (!state.available || state.sessionId != view->selected_) view->directAdmission_.reset();
            view->summaryState_ = state;
            if (view->summary_) view->summary_->render(state);
            if (direct) view->updateActions();
        });
    });
    if (!watching.hasValue()) summarySubscription_.reset();
    updateActions();
}

Workbench::~Workbench()
{
    if (drafts_->mounted == this) {
        drafts_->mounted.clear();
        if (revision_) saveDraft(draftKey());
    }
    watchAppearance(false);
    controls_->dismiss();
    closeResults();
    revokeFileReview();
    closeFileReview();
    invalidateDirectories();
    closeMaterialPreview();
    invalidateAutoCompaction();
    resetRetry();
    goalSubscription_.reset();
    summarySubscription_.reset();
    detailsSubscription_.reset();
    questionHistorySubscription_.reset();
    workflowsSubscription_.reset();
    subscription_.reset();
    files_->detach();
    delete controls_;
    delete glass_;
    delete completions_;
}

void Workbench::buildComposer()
{
    composer_ = new ComposerCard(column_);
    glass_->watch(composer_);
    auto* stack = new QVBoxLayout(composer_);
    stack->setContentsMargins(10, 9, 10, 8);
    stack->setSpacing(2);
    attachment_ = new QPushButton(composer_);
    attachment_->setObjectName("LoomAiRemoveAttachment");
    attachment_->setProperty("inlineAction", true);
    attachment_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    attachment_->setFixedHeight(28);
    attachment_->setCursor(Qt::PointingHandCursor);
    attachment_->hide();
    connect(attachment_, &QPushButton::clicked, this, [this] {
        if (ports::isWorkspaceSearchSkillPreset(preset_)) setAgent(true);
        clearAttachment();
    });
    stack->addWidget(attachment_);
    skillScope_ = new QLabel(composer_);
    skillScope_->setObjectName("LoomAiSkillScope");
    skillScope_->setTextFormat(Qt::PlainText);
    skillScope_->setWordWrap(true);
    skillScope_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    skillScope_->hide();
    stack->addWidget(skillScope_);
    skillChoices_ = new QPushButton(tr("可选技能版本"), composer_);
    skillChoices_->setObjectName("LoomAiShowSkillVersions");
    skillChoices_->setProperty("inlineAction", true);
    skillChoices_->setCheckable(true);
    skillChoices_->hide();
    stack->addWidget(skillChoices_, 0, Qt::AlignLeft);
    skillVersions_ = new QPlainTextEdit(composer_);
    skillVersions_->setObjectName("LoomAiSkillVersions");
    skillVersions_->setAccessibleName(skillChoices_->text());
    skillVersions_->setReadOnly(true);
    skillVersions_->setFixedHeight(76);
    skillVersions_->hide();
    stack->addWidget(skillVersions_);
    connect(skillChoices_, &QPushButton::toggled, skillVersions_, &QWidget::setVisible);
    editor_ = new Editor(composer_, [this] { send(); });
    installDirectoryTracking();
    installCompletions(stack);
    stack->addWidget(editor_);
    buildFileReview(stack);
    connect(editor_, &QPlainTextEdit::textChanged, this, [this] { updateActions(); });

    auto* add = iconButton(composer_, "LoomAiMore", tr("更多对话操作"), Glyph::Add);
    connect(add, &QPushButton::clicked, this, [this, add] {
        controls_->dismiss();
        showActions(add);
    });
    controls_ = new ComposerControls(*this, add, stack);
}

void Workbench::paintEvent(QPaintEvent* event)
{
    QWidget::paintEvent(event);
    QPainter painter(this);
    glass_->shadows(painter, dark_.value_or(false));
}

/** @brief 只从实际发生变化的承载页或窗口获取外观，布局变动沿用输入区定位。 */
bool Workbench::eventFilter(QObject* watched, QEvent* event)
{
    const auto type = event->type();
    if ((watched == themeSurface_ && type == QEvent::PaletteChange) ||
        (watched == appearanceHost_ && type == QEvent::DynamicPropertyChange &&
         static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "PluginRuntimeReducedTransparency"))
        applyTheme();
    if ((watched == composer_ || watched == column_ || watched == conversation_) &&
        (type == QEvent::Show || type == QEvent::Move || type == QEvent::Resize || type == QEvent::LayoutRequest) &&
        composer_->isVisible()) {
        // 输入框换行和附件也会挤压阅读区域，隐藏时保留上次实际显示的位置。
        setProperty("PluginRuntimeStartPageReadingBottom", composer_->mapTo(this, QPoint()).y());
        controls_->position();
    }
    return QWidget::eventFilter(watched, event);
}

void Workbench::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    layoutContent();
}

void Workbench::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    watchAppearance(true);
    applyTheme();
    layoutContent();
    refreshModel();
    revealComposer(composer_);
}

void Workbench::hideEvent(QHideEvent* event)
{
    watchAppearance(false);
    slide_->stop();
    progress_ = open_ ? 1. : 0.;
    composer_->setGraphicsEffect(nullptr);
    controls_->dismiss();
    closeResults();
    revokeFileReview();
    closeFileReview();
    invalidateDirectories();
    closeMaterialPreview();
    invalidateAutoCompaction();
    if (approval_ && (retryApproval_ || ports::isWorkspaceSearchSkillPreset(preset_))) approval_->reject();
    QWidget::hideEvent(event);
}

void Workbench::watchAppearance(bool visible)
{
    if (themeSurface_ && themeSurface_ != appearanceHost_) themeSurface_->removeEventFilter(this);
    if (appearanceHost_) appearanceHost_->removeEventFilter(this);
    appearanceHost_ = visible ? window() : nullptr;
    themeSurface_ = visible ? (parentWidget() ? parentWidget() : this) : nullptr;
    if (appearanceHost_) appearanceHost_->installEventFilter(this);
    if (themeSurface_ && themeSurface_ != appearanceHost_) themeSurface_->installEventFilter(this);
}

void Workbench::applyTheme()
{
    const auto surface = themeSurface_ ? themeSurface_->palette() : palette();
    const bool dark = surface.color(QPalette::Window).lightness() < 128;
    const bool solid = window()->property("PluginRuntimeReducedTransparency").toBool();
    if (dark_ && *dark_ == dark && glass_->solid() == solid) return;
    dark_ = dark;
    glass_->setSolid(solid);
    if (solid) composer_->setGraphicsEffect(nullptr);
    setProperty("loomAiDark", dark);
    setStyleSheet(sheet(dark, solid));
}

void Workbench::layoutContent()
{
    int right = files_->arrange(width(), height());
    if (deliverablesDialog_) {
        const int pane = qMax(1, qMin(320, width() - 18));
        right = pane + 9;
        deliverablesDialog_->setGeometry(width() - right, 45, pane, qMax(1, height() - 83));
    }
    directory_->move(width() - directory_->width() - (width() <= 580 ? 7 : 11) - 70, 8);
    scopeSearch_->move(directory_->x() - scopeSearch_->width() - 4, 11);
    scopeSearch_->setVisible(files_->open() && canSearch());
    if (right && width() < 920 && open_) { setSidebar(false, false); return; }
    const bool narrow = width() <= 580;
    const int gutter = narrow ? 7 : 11;
    const int panel = qMin(qMax(width() - 112, 1), qBound(142, width() * 37 / 100, 224));
    const int occupied = qRound(panel * progress_);
    sidebar_->setGeometry(occupied - panel, 0, panel, qMax(1, height() - (narrow ? 37 : 34)));
    sidebar_->setAttribute(Qt::WA_TransparentForMouseEvents, !open_);
    sidebar_->setVisible(occupied > 0);
    toggle_->move(gutter + qRound(progress_ * qMax(0, panel - (narrow ? 40 : 42) - gutter)), 7);
    const int inset = width() <= 760 ? 8 : 12;
    usage_->setGeometry(inset, height() - 24, qMax(0, width() / 2 - 32 - inset), 24);
    toggle_->raise();
    updateGoalButton();
    const int margin = narrow ? 10 : 20;
    const int left = occupied + qRound(margin + (12 - margin) * progress_);
    // 侧栏先占用居中列左侧的留白，碰到列边缘才平移，右侧余量用尽后才收窄。
    const int lane = width() - right;
    const int span = qBound(1, lane - left - margin, 590);
    const QRect reading(qMax(left, (lane - span) / 2), 43, span, qMax(1, height() - 77));
    const bool showColumn = !right || width() >= 655;
    conversation_->setVisible(!childPage_ && showColumn);
    // 只提供可见区域，窄窗口的绳结可避让侧板。工作中的流体始终使用整幅画布。
    setProperty("PluginRuntimeStartPageReadingArea", QRect(occupied, 0, qMax(0, lane - occupied), height()));
    controls_->arrange(span);
    // 滚动条使用列外的右边距，长对话和短对话始终与输入框两端对齐。
    column_->setFixedWidth(span);
    transcript_->widget()->setFixedWidth(span);
    const int scrollSpace = qMin(margin - 1, transcript_->verticalScrollBar()->sizeHint().width() + 4);
    conversation_->setGeometry(reading.adjusted(0, 0, scrollSpace, 0));
    if (childPage_) {
        childPage_->setGeometry(reading);
        childPage_->setVisible(showColumn);
    }
    updateAttachment();
}

void Workbench::setSidebar(bool open, bool animate)
{
    if (open) sidebar_->layout()->setEnabled(true);
    if (open && width() < 920) {
        files_->hidePanel();
        if (deliverablesDialog_) deliverablesDialog_->reject();
    }
    slide_->stop();
    open_ = open;
    toggle_->setChecked(open);
    setGlyph(toggle_, open ? Glyph::Collapse : Glyph::Expand, open ? tr("收起会话侧栏") : tr("展开会话侧栏"));
    const qreal target = open ? 1.0 : 0.0;
    if (!animate || reduceMotion(this) || qFuzzyCompare(progress_, target)) {
        progress_ = target;
        layoutContent();
        return;
    }
    const QSignalBlocker block(slide_);
    slide_->setDuration(qMax(1, qRound(380 * qAbs(target - progress_))));
    slide_->setStartValue(progress_);
    slide_->setEndValue(target);
    slide_->setCurrentTime(0);
    slide_->start();
}

void Workbench::navigate()
{
    if (childPage_) childPage_->reject();
    if (turns_.isEmpty()) { setSidebar(true, false); sidebar_->focusSearch(); return; }
    files_->hidePanel();
    transcript_->navigate(sidebar_->query());
}

bool Workbench::routeCurrent(const ports::ModelRoute& reviewed) const
{
    ports::ModelRoute latest;
    const auto result = models_.withService([&](ports::ModelSettingsPort& service) { latest = service.current(); });
    return result.hasValue() && latest.revision == reviewed.revision && latest.model == reviewed.model &&
           latest.endpoint == reviewed.endpoint && latest.imageInputEnabled == reviewed.imageInputEnabled;
}

void Workbench::refreshModel(bool saved)
{
    const auto revision = route_.revision;
    const auto read = models_.withService([this](ports::ModelSettingsPort& service) { route_ = service.current(); });
    if (!read.hasValue()) showError(QString::fromStdString(read.error().message));
    if (saved || revision != route_.revision) {
        controls_->resetChoices();
        invalidateAutoCompaction();
        // Observe every saved revision now, even if the settings menu never opens.
        if (read.hasValue()) autoCompactionState(route_);
    }
    if (image_ && !route_.imageInputEnabled) clearAttachment();
    if (readDraft_ && !readDraftValid()) invalidateReadArtifact();
    if (questions_->currentQuestion()) updateQuestions();
    updateRetries();
    layoutContent();
}

void Workbench::bindModelCatalog(ModelCatalog source)
{
    controls_->resetChoices();
    modelCatalog_ = std::move(source);
    if (settings_) settings_->bindCatalog(modelCatalog_);
}

void Workbench::openSettings()
{
    if (settings_) { settings_->raise(); settings_->activateWindow(); return; }
    refreshModel();
    auto* dialog = new ModelSettings(this, models_, scheduler_, route_, modelCatalog_);
    settings_ = dialog;
    connect(dialog, &QDialog::accepted, this, [this] {
        showError({});
        refreshModel(true);
        editor_->setFocus();
    });
    dialog->open();
}

bool Workbench::openSummary()
{
    if (!summaryState_.available && summaryState_.activeText.isEmpty()) {
        showError(tr("请先启用压缩插件。"));
        return false;
    }
    if (selected_.isEmpty() || selected_ != summaryState_.sessionId || archived_ || !activeRun_.isEmpty() || submitting_) {
        showError(tr("请在已有会话完成问答后打开摘要。"));
        return false;
    }
    showError({});
    if (summary_) { summary_->raise(); summary_->activateWindow(); return true; }
    refreshModel();
    summary_ = new SummaryDialog(this, summaries_, scheduler_, route_, turns_, summaryState_);
    summary_->open();
    return true;
}

void Workbench::command(ports::SessionCommand input)
{
    using Action = ports::SessionAction;
    const auto action = input.action;
    const auto id = input.sessionId;
    if (submitting_ && action != Action::Search) return;
    if (action == Action::OpenHistory) invalidateAutoCompaction();
    if (action != Action::Search) showError({});
    sessions_.invoke([input = std::move(input)](ports::SessionPort& port) { return port.command(input); })
        .thenOn(scheduler_, [view = QPointer<Workbench>(this), book = std::weak_ptr(drafts_),
                            history = drafts_->historyId, action, id](const pr::Result<void>& result) {
            if (result.hasValue() && action == Action::OpenHistory) {
                // 详情快照可能先到。已经换库时，不再清除新库中刚输入的内容。
                if (auto drafts = book.lock(); drafts && (!history || drafts->historyId == history)) {
                    if (drafts->mounted) drafts->mounted->clearHistoryDrafts();
                    else drafts->saved.clear();
                }
                return;
            }
            if (!view) return;
            if (!result.hasValue()) { view->showError(QString::fromStdString(result.error().message)); return; }
            if (action == Action::Select && view->selected_ == id) {
                const auto query = view->sidebar_->query();
                if (query.isEmpty()) view->editor_->setFocus();
                else view->transcript_->findNext(query);
            }
        });
}

void Workbench::render(const ports::SessionSnapshot& snapshot)
{
    if (revision_ && snapshot.revision <= *revision_) return;
    const bool initial = !revision_;
    revision_ = snapshot.revision;
    const auto previous = selected_;
    const bool wasArchived = archived_;
    const auto key = draftKey();
    const bool scopeChanged = selected_ != snapshot.selectedId || workspace_ != snapshot.selectedWorkspaceId;
    // Session assigns the first turn its conversation before acknowledging the submit.
    // Preserve unsent text attachments only across that same admission.
    const bool firstSkill = submitting_ && selected_.isEmpty() && !snapshot.selectedId.isEmpty() &&
        workspace_ == snapshot.selectedWorkspaceId && (file_ || document_) && !excerpt_ &&
        agent_ && textSkill(preset_) && snapshot.turns.size() == 1 &&
        snapshot.turns.first().agent && snapshot.turns.first().presetId == preset_ &&
        snapshot.turns.first().prompt == editor_->toPlainText().trimmed();
    if (historyApproval_ != snapshot.historyApproval) {
        historyApproval_ = snapshot.historyApproval;
        if (approval_) {
            approval_->reject();
            if (!scopeChanged) showError(tr("会话历史已变化，请重新核对本轮消息。"));
        }
    }
    selected_ = snapshot.selectedId;
    workspace_ = snapshot.selectedWorkspaceId;
    if (scopeChanged) {
        directAdmission_.reset();
        closeResults();
        revokeFileReview();
        closeFileReview();
        invalidateDirectories();
        closeMaterialPreview();
        invalidateAutoCompaction();
        resetRetry();
        ++detailGeneration_;
        historyImageRun_.clear();
        if (detailDialog_) detailDialog_->reject();
        if (workflowDialog_) workflowDialog_->reject();
        if (workflowEditor_) workflowEditor_->reject();
        if (goalEditor_) goalEditor_->reject();
        if (reminderDialog_) reminderDialog_->reject();
        if (scheduleDialog_) scheduleDialog_->reject();
        if (!firstSkill) clearAttachment();
    }
    if (initial || scopeChanged) {
        if (!initial) saveDraft(key);
        auto draft = drafts_->saved.take(draftKey());
        editor_->setPlainText(draft.text);
        mentions_ = std::move(draft.mentions);
        highlightDirectories();
        editor_->moveCursor(QTextCursor::End);
        archived_ = false;
    }
    for (const auto& row : snapshot.sessions)
        if (row.id == selected_) { archived_ = row.archived; break; }
    if (archived_ != wasArchived) {
        directAdmission_.reset();
        closeResults();
        revokeFileReview();
        closeFileReview();
        invalidateDirectories();
        closeMaterialPreview();
    }
    if (archived_ && reminderDialog_) reminderDialog_->reject();
    if (archived_ && scheduleDialog_) scheduleDialog_->reject();
    activeRun_.clear();
    for (const auto& turn : snapshot.turns)
        if (turn.running) activeRun_ = turn.runId;
    if (summary_ && (previous != selected_ || !activeRun_.isEmpty() || archived_)) summary_->reject();
    turns_ = snapshot.turns;
    usage_->display(turns_);
    if (!validExcerpt()) {
        clearAttachment();
        showError(tr("引用的原回答已变化，请重新选择。"));
    }
    presets_ = snapshot.presets;
    questionAvailable_ = snapshot.questionAvailable;
    if (questionAvailable_) presets_.append({"user-question", tr("用户询问")});
    updateQuestions();
    if (!searchRun_.isEmpty() && (scopeChanged || !searchCurrent())) invalidateSearch();
    if (searchAvailable_ != snapshot.searchAvailable) {
        searchAvailable_ = snapshot.searchAvailable;
        if (!searchAvailable_ && search_ && approval_) approval_->reject();
    }
    directory_->setVisible(!turns_.isEmpty());
    const bool modeChange = agentAvailable_ != snapshot.agentAvailable;
    if (modeChange) {
        agentAvailable_ = snapshot.agentAvailable;
        if (agent_ && !agentAvailable_ && approval_) approval_->reject();
    }
    files_->render(snapshot);
    if (ports::isWorkspaceSearchSkillPreset(preset_) && !searchToolGeneration_.isEmpty() && !submitting_ &&
        (presetLabel().isEmpty() || searchToolGeneration() != searchToolGeneration_)) {
        searchToolGeneration_.clear();
        if (approval_) approval_->reject();
        showError(tr("检索技能或工具已变化，请重新选择技能版本。"));
    }
    sidebar_->render(snapshot);
    transcript_->display(selected_, snapshot.turns, archived_);
    updateFileReviewCards();
    updateMaterials();
    updateResources();
    updateReadArtifacts();
    updatePlanReview();
    updateRetries();
    if (!snapshot.error.isEmpty() || previous != selected_) showError(snapshot.error);
    updateActions();
    if (modeChange) {
        if (agent_ && !agentAvailable_) showError(tr("Agent 已停用。切换为直接问答后可继续发送。"));
        layoutContent();
    }
}

void Workbench::showError(const QString& reason)
{
    error_->setText(reason);
    error_->setVisible(!reason.isEmpty());
}

void Workbench::openSubmissionApproval(QDialog* dialog)
{
    approval_ = dialog;
    // 业务回调先处理接受、拒绝或失效，再投影提交结果，避免中途闪回空闲。
    connect(dialog, &QDialog::finished, this, &Workbench::updateStartPageActivity);
    dialog->open();
    updateStartPageActivity();
}

QString Workbench::startPageActivity() const
{
    if (archived_) return QStringLiteral("idle");
    if (approval_ || questions_->currentQuestion()) return QStringLiteral("approval");
    if (!activeRun_.isEmpty()) {
        const auto active = std::find_if(turns_.crbegin(), turns_.crend(), [this](const auto& turn) {
            return turn.runId == activeRun_;
        });
        if (active != turns_.crend() && !active->cancelled && active->error.isEmpty())
            return hasLiveApproval(*active) ? QStringLiteral("approval") : QStringLiteral("work");
    }
    if (submitting_ && *submitting_ == draftKey()) return QStringLiteral("work");
    if (const auto* review = displayedPlanReview(); review && review->available) {
        using State = ports::PlanReviewState;
        if (review->state == State::Pending || review->state == State::Decided) {
            if (review->busy || !reviewPending_.isEmpty()) return QStringLiteral("work");
            if (review->mayDecide) return QStringLiteral("approval");
        }
    }
    return QStringLiteral("idle");
}

void Workbench::updateStartPageActivity()
{
    setProperty("PluginRuntimeStartPageActivity", startPageActivity());
}

void Workbench::updateActions()
{
    const bool running = !activeRun_.isEmpty();
    const bool verifying = !running && pendingScope_.has_value();
    const bool compressing = preparingDirectSummary();
    refreshFileReview();
    send_->setVisible(!running && !verifying && !compressing);
    const auto presetLabelText = presetLabel();
    const bool validMode = updateSkillScope(presetLabelText) &&
        (!agent_ || (agentAvailable_ && (preset_.isEmpty() || !presetLabelText.isEmpty())));
    send_->setEnabled(subscription_ && !submitting_ && !archived_ && validMode && !questions_->ownsComposer() &&
                      (!search_ || canSearch()) && !editor_->toPlainText().trimmed().isEmpty());
    // A press that started during preparation must never stop the newly accepted run.
    if (stop_->property("automaticSummary").toBool() != compressing) {
        stop_->setDown(false);
        stop_->setProperty("automaticSummary", compressing);
    }
    stop_->setVisible(running || verifying || compressing);
    stop_->setEnabled(compressing ? !directAdmission_->stopping :
                      verifying ? !pendingScope_->token().isCancellationRequested() : !stopping_ && running);
    stop_->setToolTip(compressing ? tr("停止自动压缩并保留草稿") : !verifying ? tr("停止生成") :
                      reviewChoice_ ? tr("取消本轮校验并保留草稿") : tr("取消目录校验并保留草稿"));
    stop_->setAccessibleName(stop_->toolTip());
    model_->setEnabled(!submitting_);
    mode_->setVisible(agentAvailable_ || agent_);
    mode_->setEnabled(!submitting_ && !image_ && !readDraft_);
    mode_->setChecked(agent_);
    const auto label = !agent_ ? tr("直接问答") : !validMode ? tr("改为问答") : preset_.isEmpty() ? tr("Agent") : presetLabelText;
    controls_->updateMode(label);
    mode_->setToolTip(readDraft_ ? tr("原文节录仅支持直接问答") :
                      image_ ? tr("图片输入仅支持直接问答") : agent_ ? tr("%1 · 切换为直接问答").arg(label.toHtmlEscaped()) :
                      tr("切换为 Agent 模式"));
    mode_->setAccessibleName(mode_->toolTip());
    controls_->arrange(column_->width());
    attachment_->setEnabled(!submitting_);
    questions_->setEnabled(questionPending_.isEmpty() && !submitting_);
    scopeSearch_->setVisible(files_->open() && canSearch());
    updateGoalButton();
    editor_->setReadOnly(submitting_ || archived_);
    completions_->setDirectoriesAvailable(canCompleteDirectory());
    editor_->setPlaceholderText(archived_ ? tr("恢复归档后可继续对话") :
        preset_ == "material-workflow" && !file_ && !document_ ? tr("添加一份资料，再输入摘要指令") : tr("想聊点什么？"));
    updateStartPageActivity();
}

/** @brief 草稿不持有控件、文件内容或发送许可。空输入无需保留。 */
void Workbench::saveDraft(const ComposerDrafts::Key& key)
{
    const auto text = editor_->toPlainText();
    if (text.isEmpty()) drafts_->saved.remove(key);
    else drafts_->saved.insert(key, {text, std::move(mentions_)});
}

/** @brief 成功切换历史库后撤回旧目录中尚未发送的内容。 */
void Workbench::clearHistoryDrafts()
{
    drafts_->saved.clear();
    sidebar_->resetCatalog();
    questions_->clearDrafts();
    editor_->clear();
    clearAttachment();
}

void Workbench::setAgent(bool enabled)
{
    if (submitting_ || approval_ || (enabled && (!agentAvailable_ || image_ || readDraft_))) return;
    if (!enabled && search_) clearAttachment();
    preset_.clear();
    searchToolGeneration_.clear();
    agent_ = enabled;
    showError({});
    updateActions();
    layoutContent();
}

void Workbench::decide(QString run, QString action, bool allow, bool retain)
{
    if (archived_) return;
    for (const auto& turn : turns_) {
        if (turn.runId != run || turn.pendingActionId != action || !hasLiveApproval(turn)) continue;
        if (retain && (!allow || !mayRetain(run, action))) {
            showError(tr("保留原文的条件已变化，请重新核对本次审批。"));
            updateReadArtifacts();
            transcript_->retryDecision(run, action);
            return;
        }
        const auto task = retain ?
            readArtifacts_->invoke([run, action](ports::ReadArtifactSessionPort& port) { return port.approveAndRetain(run, action); }) :
            sessions_.invoke([run, action, allow](ports::SessionPort& port) { return port.answer(run, action, allow); });
        task.thenOn(scheduler_, [view = QPointer<Workbench>(this), session = selected_, run, action](const pr::Result<void>& result) {
                if (!view || result.hasValue() || view->selected_ != session) return;
                view->showError(QString::fromStdString(result.error().message));
                view->transcript_->retryDecision(run, action);
            });
        return;
    }
}

void Workbench::send()
{
    if (!send_->isEnabled() || !activeRun_.isEmpty() || approval_) return;
    if (runExactCommand(editor_->toPlainText().trimmed())) return;
    if (!validateFileReview()) return;
    if (!validateDirectories()) return;
    if (preset_ == "material-workflow" && !file_ && !document_) {
        showError(tr("请先添加一个 UTF-8 文档或工作区文件。"));
        return;
    }
    if (route_.model.trimmed().isEmpty() || route_.endpoint.trimmed().isEmpty()) { openSettings(); return; }
    ports::SubmitIntent intent{selected_, QUuid::createUuid().toString(QUuid::WithoutBraces),
                               editor_->toPlainText().trimmed(), route_, workspace_};
    intent.agent = agent_;
    intent.presetId = preset_;
    if (textSkill(preset_)) {
        if (!agent_ || image_ || readDraft_ || search_) return;
        intent.currentOnly = true;
        submit(std::move(intent));
        return;
    }
    intent.file = file_;
    intent.image = image_;
    intent.search = search_;
    intent.document = document_;
    // A quoted excerpt authorizes only the chosen selection. The source
    // answer must not also reach the model via an implicit history prefix.
    const bool usesHistory = preset_.isEmpty() || preset_ == "plan" || preset_ == "plan-review" ||
                             preset_ == "analysis" || preset_ == "user-question";
    intent.currentOnly = excerpt_.has_value() || readDraft_.has_value() || search_.has_value() || !usesHistory;
    if (!intent.currentOnly) intent.historyApproval = historyApproval_;
    if (file_ || image_ || search_ || document_ || readDraft_ || !intent.historyApproval.isEmpty()) approveScope(std::move(intent));
    else submit(std::move(intent));
}

void Workbench::submit(ports::SubmitIntent intent, QString generation)
{
    if (!validateFileReview()) return;
    if (!validateDirectories()) return;
    if (readDraft_ && !readDraftValid()) { invalidateReadArtifact(); return; }
    const bool skill = ports::isWorkspaceSearchSkillPreset(intent.presetId);
    if (skill && !currentSearchSkill(intent, generation)) {
        showError(tr("检索技能、工具或目录已变化，请重新选择技能版本。"));
        return;
    }
    const auto directories = submittedDirectories();
    const auto review = reviewChoice_;
    if (review || !directories.isEmpty()) pendingScope_.emplace();
    const auto origin = draftKey();
    submitting_ = origin;
    showError({});
    updateActions();
    const bool read = readDraft_.has_value();
    const bool keepDraft = textSkill(intent.presetId);
    if (!pendingScope_ && !intent.agent && !read && !intent.sessionId.isEmpty() &&
        intent.sessionId == summaryState_.sessionId && summaryState_.available && !summary_ && !summaryState_.busy)
        directAdmission_ = std::make_shared<DirectAdmission>(DirectAdmission{intent.sessionId});
    const auto direct = directAdmission_;
    const auto task = review ?
        workspaceReviews_->invoke([intent, grant = *review, directories, token = pendingScope_->token()](ports::WorkspaceReviewSessionPort& port) {
            return port.submitWithReview(intent, grant, directories, token);
        }) : pendingScope_ ?
        directoryReferences_->invoke([intent, directories, token = pendingScope_->token()](ports::DirectoryReferenceSessionPort& port) {
            return port.submitWithDirectories(intent, directories, token);
        }) : skill ?
        searchSkills_->invoke([intent, generation](ports::WorkspaceSearchSkillSessionPort& port) {
            return port.submitSkill(intent, generation);
        }) : read ?
        readArtifacts_->invoke([intent, selection = readDraft_->selection](ports::ReadArtifactSessionPort& port) {
            return port.submitReadExcerpt(intent, selection);
        }) : sessions_.invoke([intent, direct](ports::SessionPort& port) {
            auto admission = port.submit(intent);
            if (direct) direct->task = admission;
            return admission;
        });
    if (direct) updateActions();
    task.thenOn(scheduler_, [view = QPointer<Workbench>(this), book = std::weak_ptr(drafts_), origin,
                             read, skill, keepDraft, direct, reviewed = review.has_value()](const pr::Result<void>& result) {
            const auto drafts = book.lock();
            if (!drafts) return;
            drafts->submitting.reset();
            if (result.hasValue()) drafts->saved.remove(origin);
            // 回执可以晚于重挂。新窗口只结算原草稿，不继承旧窗口的操作和授权。
            const auto current = drafts->mounted;
            if (current && current->draftKey() == origin) {
                if (result.hasValue()) current->editor_->clear();
                else if (!view) current->showError(QString::fromStdString(result.error().message));
            }
            if (current && current != view) current->updateActions();
            if (!view) return;
            const bool scoped = view->pendingScope_.has_value();
            view->pendingScope_.reset();
            view->directAdmission_.reset();
            if (read && view->draftKey() == origin && view->readDraft_) view->clearAttachment();
            if (!result.hasValue()) {
                if (direct && direct->stopping && result.error().code == pr::ErrorCode::OperationCancelled) {
                    if (view->draftKey() == origin) view->showError(tr("已取消自动压缩，草稿已保留。"));
                } else if ((!scoped && !direct) || view->draftKey() == origin) {
                    view->showError(QString::fromStdString(result.error().message));
                }
            }
            else {
                if (reviewed) view->revokeFileReview();
                if (skill && ports::isWorkspaceSearchSkillPreset(view->preset_)) view->setAgent(true);
                if (!keepDraft && view->draftKey() == origin) view->clearAttachment();
            }
            view->updateActions();
        });
}

bool Workbench::preparingDirectSummary() const
{
    // Session serializes manual previews and direct admission. Check the actual
    // submission task, not just the later completion callback on the UI queue.
    return directAdmission_ && directAdmission_->task && !directAdmission_->task->isReady() &&
           submitting_ && activeRun_.isEmpty() && !summary_ && !archived_ &&
           summaryState_.available && summaryState_.busy && summaryState_.previewId.isEmpty() &&
           directAdmission_->session == selected_ && selected_ == summaryState_.sessionId;
}

void Workbench::cancelDirectSummary()
{
    const auto direct = directAdmission_;
    if (direct->stopping) return;
    direct->stopping = true;
    updateActions();
    const auto view = QPointer<Workbench>(this);
    summaries_.invoke([view, direct](ports::SessionSummaryPort& service) {
        if (!view || view->directAdmission_ != direct || !view->preparingDirectSummary())
            return pr::completedTask();
        return service.cancelPreview(direct->session);
    }).thenOn(scheduler_, [view, direct](const pr::Result<void>& status) {
        if (!view || view->directAdmission_ != direct || status.hasValue()) return;
        direct->stopping = false;
        view->showError(QString::fromStdString(status.error().message));
        view->updateActions();
    });
}

void Workbench::stop()
{
    if (preparingDirectSummary()) { cancelDirectSummary(); return; }
    if (activeRun_.isEmpty() && pendingScope_) {
        pendingScope_->requestCancel();
        revokeFileReview();
        updateActions();
        return;
    }
    if (activeRun_.isEmpty() || stopping_) return;
    stopping_ = true;
    updateActions();
    sessions_.invoke([run = activeRun_](ports::SessionPort& port) { return port.cancel(run); })
        .thenOn(scheduler_, [view = QPointer<Workbench>(this)](const pr::Result<void>& result) {
            if (!view) return;
            view->stopping_ = false;
            if (!result.hasValue()) view->showError(QString::fromStdString(result.error().message));
            view->updateActions();
        });
}
} // namespace loom::chat
