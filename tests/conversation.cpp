/** @file conversation.cpp
 * @brief 使用本地端口替身和离屏窗口验证会话交互及视图寿命。
 */
#include "workbench.hpp"
#include "files.hpp"
#include "connections.hpp"
#include "workspace_search_view.hpp"
#include "catalog_settings.hpp"
#include <plugin_runtime/kernel.hpp>
#include <plugin_runtime/qt/scheduler.hpp>

#include <QApplication>
#include <QBuffer>
#include <QComboBox>
#include <QCryptographicHash>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFileDialog>
#include <QFontDatabase>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QSlider>
#include <QTest>
#include <QTemporaryDir>
#include <QTimer>
#include <QTextBrowser>
#include <QTreeWidget>
#include <iostream>
#include <stdexcept>

using namespace loom::chat;
using namespace loom_ai::ports;

namespace {
#define CHECK(test) do { if (!(test)) throw std::runtime_error(#test); } while (false)
/** @brief 测试调度器将回执和后续布局分批投递。繁忙机器上一次绘制就可能用完整个 25 毫秒。 */
void wait()
{
    QTest::qWait(25);
    QEventLoop loop;
    for (int pass = 0; pass < 32 && loop.processEvents(QEventLoop::AllEvents); ++pass)
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

template<class T>
T* child(QObject& parent, const char* id)
{
    auto* object = parent.findChild<T*>(id);
    if (!object) throw std::runtime_error(id);
    return object;
}

struct ModelsStub final : ModelSettingsPort {
    ModelRoute route{"qwen35-4b", "http://127.0.0.1:8000/v1/chat/completions", false, true, 1};
    ModelRoute current() const override { return route; }
    pr::Task<void> save(ModelSettingsChange change) override
    {
        route = change.route;
        ++route.revision;
        return pr::completedTask();
    }
    int discoveries = 0;
    pr::Promise<QStringList> response;
    pr::CancellationToken request;
    pr::Task<QStringList> discover(QString, pr::CancellationToken cancel) override
    {
        ++discoveries;
        request = cancel;
        return response.task();
    }
};

struct Watch final : SessionSubscription {
    explicit Watch(std::function<void()> clear) : clear(std::move(clear)) {}
    ~Watch() override { clear(); }
    std::function<void()> clear;
};

struct SessionsStub final : SessionPort {
    SessionSnapshot state;
    std::function<void(const SessionSnapshot&)> observer;
    QVector<SubmitIntent> submissions;
    QVector<SessionCommand> commands;
    QString cancelRun;
    QString decisionRun, decisionId;
    int decisions = 0;
    bool approved = false;
    pr::Promise<void> acceptance;
    pr::Promise<void> searchReady;
    WorkspaceSearchArtifact artifact;
    int searchRequests = 0;
    QString stepId;
    bool stepChecked = false;
    QVector<UserQuestionSubmission> answers;

    std::unique_ptr<SessionSubscription> subscribe(std::function<void(const SessionSnapshot&)> handler) override
    {
        observer = std::move(handler);
        observer(state);
        return std::make_unique<Watch>([this] { observer = {}; });
    }
    void publish()
    {
        ++state.revision;
        if (observer) observer(state);
    }
    pr::Task<void> command(SessionCommand input) override
    {
        commands.push_back(input);
        if (input.action == SessionAction::Select) {
            state.selectedId = input.sessionId;
            state.turns.clear();
            publish();
        }
        return pr::completedTask();
    }
    pr::Task<void> submit(SubmitIntent input) override
    {
        submissions.push_back(std::move(input));
        return acceptance.task();
    }
    pr::Task<void> cancel(QString run) override
    {
        cancelRun = run;
        return pr::completedTask();
    }
    pr::Task<void> answer(QString run, QString action, bool allow) override
    {
        ++decisions;
        decisionRun = run;
        decisionId = action;
        approved = allow;
        return pr::completedTask();
    }
    pr::Task<void> openSearchArtifact(QString session, QString run,
                                       std::shared_ptr<WorkspaceSearchArtifact> out) override
    {
        CHECK(session == state.selectedId && run == "search");
        ++searchRequests;
        *out = artifact;
        return searchReady.task();
    }
    pr::Task<void> checkStep(QString, QString id, bool checked) override
    {
        stepId = id;
        stepChecked = checked;
        return pr::completedTask();
    }
    pr::Task<void> respond(UserQuestionBatch batch, UserQuestionSubmission answer, ModelRoute route) override
    {
        CHECK(batch.scope.conversationId == state.selectedId && !route.model.isEmpty());
        CHECK(!userQuestionSubmissionDigest(batch, answer).isEmpty());
        answers.append(answer);
        return pr::completedTask();
    }
};

struct SummariesStub final : SessionSummaryPort {
    SummarySnapshot state;
    std::function<void(const SummarySnapshot&)> observer;
    QString endRun, model;
    int discarded = 0;

    std::unique_ptr<SessionSubscription> watch(std::function<void(const SummarySnapshot&)> handler) override
    {
        observer = std::move(handler);
        observer(state);
        return std::make_unique<Watch>([this] { observer = {}; });
    }
    pr::Task<void> preview(QString id, QString end, ModelRoute route) override
    {
        CHECK(id == state.sessionId && state.available);
        endRun = end;
        model = route.model;
        state.previewId = "ticket-" + end;
        state.previewText = "<b>预览</b>";
        observer(state);
        return pr::completedTask();
    }
    pr::Task<void> apply(QString id, QString ticket) override
    {
        CHECK(id == state.sessionId && ticket == "ticket-" + endRun);
        state.activeText = state.previewText;
        return clear();
    }
    pr::Task<void> restore(QString id) override
    {
        CHECK(id == state.sessionId && !state.activeText.isEmpty());
        state.activeText.clear();
        return clear();
    }
    pr::Task<void> cancelPreview(QString id) override
    {
        CHECK(id == state.sessionId);
        ++discarded;
        return clear();
    }
    pr::Task<void> clear()
    {
        state.previewText.clear();
        state.previewId.clear();
        if (observer) observer(state);
        return pr::completedTask();
    }
};

struct Scene {
    std::shared_ptr<pr::qt::QtScheduler> scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::ServiceRegistry services{scheduler};
    std::shared_ptr<ModelsStub> models = std::make_shared<ModelsStub>();
    std::shared_ptr<SessionsStub> sessions = std::make_shared<SessionsStub>();
    std::shared_ptr<SummariesStub> summaries = std::make_shared<SummariesStub>();
    pr::ProviderHandle settings = services.stage<ModelSettingsPort>({modelSettingsKey}, models).value();
    pr::ProviderHandle history = services.stage<SessionPort>({sessionKey}, sessions).value();
    pr::ProviderHandle summary = services.stage<SessionSummaryPort>({sessionSummaryKey}, summaries).value();
    std::shared_ptr<ComposerDrafts> drafts = std::make_shared<ComposerDrafts>();
    std::unique_ptr<Workbench> view;

    /** @brief 可在首个事件循环前检查视图的创建和卸载。 */
    explicit Scene(bool settle = true)
    {
        CHECK(settings.publish().hasValue());
        CHECK(history.publish().hasValue());
        CHECK(summary.publish().hasValue());
        mount(settle);
    }
    /** @brief 仅销毁窗口，继续使用同一组服务和当前 Session 绑定。 */
    void mount(bool settle = true)
    {
        view.reset();
        view = std::make_unique<Workbench>(services.find<SessionPort>({sessionKey}).value(),
            services.find<ModelSettingsPort>({modelSettingsKey}).value(),
            services.find<SessionSummaryPort>({sessionSummaryKey}).value(), scheduler, drafts);
        CHECK(view->connected());
        view->setProperty("PluginRuntimeReducedMotion", true);
        view->resize(920, 640);
        view->show();
        if (settle) wait();
    }
    ~Scene()
    {
        view.reset();
        (void)settings.retire();
        (void)history.retire();
        (void)summary.retire();
        (void)settings.release();
        (void)history.release();
        (void)summary.release();
        (void)scheduler->close();
    }
    QPushButton* button(const char* id) { return child<QPushButton>(*view, id); }
    QPlainTextEdit* editor() { return child<QPlainTextEdit>(*view, "LoomAiComposer"); }
    /** @brief 对话框或页面关闭后显式恢复测试窗口的键盘焦点，兼容没有窗口管理器的 X11。 */
    void focusEditor()
    {
        QApplication::setActiveWindow(view.get());
        auto* input = editor();
        input->setFocus();
        CHECK(QTest::qWaitFor([&] { return input->hasFocus(); }));
    }
    QString activity() const
    {
        const auto value = view->property("PluginRuntimeStartPageActivity");
        CHECK(value.type() == QVariant::String);
        return value.toString();
    }
};

/** @brief Qt 为入场模糊取图时也会派发隐藏控件的尺寸事件。仅首次使用才布局。 */
void firstPanelLayout()
{
    Scene scene(false);
    auto* policy = child<QFrame>(*scene.view, "LoomAiPolicyPanel");
    QPointer<QTimer> measure = child<QTimer>(*policy, "LoomAiMeasureLabels");
    scene.editor()->setPlainText("不修改草稿");
    CHECK(QTest::qWaitFor([&] { return measure.isNull(); }));
    CHECK(scene.editor()->toPlainText() == "不修改草稿");
    auto* composer = child<QFrame>(*scene.view, "LoomAiComposerCard");
    CHECK(!composer->grab().isNull());
    for (const auto* id : {"LoomAiPolicyPanel", "LoomAiModelPanel", "LoomAiVoicePanel",
                           "LoomAiSidebar", "LoomAiUserQuestion"}) {
        auto* panel = child<QFrame>(*scene.view, id);
        CHECK(panel->isHidden() && panel->layout()->geometry().isEmpty());
    }

    const auto checkPanel = [&](const char* button, const char* id) {
        auto* panel = child<QFrame>(*scene.view, id);
        for (int attempt = 0; attempt < 2; ++attempt) {
            scene.button(button)->click();
            wait();
            CHECK(panel->isVisible() && panel->layout()->geometry() == panel->contentsRect());
            scene.button(button)->click();
            CHECK(panel->isHidden());
        }
    };
    checkPanel("LoomAiPolicy", "LoomAiPolicyPanel");
    checkPanel("LoomAiModel", "LoomAiModelPanel");
    checkPanel("LoomAiMic", "LoomAiVoicePanel");
    checkPanel("LoomAiSessionsToggle", "LoomAiSidebar");
    CHECK(!policy->findChild<QTimer*>("LoomAiMeasureLabels"));
}

/** @brief 立即操作、隐藏窗口或卸载视图均可中断分批测量。 */
void interruptLabelMeasurement()
{
    const auto check = [](auto interrupt) {
        Scene scene(false);
        QPointer<QTimer> timer = child<QTimer>(*scene.view, "LoomAiMeasureLabels");
        interrupt(scene);
        CHECK(QTest::qWaitFor([&] { return timer.isNull(); }));
    };
    check([](Scene& scene) {
        scene.button("LoomAiPolicy")->click();
        CHECK(child<QFrame>(*scene.view, "LoomAiPolicyPanel")->isVisible());
    });
    check([](Scene& scene) { scene.view->hide(); });
    check([](Scene& scene) { scene.view.reset(); });
}

/** @brief 同一时刻只展开一个浮层。强度、策略说明和麦克风不提交模型请求。 */
void overviewControls()
{
    Scene scene;
    const auto route = scene.models->route;
    auto* model = scene.button("LoomAiModel");
    auto* strength = child<QSlider>(*scene.view, "LoomAiStrength");
    auto* policy = scene.button("LoomAiPolicy");
    auto* mic = scene.button("LoomAiMic");
    const auto color = [&scene] { return scene.view->property("PluginRuntimeStartPageStrength").toString(); };
    scene.editor()->setPlainText("保留这份草稿");
    QTest::mouseClick(model, Qt::LeftButton);
    wait();
    CHECK(model->isChecked() && strength->isVisible() && color() == "normal");
    CHECK(!scene.view->findChild<QDialog*>("LoomAiModelSettings"));
    QTest::mouseClick(strength, Qt::LeftButton, {}, QPoint(strength->width() - 4, 12));
    CHECK(color() == "strong");
    QTest::keyClick(strength, Qt::Key_Home);
    CHECK(color() == "light");
    scene.button("LoomAiStrengthReset")->click();
    CHECK(color() == "normal");
    QTest::mouseClick(policy, Qt::LeftButton);
    CHECK(policy->isChecked() && !model->isChecked() && !strength->isVisible());
    CHECK(scene.button("LoomAiAsk")->isChecked());
    CHECK(!scene.button("LoomAiFullAccess")->isEnabled() && !scene.button("LoomAiAssisted")->isEnabled());
    scene.button("LoomAiPolicyInfo")->click();
    QTest::mouseClick(mic, Qt::LeftButton);
    CHECK(mic->isChecked() && !policy->isChecked());
    auto* voice = child<QFrame>(*scene.view, "LoomAiVoicePanel");
    CHECK(voice->isVisible());
    QWidget otherWindow;
    QTest::keyClick(&otherWindow, Qt::Key_Escape);
    CHECK(voice->isVisible() && mic->isChecked());
    QTest::keyClick(voice, Qt::Key_Escape);
    CHECK(!voice->isVisible() && !mic->isChecked());
    model->click();
    QTest::mouseClick(scene.editor()->viewport(), Qt::LeftButton);
    CHECK(!strength->isVisible());
    CHECK(scene.sessions->submissions.isEmpty() && !scene.sessions->decisions);
    CHECK(scene.models->route.revision == route.revision && scene.models->discoveries == 0);
    CHECK(scene.editor()->toPlainText() == "保留这份草稿");
}

/** @brief 关闭面板取消发现，迟到的列表不能替换当前端点或覆盖更新的模型版本。 */
void quickModelSelection()
{
    Scene scene;
    auto* model = scene.button("LoomAiModel");
    auto* toggle = scene.button("LoomAiModelsToggle");
    auto* choices = child<QListWidget>(*scene.view, "LoomAiQuickModels");
    auto& settings = *scene.models;
    settings.route.imageInputEnabled = true;
    model->click();
    toggle->click();
    CHECK(QTest::qWaitFor([&] { return settings.discoveries == 1; }));
    auto abandoned = settings.request;
    model->click();
    CHECK(abandoned.isCancellationRequested());
    settings.response.resolve(QStringList{"old"});
    wait();
    CHECK(choices->count() == 0);
    const auto showList = [&] {
        const int previous = settings.discoveries;
        settings.response = pr::Promise<QStringList>();
        model->click();
        toggle->click();
        CHECK(QTest::qWaitFor([&] { return settings.discoveries == previous + 1; }));
        settings.response.resolve(QStringList{"qwen35-4b", "local"});
        CHECK(QTest::qWaitFor([&] { return choices->isVisible() && choices->count() == 2; }));
    };
    showList();
    choices->setCurrentRow(1);
    QTest::keyClick(choices, Qt::Key_Return);
    CHECK(QTest::qWaitFor([&] { return !model->isChecked() && model->text().contains("local"); }));
    CHECK(settings.route.model == "local" && !settings.route.imageInputEnabled);
    CHECK(settings.route.hasCredential && settings.route.revision == 2);
    showList();
    ++settings.route.revision;
    choices->setCurrentRow(0);
    QTest::keyClick(choices, Qt::Key_Return);
    wait();
    CHECK(settings.route.model == "local" && settings.route.revision == 3);
    scene.view->hide();
    CHECK(!model->isChecked());
}

/** @brief 检查侧栏避让、页脚、气泡对齐和遮罩裁剪，尺寸使用相对约束。 */
void overviewLayout()
{
    Scene scene;
    auto* root = scene.view.get();
    auto* composer = child<QFrame>(*root, "LoomAiComposerCard");
    auto* usage = child<QWidget>(*root, "LoomAiUsage");
    auto box = [root](QWidget* w) { return QRect(w->mapTo(root, QPoint()), w->size()); };
    CHECK(root->property("PluginRuntimeStartPageFooter").toInt() == 24);
    CHECK(root->property("PluginRuntimeStartPageOverview").toBool());
    CHECK(box(composer).bottom() < usage->y() && usage->geometry().right() < root->width() / 2);
    const auto panels = [root] { return root->property("PluginRuntimeStartPageGlass").value<QRegion>(); };
    const auto bubbles = [root] { return root->property("PluginRuntimeStartPageBubbles").value<QRegion>(); };
    CHECK(QTest::qWaitFor([&] { return panels().contains(box(composer).center()) && bubbles().isEmpty(); }));
    auto& history = *scene.sessions;
    history.state.selectedId = "S";
    history.state.turns = {{"A", "短问题", "回答ABCD"}};
    history.state.turns[0].inputTokens = 25;
    history.publish();
    wait();
    auto* prompt = child<QFrame>(*root, "LoomAiPromptBubble");
    auto* reply = child<QFrame>(*root, "LoomAiReplyBubble");
    CHECK(box(prompt).left() > box(reply).right());
    CHECK(box(prompt).bottom() < box(reply).top() && box(reply).bottom() < box(composer).top());
    CHECK(QTest::qWaitFor([&] {
        return bubbles().contains(box(prompt).center()) && bubbles().contains(box(reply).center());
    }));
    CHECK(usage->accessibleName().contains("25") && usage->accessibleName().contains("≈ 3"));
    const auto transparentSheet = root->styleSheet();
    root->setProperty("PluginRuntimeReducedTransparency", true);
    CHECK(QTest::qWaitFor([&] { return panels().isEmpty() && bubbles().isEmpty(); }));
    CHECK(root->styleSheet() != transparentSheet && !composer->graphicsEffect());
    root->setProperty("PluginRuntimeReducedTransparency", false);
    CHECK(QTest::qWaitFor([&] {
        return panels().contains(box(composer).center()) && bubbles().contains(box(reply).center());
    }));
    CHECK(root->styleSheet() == transparentSheet);
    scene.button("LoomAiSessionsToggle")->click();
    for (int span : {1120, 660, 440, 330}) {
        root->resize(span, 530);
        wait();
        const auto area = root->property("PluginRuntimeStartPageReadingArea").toRect();
        CHECK(area.left() > 0 && area.contains(box(composer)));
        CHECK(QTest::qWaitFor([&] {
            return panels().contains(box(composer).center()) && panels().contains(QPoint(22, 110));
        }));
        for (const auto id : {"LoomAiMore", "LoomAiPolicy", "LoomAiModel", "LoomAiMic", "LoomAiSend"}) {
            auto* button = scene.button(id);
            CHECK(button->isVisible() && box(composer).contains(box(button)));
        }
        CHECK(!box(scene.button("LoomAiPolicy")).intersects(box(scene.button("LoomAiModel"))));
    }
    history.state.turns.clear();
    history.publish();
    CHECK(QTest::qWaitFor([&] { return bubbles().isEmpty(); }));
    root->hide();
    CHECK(QTest::qWaitFor([&] { return panels().isEmpty(); }));
    root->setProperty("PluginRuntimeReducedTransparency", true);
    root->show();
    wait();
    CHECK(panels().isEmpty() && root->styleSheet() != transparentSheet);
    root->setProperty("PluginRuntimeReducedTransparency", false);
    CHECK(QTest::qWaitFor([&] { return panels().contains(box(composer).center()); }));
}

/** @brief 侧栏先占用留白，再平移会话列，空间不足时消息和输入框一起收窄。 */
void conversationWidth()
{
    Scene scene;
    auto* root = scene.view.get();
    auto* composer = child<QFrame>(*root, "LoomAiComposerCard");
    auto* sidebar = child<QFrame>(*root, "LoomAiSidebar");
    auto* transcript = child<QScrollArea>(*root, "LoomAiTranscript");
    const auto box = [root](QWidget* w) { return QRect(w->mapTo(root, QPoint()), w->size()); };
    root->resize(1142, 728);
    wait();
    const auto original = box(composer);
    CHECK(original.width() == 590 && original.left() == (root->width() - original.width()) / 2);
    scene.button("LoomAiSessionsToggle")->click();
    wait();
    CHECK(sidebar->isVisible() && box(composer) == original);

    auto& history = *scene.sessions;
    history.state.selectedId = "S";
    history.state.turns = {{"A", "短问题", "短回答"}};
    history.publish();
    wait();
    const auto checkEdges = [&] {
        const auto input = box(composer);
        const auto log = box(transcript->widget());
        CHECK(log.left() == input.left() && log.right() == input.right());
        const auto viewport = box(transcript->viewport());
        CHECK(viewport.left() == input.left() && viewport.right() >= input.right());
        if (auto* bar = transcript->verticalScrollBar(); bar->isVisible()) {
            CHECK(box(bar).left() > input.right() + 1);
            CHECK(root->property("PluginRuntimeStartPageReadingArea").toRect().contains(box(bar)));
        }
        const auto rows = root->findChildren<QFrame*>("LoomAiMessage");
        CHECK(!rows.isEmpty());
        for (auto* row : rows) {
            CHECK(box(row).left() == input.left() && box(row).right() == input.right());
            CHECK(box(child<QFrame>(*row, "LoomAiPromptBubble")).right() == input.right());
            CHECK(box(child<QFrame>(*row, "LoomAiReplyBubble")).left() == input.left());
        }
    };
    CHECK(!transcript->verticalScrollBar()->isVisible());
    checkEdges();
    for (int i = 0; i < 8; ++i)
        history.state.turns.append({QString::number(i), "追加问题", "追加回答"});
    history.publish();
    wait();
    CHECK(transcript->verticalScrollBar()->isVisible() && box(composer) == original);
    checkEdges();
    const int left = box(sidebar).right() + 1 + 12;
    const int limit = left + original.width() + 20;
    for (const int width : {920, limit, limit - 1, 660, 440, 330}) {
        root->resize(width, 530);
        wait();
        const auto input = box(composer);
        CHECK(input.left() == box(sidebar).right() + 1 + 12);
        CHECK(input.width() == qMin(original.width(), width - input.left() - (width <= 580 ? 10 : 20)));
        checkEdges();
    }
    root->resize(1142, 728);
    scene.button("LoomAiSessionsToggle")->click();
    wait();
    CHECK(!sidebar->isVisible() && box(composer) == original);
    checkEdges();
    history.state.turns.resize(1);
    history.publish();
    wait();
    CHECK(!transcript->verticalScrollBar()->isVisible() && box(composer) == original);
    checkEdges();
}

/** @brief 重挂既不提交草稿，也不把其他工作区或旧服务的输入交给新窗口。 */
void remountDraft()
{
    Scene scene;
    auto& port = *scene.sessions;
    const auto select = [&](QString workspace, QString session) {
        port.state.selectedWorkspaceId = workspace;
        port.state.selectedId = session;
        port.publish();
    };
    const QPointer<QPlainTextEdit> old = scene.editor();
    old->setPlainText("第一行\n第二行 ");
    const QPointer<QPushButton> send = scene.button("LoomAiSend");
    CHECK(QMetaObject::invokeMethod(send, "click", Qt::QueuedConnection));
    scene.mount();
    CHECK(!old && !send && scene.editor()->toPlainText() == "第一行\n第二行 ");
    select("ws", "A");
    CHECK(scene.editor()->toPlainText().isEmpty());
    scene.editor()->setPlainText("A 的问题");
    select("other", "A");
    CHECK(scene.editor()->toPlainText().isEmpty());
    scene.editor()->setPlainText("另一个工作区");
    scene.mount();
    CHECK(scene.editor()->toPlainText() == "另一个工作区");
    select("ws", "A");
    CHECK(scene.editor()->toPlainText() == "A 的问题");
    select({}, {});
    CHECK(scene.editor()->toPlainText() == "第一行\n第二行 ");
    scene.drafts = std::make_shared<ComposerDrafts>();
    scene.mount();
    CHECK(scene.editor()->toPlainText().isEmpty() && port.submissions.isEmpty());
    select("ws", "A");
    CHECK(scene.editor()->toPlainText().isEmpty());
}

/** @brief 先销毁页面再收到受理或拒绝回执，分别覆盖已重挂和窗口仍缺席的时点。 */
void remountAdmission()
{
    for (bool accept : {false, true}) {
        for (bool visible : {false, true}) {
            Scene scene;
            auto& port = *scene.sessions;
            scene.editor()->setPlainText("等待受理");
            scene.button("LoomAiSend")->click();
            wait();
            CHECK(port.submissions.size() == 1);
            scene.view.reset();
            if (visible) {
                scene.mount();
                CHECK(scene.editor()->isReadOnly() && !scene.button("LoomAiSend")->isEnabled());
                scene.button("LoomAiSend")->click();
            }
            if (accept) port.acceptance.resolve();
            else port.acceptance.reject(pr::makeError(pr::ErrorCode::InvalidArgument, "rejected"));
            wait();
            if (!visible) scene.mount();
            CHECK(!scene.editor()->isReadOnly() && port.submissions.size() == 1);
            CHECK(scene.editor()->toPlainText() == (accept ? "" : "等待受理"));
            if (visible && !accept) CHECK(child<QLabel>(*scene.view, "LoomAiError")->text() == "rejected");
            scene.mount();
            CHECK(scene.editor()->toPlainText() == (accept ? "" : "等待受理"));
        }
    }
    // 首次发送可以在回执前分配会话，此时已经选中另一条草稿。
    Scene scene;
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.publish();
    scene.editor()->setPlainText("保留 A");
    port.state.selectedId.clear();
    port.publish();
    scene.editor()->setPlainText("只结算新会话");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.size() == 1);
    scene.view.reset();
    port.state.selectedId = "A";
    port.publish();
    scene.mount();
    port.acceptance.resolve();
    wait();
    CHECK(scene.editor()->toPlainText() == "保留 A" && !scene.editor()->isReadOnly());
    port.state.selectedId.clear();
    port.publish();
    CHECK(scene.editor()->toPlainText().isEmpty() && port.submissions.size() == 1);
}

void admission()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto* editor = scene.editor();
    editor->setPlainText("测试");
    editor->moveCursor(QTextCursor::End);
    QTest::keyClick(editor, Qt::Key_Return, Qt::ShiftModifier);
    CHECK(editor->toPlainText() == "测试\n");
    CHECK(port.submissions.isEmpty());
    CHECK(scene.activity() == "idle");
    QTest::keyClick(editor, Qt::Key_Return);
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.size() == 1);
    CHECK(scene.activity() == "work");
    CHECK(!port.submissions[0].submissionId.isEmpty());
    CHECK(port.submissions[0].text == "测试");
    CHECK(port.submissions[0].route.model == "qwen35-4b");
    CHECK(editor->toPlainText() == "测试\n");
    port.acceptance.reject(pr::makeError(pr::ErrorCode::InvalidArgument, "request rejected"));
    wait();
    CHECK(editor->toPlainText() == "测试\n");
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->text() == "request rejected");
    CHECK(scene.activity() == "idle");

    port.acceptance = pr::Promise<void>();
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.size() == 2);
    CHECK(port.submissions[1].submissionId != port.submissions[0].submissionId);
    port.state.selectedId = "A";
    port.state.sessions.append({"A", "测试", {}, false, false});
    port.state.turns.append({"run-1", "测试", "答", {}, true, false});
    port.publish();
    port.acceptance.resolve();
    wait();
    CHECK(editor->toPlainText().isEmpty());
    auto* reply = child<QTextBrowser>(*scene.view, "LoomAiReply");
    CHECK(reply->toPlainText() == "答");
    editor->setPlainText("下次的草稿");
    scene.view->hide();
    port.state.turns[0].answer = "答案";
    port.publish();
    scene.view->show();
    wait();
    CHECK(child<QTextBrowser>(*scene.view, "LoomAiReply") == reply);
    CHECK(reply->toPlainText() == "答案");
    CHECK(scene.activity() == "work");
    CHECK(editor->toPlainText() == "下次的草稿");
    CHECK(port.submissions.size() == 2);
    scene.button("LoomAiStop")->click();
    wait();
    CHECK(port.cancelRun == "run-1");
    port.state.turns[0].running = false;
    port.state.turns[0].cancelled = true;
    port.publish();
    CHECK(scene.button("LoomAiStop")->isHidden());
    CHECK(scene.activity() == "idle");
    CHECK(scene.button("LoomAiBranch")->isHidden());
    scene.button("LoomAiNewConversation")->click();
    wait();
    CHECK(editor->toPlainText().isEmpty());
    port.state.selectedId = "A";
    port.publish();
    CHECK(editor->toPlainText() == "下次的草稿");
    scene.view.reset();
    CHECK(!port.observer);
}

void readingArea()
{
    Scene scene;
    auto* composer = child<QFrame>(*scene.view, "LoomAiComposerCard");
    const auto property = "PluginRuntimeStartPageReadingBottom";
    auto bottom = [&] {
        const auto value = scene.view->property(property);
        CHECK(value.type() == QVariant::Int);
        CHECK(value.toInt() == composer->mapTo(scene.view.get(), QPoint()).y());
        return value.toInt();
    };
    const int initial = bottom();
    scene.view->resize(760, 760);
    wait();
    const int taller = bottom();
    CHECK(taller > initial);
    const int height = composer->height();
    scene.editor()->setPlainText("1\n2\n3\n4\n5\n6\n7\n8");
    wait();
    const int multiline = bottom();
    CHECK(composer->height() > height && multiline < taller);

    scene.view->hide();
    scene.view->resize(660, 500);
    scene.editor()->clear();
    wait();
    CHECK(scene.view->property(property).toInt() == multiline);
    scene.view->show();
    wait();
    CHECK(bottom() < multiline);
}

/** @brief 流式回答、审批和工具事件共享同一轮，折叠只影响公开步骤。 */
void activityFlow(bool capture)
{
    Scene scene;
    auto& port = *scene.sessions;
    scene.view->setAutoFillBackground(true);
    scene.view->resize(900, 650);
    port.state.sessions = {{"A", "发布前检查"}};
    port.state.selectedId = "A";
    port.state.agentAvailable = true;
    SessionTurn turn{"R", "看一下发布清单，告诉我还有哪些工作需要确认。", {}, {}, true};
    turn.agent = true;
    turn.model = "qwen35-4b";
    turn.endpoint = "http://127.0.0.1:8000/v1/chat/completions";
    turn.presetId = "materials";
    turn.events = {{"agent.preset", "agent_preset", "materials"}};
    auto display = [&](const QString& name = {}) {
        port.state.turns = {turn};
        port.publish();
        wait();
        if (capture && !name.isEmpty()) CHECK(scene.view->grab().save(name + ".png"));
    };
    auto status = [&] { return child<QLabel>(*scene.view, "LoomAiTurnStatus")->text(); };
    auto steps = [&] { return scene.view->findChildren<QPushButton*>("LoomAiActivityStep"); };
    display("thinking");
    auto* header = scene.button("LoomAiRunActivity");
    auto* reply = child<QTextBrowser>(*scene.view, "LoomAiReply");
    CHECK(status() == "思考中" && !header->isCheckable() && !reply->isVisible());
    CHECK(header->focusPolicy() == Qt::NoFocus && steps().isEmpty());

    const QString summary = "发布清单.md\n仅本轮读取，发送到当前模型。";
    turn.events.append({"agent.model.1", "progress", "正在调用模型"});
    turn.events.append({"tool/read", "approval_requested", summary});
    turn.pendingActionId = "tool/read";
    turn.pendingActionSummary = summary;
    display("approval");
    CHECK(status() == "等待审批" && header->isCheckable() && !header->isChecked());
    CHECK(scene.button("LoomAiAllowTool")->isVisible() && steps().isEmpty());
    QTest::keyClick(header, Qt::Key_Space);
    wait();
    CHECK(steps().size() == 2 && scene.button("LoomAiAllowTool")->isVisible());
    auto* tool = steps().last();
    tool->click();
    CHECK(tool->isChecked() && port.decisions == 0);
    turn.pendingActionId.clear();
    turn.pendingActionSummary.clear();
    turn.events.append({"session.decision/tool/read", "decision_allowed", summary});
    display("allowed");
    CHECK(steps().size() == 2 && tool->isChecked() && tool->accessibleName().contains("已批准"));
    CHECK(!scene.button("LoomAiAllowTool")->isVisible() && !tool->accessibleName().contains("已完成"));

    turn.events.append({"tool/read/completed", "tool_completed", "read_material · completed"});
    turn.events.append({"agent.model.2", "progress", "正在调用模型"});
    display();
    CHECK(status() == "思考中" && steps().size() == 3 && steps().at(1) == tool && tool->isChecked());
    CHECK(tool->accessibleName().contains("读取资料") && tool->accessibleName().contains("已完成"));
    turn.answer = "清单里还有两项待确认。";
    display("streaming");
    CHECK(status() == "正在生成" && reply->isVisible() && reply->toPlainText() == turn.answer);
    turn.answer += "\n\n1. 在副屏复核拖动和缩放。\n2. 完成长时间运行测试，保存内存记录。";
    turn.inputTokens = 328;
    turn.outputTokens = 47;
    turn.running = false;
    display("expanded");
    CHECK(header->isChecked() && tool->isChecked() && scene.button("LoomAiReport")->isVisible());
    CHECK(!reply->toPlainText().contains("读取资料") && !reply->toPlainText().contains("agent.model"));
    header->click();
    display("settled");
    CHECK(steps().isEmpty() && header->accessibleName().contains("3 步"));
    CHECK(reply->isVisible() && reply->toPlainText().contains("副屏") && !header->isChecked());
    scene.view->resize(360, 560);
    header->click();
    display("activity-narrow");
    CHECK(steps().size() == 3 && header->width() <= child<QFrame>(*scene.view, "LoomAiComposerCard")->width());
    port.state.selectedId = "B";
    port.state.sessions.append({"B", "新的会话"});
    display();
    CHECK(!scene.button("LoomAiRunActivity")->isChecked() && steps().isEmpty());
}

/** @brief 检查两类审批回执、归档、真实进度、异常退出与界面文字边界。 */
void activityStates()
{
    Scene scene;
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.sessions = {{"A", "会话"}};
    SessionTurn turn{"R", "导出结果", {}, {}, true};
    turn.agent = true;
    turn.presetId = "platform";
    auto display = [&] {
        port.state.turns = {turn};
        port.publish();
        wait();
    };
    turn.events = {{"platform.awaiting", "progress", "等待批准 · 导出"}, {"platform.25", "progress", "导出 · 25%"}};
    display();
    auto* header = scene.button("LoomAiRunActivity");
    auto* label = child<QLabel>(*scene.view, "LoomAiTurnStatus");
    header->click();
    turn.events.append({"platform.50", "progress", "导出 · 50%"});
    display();
    CHECK(label->isVisible() && label->text() == "导出 · 50%");
    CHECK(scene.view->findChildren<QPushButton*>("LoomAiActivityStep").size() == 1);
    CHECK(header->isChecked() && !header->accessibleName().contains("25%"));
    // 联装的导出历史里出现过 50% 之后才写入的 0%。
    turn.events.append({"platform.0", "progress", "导出 · 0%"});
    display();
    CHECK(label->text() == "导出 · 50%");
    CHECK(scene.button("LoomAiActivityStep")->accessibleName().contains("50%"));
    turn.events.append({"agent.model.1", "progress", "正在调用模型"});
    display();
    CHECK(label->text() == "思考中" && header->accessibleName().contains("2 步"));
    turn.events.append({"platform.75", "progress", "导出 · 75%"});
    display();
    CHECK(label->text() == "导出 · 75%" && header->accessibleName().contains("2 步"));
    turn.events.append({"platform.completed", "progress", "业务已完成，结果已获准发送"});
    turn.events.append({"platform.100", "progress", "导出 · 100%"});
    turn.answer = "导出";
    display();
    CHECK(label->text() == "正在生成");
    turn.answer.clear();
    turn.running = false;
    turn.events = {{"platform.withheld", "progress", "业务已完成，结果未发送给模型"}};
    display();
    CHECK(header->accessibleName().contains("结果未发送给模型"));
    turn.events = {{"platform.unknown", "progress", "业务结果待核实，请勿重复执行"}};
    display();
    CHECK(header->accessibleName().contains("请勿重复执行"));
    turn.running = true;
    turn.presetId = "workspace-search";
    turn.events = {{"query", "approval_requested", "查找 <script>"},
                   {"llm.decision/query", "decision_denied", "查找 <script>"},
                   {"query/denied", "tool_denied", "search_workspace_text · denied"}};
    display();
    auto* tool = scene.button("LoomAiActivityStep");
    CHECK(header->accessibleName().contains("1 步") && tool->accessibleName().contains("已拒绝"));
    tool->click();
    wait();
    auto* detail = child<QLabel>(*scene.view, "LoomAiActionDetail");
    CHECK(detail->textFormat() == Qt::PlainText && detail->text().contains("<script>"));
    CHECK(!scene.button("LoomAiAllowTool")->isVisible() && port.decisions == 0);
    turn.running = false;
    display();
    CHECK(header->accessibleName().contains("已拒绝"));
    turn.events = {{"a/failed", "tool_failed", "read_material · failed"}};
    turn.answer = "未能读取文件。";
    turn.running = false;
    display();
    CHECK(label->text().contains("失败") && !tool->isChecked());
    turn.error = "连接已断开";
    display();
    CHECK(label->text() == "运行失败" && child<QLabel>(*scene.view, "LoomAiTurnError")->isVisible());
    CHECK(!scene.button("LoomAiReport")->isVisible());
    turn.cancelled = true;
    turn.error.clear();
    display();
    CHECK(label->text() == "已停止" && child<QTextBrowser>(*scene.view, "LoomAiReply")->isVisible());
    turn.events.clear();
    turn.cancelled = false;
    turn.answer = "示例中的 `<think>` 和 `tool_completed` 均为正文。";
    display();
    CHECK(!header->isVisible());
    const auto answer = child<QTextBrowser>(*scene.view, "LoomAiReply")->toPlainText();
    CHECK(answer.contains("<think>") && answer.contains("tool_completed"));
    turn.running = true;
    turn.pendingActionId = "stale";
    turn.pendingActionSummary = "过期请求";
    port.state.sessions.first().archived = true;
    display();
    CHECK(!scene.button("LoomAiAllowTool")->isVisible() && !header->isVisible());
    port.state.sessions.first().archived = false;
    turn = SessionTurn{"R2", "重新导出", {}, {}, true};
    turn.presetId = "platform";
    turn.events = {{"platform.0", "progress", "重新导出 · 0%"}};
    display();
    CHECK(child<QLabel>(*scene.view, "LoomAiTurnStatus")->text() == "重新导出 · 0%");
}

/** @brief 展开较长的工具历史时保留展开入口，阅读期间新文本不能把视口抢回底部。 */
void activityReading()
{
    Scene scene;
    scene.view->resize(460, 480);
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.sessions = {{"A", "会话"}};
    SessionTurn turn{"A1", "整理文件", {}, {}, true};
    turn.agent = true;
    turn.events = {{"workflow.read.started", "progress", "读取所选资料 · 开始"},
                   {"workflow.read.completed", "progress", "读取所选资料 · 完成"}};
    for (int i = 0; i < 22; ++i)
        turn.events.append({QString::number(i), "progress", QStringLiteral("核对文件 %1").arg(i)});
    port.state.turns = {turn};
    port.publish();
    wait();
    auto* header = scene.button("LoomAiRunActivity");
    auto* log = child<QScrollArea>(*scene.view, "LoomAiTranscript");
    auto* bar = log->verticalScrollBar();
    CHECK(header->accessibleName().contains("23 步"));
    header->click();
    wait();
    const auto top = header->mapTo(log->viewport(), QPoint()).y();
    CHECK(bar->maximum() > 0 && top >= 0 && top + header->height() <= log->viewport()->height());
    bar->setValue(bar->maximum() / 2);
    const auto y = bar->value();
    port.state.turns.first().answer = QStringLiteral("本轮核对结果\n").repeated(45);
    port.publish();
    wait();
    CHECK(bar->value() == y && header->isChecked());
    bar->setValue(bar->maximum());
    port.state.turns.first().answer += QStringLiteral("\n更多结果").repeated(12);
    port.publish();
    wait();
    CHECK(bar->value() == bar->maximum());
    port.state.turns.first().events.clear();
    port.publish();
    wait();
    CHECK(!header->isChecked() && !header->isCheckable());
    CHECK(scene.view->findChildren<QPushButton*>("LoomAiActivityStep").isEmpty());
}

/** @brief 审批和只读回执必须能完整核对、选择及复制无断点的路径与地址。 */
void activityWrapping()
{
    Scene scene;
    scene.view->resize(360, 560);
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.sessions = {{"A", "会话"}};
    SessionTurn turn{"R", "读取资料", {}, {}, true};
    turn.agent = true;
    turn.pendingActionId = "read";
    turn.model = "local-" + QString(53, '7');
    turn.endpoint = "https://example.org/" + QString(100, 'a') + "/v1/chat/completions";
    const QString file = QString(90, 'b') + ".md";
    turn.pendingActionSummary = file;
    turn.events = {{"read", "approval_requested", file}};
    auto publish = [&] {
        port.state.turns = {turn};
        port.publish();
        wait();
    };
    auto verify = [&](const char* id, const QString& text) {
        auto* label = child<QLabel>(*scene.view, id);
        CHECK(label->isVisible() && label->text().contains(text));
        CHECK(label->width() <= child<QFrame>(*scene.view, "LoomAiComposerCard")->width());
        const auto width = label->contentsRect().width();
        const int lines = (label->fontMetrics().horizontalAdvance(text) + width - 1) / width;
        CHECK(lines > 1 && label->contentsRect().height() >= lines * label->fontMetrics().height());
        label->setSelection(label->text().indexOf(text), text.size());
        CHECK(label->selectedText() == text);
    };
    SessionTurn first{"start", "打开资料", {}, {}, true};
    first.events = {{"agent.model.1", "progress", "正在调用模型"}};
    port.state.turns = {first};
    port.publish();
    wait();
    scene.button("LoomAiRunActivity")->click();
    wait();
    auto* log = child<QScrollArea>(*scene.view, "LoomAiTranscript");
    CHECK(log->verticalScrollBar()->maximum() == 0);
    publish();
    CHECK(log->verticalScrollBar()->value() == log->verticalScrollBar()->maximum());
    verify("LoomAiToolSummary", turn.endpoint);
    verify("LoomAiToolSummary", file);
    CHECK(scene.button("LoomAiAllowTool")->isVisible() && port.decisions == 0);
    turn.pendingActionId.clear();
    turn.pendingActionSummary.clear();
    turn.events.append({"llm.decision/read", "decision_allowed", file});
    turn.events.append({"read/completed", "tool_completed", "read_material · completed"});
    turn.answer = "已核对";
    turn.running = false;
    publish();
    scene.button("LoomAiRunActivity")->click();
    wait();
    scene.button("LoomAiActivityStep")->click();
    wait();
    verify("LoomAiActionDetail", file);
    verify("LoomAiTurnMetadata", turn.model);
    scene.view->resize(960, 660);
    wait();
    scene.view->resize(360, 560);
    wait();
    verify("LoomAiActionDetail", file);
    CHECK(child<QLabel>(*scene.view, "LoomAiActionDetail")->text().contains("已批准"));
    turn.events.last().text = QString(94, 'x') + " · completed";
    scene.button("LoomAiActivityStep")->click();
    publish();
    auto* line = scene.button("LoomAiActivityStep");
    auto* badge = child<QLabel>(*line, "LoomAiActivityBadge");
    CHECK(line->width() <= log->viewport()->width());
    CHECK(badge->text() == "已完成" && badge->geometry().right() < line->width());
    CHECK(port.decisions == 0);
}

/** @brief 切换宿主主题时同步更新可见步骤与审批卡，保留阅读状态和审批权限。 */
void activityTheme()
{
    QWidget window;
    QWidget page(&window);
    Scene scene;
    auto* root = scene.view.get();
    window.resize(850, 620);
    page.resize(window.size());
    root->setParent(&page);
    root->resize(page.size());
    window.setProperty("PluginRuntimeReducedTransparency", true);
    window.show();
    root->show();
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.sessions = {{"A", "会话"}};
    SessionTurn turn{"R", "查看清单", {}, {}, true};
    turn.agent = true;
    turn.pendingActionId = "read";
    turn.pendingActionSummary = "读取会议记录";
    turn.events = {{"read", "approval_requested", turn.pendingActionSummary}};
    port.state.turns = {turn};
    port.publish();
    wait();
    auto* header = scene.button("LoomAiRunActivity");
    header->click();
    auto* title = child<QLabel>(*root, "LoomAiTurnStatus");
    for (const bool dark : {false, true, false}) {
        auto palette = window.palette();
        palette.setColor(QPalette::Window, dark ? QColor("#1d1f23") : QColor("#f2f3f5"));
        palette.setColor(QPalette::WindowText, dark ? Qt::white : Qt::black);
        window.setPalette(palette);
        wait();
        CHECK(root->property("loomAiDark").toBool() == dark);
        CHECK((title->palette().color(QPalette::WindowText).lightness() > 128) == dark);
        CHECK(header->isChecked() && scene.button("LoomAiAllowTool")->isVisible() && port.decisions == 0);
    }
}

/** @brief 不保存截图的常规回归入口。 */
void activityUpdates()
{
    activityFlow(false);
}

void activityScope()
{
    Scene scene;
    auto& port = *scene.sessions;
    port.state.sessions = {{"A", "上次提交"}, {"B", "当前会话"}};
    port.state.selectedId = "A";
    port.publish();
    scene.editor()->setPlainText("问题");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(scene.activity() == "work");
    port.state.selectedId = "B";
    port.state.busy = true;
    port.publish();
    CHECK(scene.activity() == "idle");
    port.state.turns = {{"new", "另一轮", {}, {}, true}};
    port.publish();
    port.acceptance.resolve();
    wait();
    CHECK(scene.activity() == "work");
    port.state.turns.first().running = false;
    port.state.turns.first().error = "已失败";
    port.publish();
    CHECK(scene.activity() == "idle");
}

void navigation()
{
    Scene scene;
    auto& port = *scene.sessions;
    port.state.sessions = {{"A", "置顶的一次会话", {}, true, false},
        {"B", "分组内", "space", false, false}, {"C", "历史", {}, false, true}};
    port.state.workspaces = {{"space", "工作项目"}};
    port.state.selectedId = "B";
    port.state.turns = {{"run-2", "<img src='unknown'>", "**输出**", {}, false, false}};
    port.publish();
    scene.button("LoomAiSessionsToggle")->click();
    wait();
    auto* sessions = child<QListWidget>(*scene.view, "LoomAiSessions");
    CHECK(sessions->isVisible());
    CHECK(sessions->count() == 4);
    CHECK(sessions->item(0)->text() == "置顶");
    CHECK(sessions->item(2)->text() == "工作项目");
    CHECK(child<QTextBrowser>(*scene.view, "LoomAiPrompt")->toPlainText() == "<img src='unknown'>");
    CHECK(child<QTextBrowser>(*scene.view, "LoomAiReply")->toPlainText() == "输出");
    scene.button("LoomAiBranch")->click();
    wait();
    CHECK(port.commands.last().action == SessionAction::Branch && port.commands.last().value == "run-2");
    scene.button("LoomAiSearch")->click();
    auto* query = child<QLineEdit>(*scene.view, "LoomAiSessionQuery");
    query->setText("测试");
    QTest::qWait(270);
    CHECK(port.commands.last().action == SessionAction::Search && port.commands.last().value == "测试");
    scene.view->resize(420, 440);
    wait();
    auto* sidebar = child<QFrame>(*scene.view, "LoomAiSidebar");
    auto* composer = child<QFrame>(*scene.view, "LoomAiComposerCard");
    CHECK(sidebar->width() <= 224);
    CHECK(composer->mapTo(scene.view.get(), {}).x() > sidebar->geometry().right());
    CHECK(scene.button("LoomAiSend")->isVisible());
    CHECK(scene.button("LoomAiSessionsToggle")->geometry().right() < sidebar->geometry().right());
    scene.editor()->setPlainText("验证归档");
    port.state.selectedId = "C";
    port.publish();
    CHECK(scene.editor()->isReadOnly());
    CHECK(!scene.button("LoomAiSend")->isEnabled());
}

void settings()
{
    Scene scene;
    scene.button("LoomAiModel")->click();
    CHECK(scene.button("LoomAiModelManage")->isVisible());
    scene.button("LoomAiModelManage")->click();
    wait();
    auto* dialog = child<QDialog>(*scene.view, "LoomAiModelSettings");
    CHECK(scene.activity() == "idle");
    CHECK(child<QLineEdit>(*dialog, "LoomAiCredential")->text().isEmpty());
    auto* images = child<QCheckBox>(*dialog, "LoomAiEnableImageInput");
    images->setChecked(true);
    child<QPushButton>(*dialog, "LoomAiDiscover")->click();
    wait();
    child<QLineEdit>(*dialog, "LoomAiEndpoint")->setText("http://127.0.0.1:8001/v1/chat/completions");
    CHECK(!images->isChecked());
    CHECK(scene.models->request.isCancellationRequested());
    scene.models->response.resolve(QStringList{"stale"});
    wait();
    auto* model = child<QLineEdit>(*dialog, "LoomAiModelId");
    CHECK(model->text() == "qwen35-4b");
    images->setChecked(true);
    model->setText("local");
    CHECK(!images->isChecked());
    child<QPushButton>(*dialog, "LoomAiSaveModel")->click();
    CHECK(QTest::qWaitFor([&] { return scene.button("LoomAiModel")->text().contains("local"); }));
    CHECK(scene.models->current().model == "local" && !scene.models->current().imageInputEnabled);
    scene.editor()->setPlainText("再见");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(scene.sessions->submissions[0].route.revision == 2);
    scene.view.reset();
    scene.sessions->acceptance.resolve();
    wait();
    CHECK(!scene.sessions->observer);
}

/** @brief 模型目录延迟到达或重新绑定时，应保留草稿和原页面，旧请求不得更新列表。 */
void modelDiscovery()
{
    /** @brief 由用例决定响应时间，模拟目录服务在视图重挂前后的回调。 */
    struct CatalogStub final : ModelCatalogPort {
        std::optional<QByteArray> key;
        QString endpoint;
        quint64 revision = 0;
        pr::Promise<QStringList> response;
        pr::CancellationToken token;
        int calls = 0;
        bool supports(const QString& url) const override { return url.startsWith("http://127.0.0.1:"); }
        pr::Task<QStringList> discover(QString url, quint64 version, std::optional<QByteArray> input,
                                       pr::CancellationToken cancel) override
        {
            ++calls;
            endpoint = url;
            revision = version;
            key = std::move(input);
            token = cancel;
            response = pr::Promise<QStringList>();
            return response.task();
        }
    };
    Scene scene;
    scene.editor()->setPlainText("draft");
    pr::Kernel kernel(scene.scheduler);
    auto connection = std::make_shared<Connections::Catalog>(&Workbench::bindModelCatalog);
    connection->bind(scene.view.get());
    const auto runtime = kernel.registerPlugin("catalog-view", [connection](pr::Context context) {
        auto child = connection->observe(context, modelCatalogKey);
        return child.hasValue() ? pr::completedTask() : pr::failedTask(child.error());
    }).value();
    const auto owner = kernel.mount(runtime).value();
    const auto ready = owner.whenActiveAfter();
    CHECK(QTest::qWaitFor([&] { return ready.isReady(); }) && ready.tryResult()->hasValue());
    const auto epoch = owner.snapshot().value().epoch;
    auto catalog = std::make_shared<CatalogStub>();
    auto provider = kernel.services().stage<ModelCatalogPort>({modelCatalogKey}, catalog).value();
    CHECK(provider.publish().hasValue());
    CHECK(QTest::qWaitFor([&] { return provider.snapshot().value().committedLeases == 1; }));
    scene.button("LoomAiModel")->click();
    CHECK(scene.button("LoomAiModelManage")->isVisible());
    scene.button("LoomAiModelManage")->click();
    wait();
    auto* dialog = child<QDialog>(*scene.view, "LoomAiModelSettings");
    auto* credential = child<QLineEdit>(*dialog, "LoomAiCredential");
    auto* endpoint = child<QLineEdit>(*dialog, "LoomAiEndpoint");
    auto* clear = child<QCheckBox>(*dialog, "LoomAiClearCredential");
    auto* model = child<QLineEdit>(*dialog, "LoomAiModelId");
    auto* choices = child<QComboBox>(*dialog, "LoomAiModelChoices");
    auto* image = child<QCheckBox>(*dialog, "LoomAiEnableImageInput");
    auto* refresh = scene.button("LoomAiDiscover");
    auto* save = scene.button("LoomAiSaveModel");
    CHECK(catalog->calls == 0);
    refresh->click();
    wait();
    CHECK(catalog->calls == 1 && !catalog->key && catalog->revision == 1);
    CHECK(!save->isEnabled());
    credential->setText("synthetic-key");
    CHECK(catalog->token.isCancellationRequested());
    catalog->response.resolve(QStringList{"old"});
    CHECK(QTest::qWaitFor([&] { return save->isEnabled(); }));
    CHECK(!choices->count());
    model->clear();
    refresh->click();
    wait();
    CHECK(catalog->key && *catalog->key == "synthetic-key");
    catalog->response.resolve(QStringList{"a", "b"});
    wait();
    CHECK(model->text().isEmpty() && choices->count() == 2 && choices->currentIndex() == -1);
    model->setText("manual");
    model->setCursorPosition(3);
    image->setChecked(true);
    clear->setChecked(true);
    CHECK(credential->text().isEmpty() && !credential->isEnabled() && !choices->count());
    refresh->click();
    wait();
    CHECK(catalog->key && catalog->key->isEmpty());
    catalog->response.resolve(QStringList{"replacement"});
    wait();
    CHECK(model->text() == "manual" && model->cursorPosition() == 3 && image->isChecked());
    refresh->click();
    wait();
    catalog->response.reject(pr::makeError(pr::ErrorCode::ConfigIo, "offline"));
    wait();
    CHECK(choices->count() == 1 && choices->itemText(0) == "replacement");
    CHECK(provider.retire().hasValue());
    const auto unused = provider.whenUnused();
    CHECK(QTest::qWaitFor([&] { return unused.isReady(); }) && unused.tryResult()->hasValue());
    CHECK(provider.release().hasValue());
    CHECK(!refresh->isEnabled() && choices->count() == 0);
    clear->setChecked(false);
    credential->setText("changed");
    CHECK(!refresh->isEnabled());
    auto replacement = kernel.services().stage<ModelCatalogPort>({modelCatalogKey}, catalog).value();
    CHECK(replacement.publish().hasValue());
    CHECK(QTest::qWaitFor([&] { return refresh->isEnabled(); }));
    CHECK(replacement.snapshot().value().committedLeases == 1 && owner.snapshot().value().epoch == epoch);
    CHECK(scene.editor()->toPlainText() == "draft");
    endpoint->setText("https://example.invalid/v1/chat/completions");
    CHECK(!refresh->isEnabled() && credential->text().isEmpty());
    endpoint->setText("http://127.0.0.1:8010/v1/chat/completions");
    refresh->click();
    wait();
    CHECK(catalog->key && catalog->key->isEmpty() && catalog->endpoint == endpoint->text());
    connection->bind(nullptr);
    CHECK(catalog->token.isCancellationRequested() && !refresh->isEnabled());
    catalog->response.resolve(QStringList{"retired"});
    wait();
    CHECK(choices->count() == 0 && !refresh->isEnabled());
    connection->bind(scene.view.get());
    credential->setText("one-shot");
    refresh->click();
    wait();
    dialog->reject();
    CHECK(catalog->token.isCancellationRequested() && credential->text().isEmpty());
    catalog->response.resolve(QStringList{"closed"});
    wait();
    CHECK(scene.models->current().revision == 1 && catalog->calls == 6);
    scene.view.reset();
    const auto closed = kernel.close();
    CHECK(QTest::qWaitFor([&] { return closed.isReady(); }) && closed.tryResult()->value().quiescent);
    CHECK(replacement.retire().hasValue() && replacement.release().hasValue());
}

void catalog()
{
    Scene scene;
    auto& port = *scene.sessions;
    const auto root = QDir::root().filePath("Loom");
    port.state.workspaces = {{"child", "子项目", root + "/work"}, {"root", "父项目", root},
                             {"other", "相近前缀", root + "2"}};
    port.state.sessions = {{"a", "子会话", "child", false, false, "b"}, {"b", "另一会话", "child"},
                           {"c", "根会话", "root"}, {"d", "无关会话", "other"}};
    port.publish();
    scene.button("LoomAiSessionsToggle")->click();
    wait();
    auto select = [&](const char* id) {
        scene.button("LoomAiSessionMenu")->click();
        wait();
        auto* action = child<QAction>(*scene.view, id);
        action->trigger();
        for (auto* menu : scene.view->findChildren<QMenu*>()) menu->close();
        wait();
    };
    auto* list = child<QListWidget>(*scene.view, "LoomAiSessions");
    CHECK(list->count() == 7 && list->item(0)->text() == "子项目");
    select("LoomAiTree");
    CHECK(list->item(0)->text() == "父项目" && list->item(2)->text() == "子项目");
    auto toggle = [&] {
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(0)).center());
        wait();
    };
    toggle();
    CHECK(list->count() == 3 && list->item(1)->text() == "相近前缀");
    toggle();
    CHECK(list->count() == 7);
    select("LoomAiFlat");
    CHECK(list->count() == 5);
    select("LoomAiManualOrder");
    CHECK(list->dragDropMode() == QAbstractItemView::InternalMove);
    auto* menu = child<QPushButton>(*list->itemWidget(list->item(1)), "LoomAiRowMenu");
    menu->click();
    wait();
    CHECK(child<QAction>(*scene.view, "LoomAiSourceSession"));
    child<QAction>(*scene.view, "LoomAiMoveDown")->trigger();
    wait();
    CHECK(list->item(1)->text() == "另一会话");
}

void summaries()
{
    Scene scene;
    auto& service = *scene.summaries;
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.turns = {{"first", "第一问", "第一答"}, {"cancelled", "中断", {}, {}, false, true},
                        {"last", "第二问", "第二答"}};
    port.publish();
    service.state.sessionId = "A";
    auto open = [&] {
        service.observer(service.state);
        scene.editor()->setPlainText("/compact");
        QTest::keyClick(scene.editor(), Qt::Key_Return);
        wait();
        CHECK(port.submissions.isEmpty());
    };
    open();
    CHECK(scene.editor()->toPlainText() == "/compact");
    CHECK(!scene.view->findChild<QDialog*>("LoomAiSummary"));
    service.state.available = true;
    open();
    CHECK(scene.editor()->toPlainText().isEmpty());
    auto* range = child<QComboBox>(*scene.view, "LoomAiSummaryRange");
    CHECK(range->count() == 2 && range->currentIndex() == 0);
    child<QCheckBox>(*scene.view, "LoomAiInspectSummary")->click();
    auto* original = child<QPlainTextEdit>(*scene.view, "LoomAiSummarySource");
    CHECK(original->toPlainText().contains("第一问") && !original->toPlainText().contains("第二问"));
    CHECK(!scene.button("LoomAiApplySummary")->isEnabled());
    scene.button("LoomAiGenerateSummary")->click();
    wait();
    CHECK(service.endRun == "first" && service.model == scene.models->route.model);
    CHECK(child<QPlainTextEdit>(*scene.view, "LoomAiSummaryPreview")->toPlainText() == "<b>预览</b>");
    range->setCurrentIndex(1);
    wait();
    CHECK(original->toPlainText().contains("第二答") && !original->toPlainText().contains("中断"));
    CHECK(!scene.button("LoomAiApplySummary")->isEnabled() && service.discarded == 1);
    scene.button("LoomAiGenerateSummary")->click();
    wait();
    CHECK(service.endRun == "last");
    scene.button("LoomAiApplySummary")->click();
    wait();
    CHECK(service.state.activeText == "<b>预览</b>" && service.discarded == 1);
    service.state.available = false;
    open();
    CHECK(!scene.button("LoomAiGenerateSummary")->isEnabled());
    scene.button("LoomAiRestoreSummary")->click();
    wait();
    CHECK(service.state.activeText.isEmpty());
    service.state.available = true;
    open();
    scene.button("LoomAiGenerateSummary")->click();
    wait();
    scene.button("LoomAiCloseSummary")->click();
    wait();
    CHECK(service.discarded == 2 && service.state.previewId.isEmpty());
    scene.view.reset();
    CHECK(!service.observer);
}

struct BrowserStub final : WorkspaceBrowserPort {
    WorkspaceBrowserCallbacks callbacks;
    WorkspaceBrowserScope scope;
    QPointer<QWidget> content;
    QString opened, query;
    struct Panel final : WorkspaceBrowserPanel {
        BrowserStub* owner;
        QWidget frame;
        explicit Panel(BrowserStub* source) : owner(source) { owner->content = &frame; }
        QWidget& widget() noexcept override { return frame; }
        void setScope(const WorkspaceBrowserScope& current) override { owner->scope = current; }
        void open(const WorkspaceBrowserTarget& target, const QString& query) override
        {
            owner->opened = std::get<WorkspaceMatch>(target).relativeFile;
            owner->query = query;
        }
    };

    std::unique_ptr<WorkspaceBrowserPanel> create(WorkspaceBrowserCallbacks actions) override
    {
        callbacks = std::move(actions);
        return std::make_unique<Panel>(this);
    }
};

void browser()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto browser = std::make_shared<BrowserStub>();
    auto provider = scene.services.stage<WorkspaceBrowserPort>({workspaceBrowserKey}, browser).value();
    CHECK(provider.publish().hasValue());
    FilesConnection binding;
    pr::CancellationSource lifetime;
    binding.bind(scene.view->files());
    auto* toggle = scene.button("LoomAiFiles");
    CHECK(toggle->isVisible() && !toggle->isEnabled());
    const auto ref = scene.services.find<WorkspaceBrowserPort>({workspaceBrowserKey}).value();
    binding.attach(ref, lifetime.token());
    CHECK(toggle->isVisible() && toggle->isEnabled() && !browser->content->isVisible());
    port.state.selectedWorkspaceId = "project";
    port.state.workspaces = {{"project", "项目"}};
    port.publish();
    toggle->click();
    wait();
    CHECK(browser->content->isVisible() && browser->scope.workspaceId == "project");
    // 右侧文件面板已打开时，仍以原有会话位置为准。
    auto* root = scene.view.get();
    auto* composer = child<QFrame>(*root, "LoomAiComposerCard");
    auto* sidebar = child<QFrame>(*root, "LoomAiSidebar");
    const auto box = [root](QWidget* w) { return QRect(w->mapTo(root, QPoint()), w->size()); };
    root->resize(1540, 640);
    wait();
    const auto baseline = box(composer);
    scene.button("LoomAiSessionsToggle")->click();
    wait();
    CHECK(sidebar->isVisible() && box(composer) == baseline);
    root->resize(1120, 640);
    wait();
    CHECK(box(sidebar).right() < box(composer).left() && box(composer).right() < box(browser->content).left());
    root->resize(919, 640);
    wait();
    CHECK(!sidebar->isVisible() && browser->content->isVisible());
    root->resize(920, 640);
    const auto old = browser->scope.revision;
    browser->callbacks.rootRequested(old, "D:/project");
    wait();
    CHECK(port.commands.last().action == SessionAction::SetWorkspaceRoot);
    CHECK(port.commands.last().sessionId == "project" && port.commands.last().value == "D:/project");
    port.state.workspaces[0].rootPath = "D:/project";
    port.state.workspaces[0].rootIdentity = "verified";
    port.publish();
    auto* remove = scene.button("LoomAiRemoveAttachment");
    QByteArray digest(64, 'a');
    browser->callbacks.attachmentSelected(old, "stale.md", digest);
    CHECK(!remove->isVisible());
    scene.view->resize(435, 485);
    wait();
    CHECK(!scene.editor()->isVisible());
    browser->callbacks.attachmentSelected(browser->scope.revision, "file.md", digest);
    wait();
    CHECK(!browser->content->isVisible() && scene.editor()->isVisible() && remove->isVisible());
    scene.editor()->setPlainText("分析");
    auto confirm = [&](bool approve, bool changeRoute = false) {
        scene.button("LoomAiSend")->click();
        wait();
        auto* dialog = child<QDialog>(*scene.view, "LoomAiApproveAttachment");
        const auto message = child<QLabel>(*dialog, "LoomAiConfirmMessage")->text();
        CHECK(message.contains("file.md") && message.contains(scene.models->route.endpoint));
        CHECK(scene.button("LoomAiReject")->isDefault());
        if (changeRoute) ++scene.models->route.revision;
        scene.button(approve ? "LoomAiApprove" : "LoomAiReject")->click();
        wait();
    };
    confirm(false);
    confirm(true, true);
    CHECK(port.submissions.isEmpty() && scene.editor()->toPlainText() == "分析");
    confirm(true);
    CHECK(port.submissions.size() == 1);
    const auto& request = port.submissions.first();
    CHECK(request.workspaceId == "project" && request.file && !request.image);
    CHECK(request.file->relativeFile == "file.md" && request.file->digest == digest);
    CHECK(request.file->approvedEndpoint == request.route.endpoint && request.file->approvedModel == request.route.model);
    port.acceptance.resolve();
    wait();
    CHECK(!remove->isVisible());
    toggle->click();
    wait();
    const auto callback = browser->callbacks.attachmentSelected;
    const auto revision = browser->scope.revision;
    callback(revision, "file2.md", digest);
    CHECK(remove->isVisible());
    lifetime.requestCancel();
    binding.detach();
    CHECK(browser->content.isNull() && !toggle->isEnabled() && !remove->isVisible());
    pr::CancellationSource next;
    binding.attach(ref, next.token());
    toggle->click();
    wait();
    callback(revision, "old.md", digest);
    CHECK(!remove->isVisible());
    scene.view.reset();
    CHECK(browser->content.isNull());
    binding.detach();
    (void)provider.retire();
    (void)provider.release();
}

void imageInput()
{
    Scene scene;
    scene.models->route.imageInputEnabled = true;
    scene.view->resize(420, 400);
    scene.view->hide();
    scene.view->show();
    wait();
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path = dir.filePath("sample.png");
    QImage image(4, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    CHECK(image.save(path));
    scene.button("LoomAiMore")->click();
    wait();
    child<QAction>(*scene.view, "LoomAiAddImage")->trigger();
    child<QMenu>(*scene.view, "LoomAiActions")->close();
    wait();
    auto* picker = child<QFileDialog>(*scene.view, "LoomAiImagePicker");
    CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)));
    picker->reject();
    wait();
    CHECK(scene.button("LoomAiRemoveAttachment")->isVisible());
    scene.editor()->setPlainText("颜色？");
    scene.button("LoomAiSend")->click();
    wait();
    auto* confirm = child<QLabel>(*scene.view, "LoomAiConfirmMessage");
    CHECK(confirm->text().contains("sample.png") && !confirm->text().contains(dir.path()));
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(scene.sessions->submissions.size() == 1);
    const auto& intent = scene.sessions->submissions.first();
    CHECK(!intent.file && intent.image && intent.image->name == "sample.png" && intent.image->mime == "image/png");
    CHECK(intent.image->approvedEndpoint == intent.route.endpoint && intent.image->approvedModel == intent.route.model);
    scene.sessions->acceptance.resolve();
    wait();
    CHECK(!scene.button("LoomAiRemoveAttachment")->isVisible());
}

void goalApproval()
{
    Scene scene;
    auto& port = *scene.sessions;
    port.state.sessions = {{"A", "目标检索", "workspace"}};
    port.state.selectedId = "A";
    SessionTurn goal{"goal-1", "检索已选目录", {}, {}, true};
    goal.pendingActionId = "search";
    goal.pendingActionSummary = "查找 north 下的文字";
    goal.events = {{"1", "审批", goal.pendingActionSummary}};
    auto refresh = [&] {
        port.state.turns = {goal};
        port.publish();
        wait();
        return scene.button("LoomAiAllowTool")->isVisible();
    };
    CHECK(!goal.agent && refresh());
    CHECK(scene.activity() == "approval");
    port.state.sessions.first().archived = true;
    CHECK(!refresh());
    CHECK(scene.activity() == "idle");
    port.state.sessions.first().archived = false;
    goal.cancelled = true;
    CHECK(!refresh());
    CHECK(scene.activity() == "idle");
    goal.cancelled = false;
    CHECK(refresh());
    scene.button("LoomAiAllowTool")->click();
    wait();
    CHECK(port.decisions == 1 && port.approved && port.decisionRun == goal.runId && port.decisionId == "search");
    goal.pendingActionId.clear();
    CHECK(!refresh());
    CHECK(scene.activity() == "work");
    goal.running = false;
    goal.pendingActionId = "old";
    CHECK(!refresh());
    CHECK(scene.activity() == "idle");
}

void enhanced()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto* mode = scene.button("LoomAiMode");
    CHECK(mode->isHidden());
    port.state.agentAvailable = true;
    port.publish();
    scene.button("LoomAiPolicy")->click();
    CHECK(mode->isVisible());
    mode->click();
    CHECK(mode->isChecked());
    scene.editor()->setPlainText("整理报告");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.size() == 1 && port.submissions.first().agent);
    port.state.selectedId = "A";
    SessionTurn run{"R", "整理报告", {}, {}, true, false};
    run.agent = true;
    run.events = {{"1", "进度", "已选择资料"}};
    run.pendingActionId = "read";
    run.pendingActionSummary = "读取 test.txt";
    run.materialName = "test.txt";
    run.endpoint = scene.models->route.endpoint;
    run.model = scene.models->route.model;
    run.pendingActionSummary += "\n" + run.model + " · " + run.endpoint;
    port.state.turns = {run};
    port.publish();
    port.acceptance.resolve();
    wait();
    scene.button("LoomAiRunActivity")->click();
    CHECK(scene.button("LoomAiActivityStep")->accessibleName().contains("已选择资料"));
    CHECK(child<QLabel>(*scene.view, "LoomAiToolSummary")->text().contains("读取 test.txt"));
    CHECK(child<QLabel>(*scene.view, "LoomAiToolSummary")->text().count(run.endpoint) == 1);
    CHECK(child<QLabel>(*scene.view, "LoomAiToolSummary")->text().count(run.model) == 1);
    auto* allow = scene.button("LoomAiAllowTool");
    QTest::mousePress(allow, Qt::LeftButton);
    CHECK(allow->isDown());
    port.state.turns.first().pendingActionId = "other";
    port.publish();
    QTest::mouseRelease(allow, Qt::LeftButton);
    wait();
    CHECK(port.decisions == 0 && allow->isEnabled());
    port.state.turns = {run};
    port.publish();
    QTest::mousePress(allow, Qt::LeftButton);
    port.state.turns.first().pendingActionSummary = "读取另一个文件";
    port.publish();
    QTest::mouseRelease(allow, Qt::LeftButton);
    wait();
    CHECK(port.decisions == 0 && allow->isEnabled());
    port.state.turns = {run};
    port.publish();
    scene.button("LoomAiAllowTool")->click();
    scene.button("LoomAiDenyTool")->click();
    wait();
    CHECK(port.decisions == 1 && port.decisionRun == "R" && port.decisionId == "read" && port.approved);
    port.state.turns.first().pendingActionId = "next";
    port.publish();
    scene.button("LoomAiDenyTool")->click();
    wait();
    CHECK(port.decisions == 2 && !port.approved && port.decisionId == "next");
    run.running = false;
    run.answer = "**报告**\n\n[来源](https://example.invalid/path)";
    run.references = QStringList{"test.txt"};
    run.inputTokens = 13;
    run.outputTokens = 4;
    port.state.turns = {run};
    port.publish();
    wait();
    CHECK(!scene.button("LoomAiAllowTool")->isVisible());
    CHECK(child<QLabel>(*scene.view, "LoomAiTurnMetadata")->text().contains("13"));
    scene.button("LoomAiReport")->click();
    wait();
    auto* preview = child<QTextBrowser>(*scene.view, "LoomAiReportContent");
    CHECK(!preview->openLinks() && preview->toPlainText().contains("引用资料"));
    QTemporaryDir dir;
    CHECK(dir.isValid());
    scene.button("LoomAiExportPdf")->click();
    QPointer<QFileDialog> abandoned = child<QFileDialog>(*scene.view, "LoomAiReportPicker");
    abandoned->reject();
    const auto stale = dir.filePath("cancelled.pdf");
    CHECK(abandoned && !abandoned->isVisible());
    CHECK(QMetaObject::invokeMethod(abandoned, "fileSelected", Qt::DirectConnection, Q_ARG(QString, stale)));
    CHECK(!QFileInfo::exists(stale));
    for (bool pdf : {false, true}) {
        scene.button(pdf ? "LoomAiExportPdf" : "LoomAiExportMarkdown")->click();
        if (abandoned) {
            CHECK(QMetaObject::invokeMethod(abandoned, "fileSelected", Qt::DirectConnection, Q_ARG(QString, stale)));
            CHECK(!QFileInfo::exists(stale));
        }
        wait();
        auto* picker = child<QFileDialog>(*scene.view, "LoomAiReportPicker");
        const auto path = dir.filePath(pdf ? "report.pdf" : "report.md");
        CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)));
        picker->reject();
        wait();
        QFile result(path);
        CHECK(result.open(QIODevice::ReadOnly));
        const auto bytes = result.readAll();
        CHECK(pdf ? bytes.startsWith("%PDF") && !bytes.contains("example.invalid") :
                    bytes.contains("**报告**") && bytes.contains("test.txt"));
    }
    port.state.turns.first().answer = "更新后的结果";
    port.state.agentAvailable = false;
    port.publish();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiReportPreview"));
    scene.editor()->setPlainText("直接问答");
    CHECK(!scene.button("LoomAiSend")->isEnabled());
    mode->click();
    CHECK(mode->isHidden() && scene.button("LoomAiSend")->isEnabled());
    scene.button("LoomAiDirectory")->click();
    wait();
    auto* list = child<QListWidget>(*scene.view, "LoomAiMessageList");
    CHECK(list->count() == 2);
    auto* find = child<QLineEdit>(*scene.view, "LoomAiFindText");
    find->setText("结果");
    CHECK(list->count() == 1);
    QTest::keyClick(find, Qt::Key_Return);
    wait();
    CHECK(child<QTextBrowser>(*scene.view, "LoomAiReply")->textCursor().selectedText() == "结果");
}

struct SearchSkillStub final : WorkspaceSearchSkillSessionPort {
    QString current = "harness:1";
    QStringList generations;
    QVector<SubmitIntent> submissions;
    pr::Promise<void> acceptance;
    QString generation() const override { return current; }
    pr::Task<void> submitSkill(SubmitIntent intent, QString tool) override
    {
        submissions.append(std::move(intent));
        generations.append(tool);
        return acceptance.task();
    }
};

void searchSkill()
{
    BrowserStub browser;
    pr::CancellationSource lifetime;
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    auto& route = scene.models->route;
    const auto older = skillPresetId(workspaceSearchSkillId, "1.0.0", QString(64, 'a'), "Older skill");
    const auto chosen = skillPresetId(workspaceSearchSkillId, "2.0.0", QString(64, 'b'), "New skill");
    state.presets = {{older, "检索审阅"}, {chosen, "检索审阅"}};
    state.selectedId = "A";
    state.selectedWorkspaceId = "ws";
    state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
    state.agentAvailable = state.searchAvailable = true;
    state.historyApproval = "sensitive-history";
    session.publish();
    auto skill = std::make_shared<SearchSkillStub>();
    auto provider = scene.services.stage<WorkspaceSearchSkillSessionPort>({workspaceSearchSkillSessionKey}, skill).value();
    CHECK(provider.publish().hasValue());
    const auto bind = [&] {
        scene.view->bindSearchSkills(scene.services.find<WorkspaceSearchSkillSessionPort>({workspaceSearchSkillSessionKey}).value());
    };
    const auto menu = [&](bool select) {
        scene.button("LoomAiMore")->click();
        wait();
        auto* actions = child<QMenu>(*scene.view, "LoomAiActions");
        const auto entries = actions->findChildren<QAction*>("LoomAiWorkspaceSearchSkill");
        if (select) {
            CHECK(entries.size() == 2 && entries.first()->data().toString() == older);
            auto* action = entries.last();
            CHECK(action->data().toString() == chosen && action->text().contains("loom.workspace-search-review@2.0.0"));
            CHECK(action->isEnabled());
            action->trigger();
        }
        actions->close();
        wait();
        return entries.size();
    };
    auto* editor = scene.editor();
    auto* send = scene.button("LoomAiSend");
    const auto command = [&](const QString& input) {
        editor->setPlainText(input);
        send->click();
        wait();
    };
    const auto consent = [&] { return scene.view->findChild<QDialog*>("LoomAiApproveSearchSkill"); };
    const auto startReview = [&] {
        command("查找项目中的版本号");
        CHECK(consent() && consent()->isVisible() && consent()->toolTip() == chosen);
        CHECK(!scene.view->findChild<QDialog*>("LoomAiHistoryConsent"));
    };
    const auto accept = [&] {
        scene.button("LoomAiApprove")->click();
        wait();
        CHECK(!consent());
    };

    CHECK(menu(false) == 0);
    bind();
    CHECK(menu(false) == 0); // Files has not mounted.
    scene.view->files()->mount(browser, lifetime.token());
    scene.view->resize(425, 486);
    scene.button("LoomAiFiles")->click();
    wait();
    browser.callbacks.directorySelected(browser.scope.revision, "subdir");
    scene.button("LoomAiSearchInDirectory")->click();
    wait();
    scene.view->bindSearchSkills({});
    CHECK(menu(false) == 0);
    command("/loom.workspace-search-review@2.0.0");
    CHECK(session.submissions.isEmpty() && !consent() && editor->toPlainText().startsWith("/"));
    bind();
    skill->current.clear();
    CHECK(menu(false) == 0);
    skill->current = "harness:1";
    command("/loom.workspace-search-review");
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->text().contains("多项同名"));
    CHECK(menu(true) == 2);
    startReview();
    const auto text = child<QLabel>(*consent(), "LoomAiConfirmMessage")->text();
    CHECK(text.contains("loom.workspace-search-review@2.0.0") && text.contains("subdir") &&
          text.contains("仅发送本轮") && text.contains("单独批准") && text.contains("不能读取原文件") &&
          text.contains(route.model) && text.contains(route.endpoint));
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(editor->toPlainText() == "查找项目中的版本号" && skill->submissions.isEmpty());

    startReview();
    ++route.revision;
    accept();
    CHECK(skill->submissions.isEmpty());
    startReview();
    skill->current = "harness:2";
    accept();
    CHECK(skill->submissions.isEmpty() && editor->toPlainText() == "查找项目中的版本号");
    command("/loom.workspace-search-review@2.0.0");
    CHECK(editor->toPlainText().isEmpty());
    startReview();
    scene.view->bindSearchSkills({});
    bind();
    wait();
    CHECK(!consent() && !send->isEnabled() && skill->submissions.isEmpty());
    menu(true);
    startReview();
    state.presets.removeLast();
    session.publish();
    wait();
    CHECK(!consent() && !send->isEnabled());
    state.presets.append({chosen, "检索审阅"});
    session.publish();
    CHECK(!send->isEnabled());
    menu(true);
    startReview();
    scene.view->hide();
    wait();
    CHECK(!consent());
    scene.view->show();
    wait();
    startReview();
    accept();
    send->click();
    wait();
    CHECK(skill->submissions.size() == 1 && skill->generations.first() == "harness:2");
    CHECK(session.submissions.isEmpty() && editor->isReadOnly());
    const auto intent = skill->submissions.first();
    CHECK(intent.sessionId == "A" && intent.workspaceId == "ws" && intent.presetId == chosen && intent.agent &&
          intent.currentOnly && intent.historyApproval.isEmpty() && !intent.file && !intent.image && !intent.document &&
          !intent.submissionId.isEmpty() && intent.text == "查找项目中的版本号" && intent.route.revision == route.revision &&
          intent.search && intent.search->workspaceId == "ws" && intent.search->rootIdentity == "verified" &&
          intent.search->relativeDirectory == "subdir");
    skill->acceptance.reject(pr::makeError(pr::ErrorCode::ConfigConflict, "拒绝旧技能"));
    wait();
    CHECK(editor->toPlainText() == intent.text && send->isEnabled());
    skill->acceptance = pr::Promise<void>();
    startReview();
    accept();
    CHECK(skill->submissions.size() == 2 && skill->submissions.last().submissionId != intent.submissionId);
    skill->acceptance.resolve();
    wait();
    CHECK(editor->toPlainText().isEmpty() && !scene.button("LoomAiRemoveAttachment")->isVisible());

    SessionTurn pending{"search-skill", intent.text, {}};
    pending.agent = pending.running = true;
    pending.presetId = chosen;
    pending.pendingActionId = "literal";
    pending.pendingActionSummary = "检索 subdir";
    state.turns = {pending};
    session.publish();
    wait();
    scene.button("LoomAiAllowTool")->click();
    wait();
    CHECK(session.decisions == 1 && session.approved && session.decisionRun == "search-skill" && session.decisionId == "literal");
    state.turns.clear();
    session.publish();
    menu(true);
    startReview();
    state.workspaces[0].rootIdentity = "replaced";
    session.publish();
    wait();
    CHECK(!consent() && !send->isEnabled() && editor->toPlainText() == intent.text);
    menu(true);
    startReview();
    state.selectedId = "B";
    session.publish();
    wait();
    CHECK(!consent() && skill->submissions.size() == 2 && session.submissions.isEmpty());
    scene.view->bindSearchSkills({});
    (void)provider.retire();
    (void)provider.release();
}

void search()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto browser = std::make_shared<BrowserStub>();
    pr::CancellationSource lifetime;
    scene.view->files()->mount(*browser, lifetime.token());
    port.state.selectedWorkspaceId = "ws";
    port.state.selectedId = "A";
    port.state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
    port.state.agentAvailable = true;
    port.state.searchAvailable = true;
    port.publish();
    scene.view->resize(425, 486);
    scene.button("LoomAiFiles")->click();
    wait();
    browser->callbacks.directorySelected(browser->scope.revision, "subdir");
    CHECK(scene.button("LoomAiSearchInDirectory")->isVisible());
    scene.button("LoomAiSearchInDirectory")->click();
    wait();
    CHECK(scene.editor()->isVisible() && scene.button("LoomAiMode")->isChecked());
    scene.editor()->setPlainText("查找词条");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiConfirmMessage")->text().contains("subdir"));
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.size() == 1);
    const auto& intent = port.submissions.first();
    CHECK(intent.search && intent.agent && !intent.file && !intent.image);
    CHECK(intent.search->workspaceId == "ws" && intent.search->rootIdentity == "verified");
    CHECK(intent.search->relativeDirectory == "subdir");
    port.acceptance.resolve();
    wait();
    CHECK(!scene.button("LoomAiRemoveAttachment")->isVisible());
    const auto digest = workspaceSearchScopeDigest({"ws", {"D:/workspace", "verified"}, "subdir"});
    QJsonObject match{{"file", "subdir/test.txt"}, {"line", 1}, {"sha256", QString(64, 'a')}};
    QJsonObject metadata{{"version", 1}, {"workspace", "ws"}, {"query", "test"}, {"directory", "subdir"},
                         {"scope_sha256", QString::fromLatin1(digest)}, {"truncated", true},
                         {"skipped_files", 0}, {"hits", QJsonArray{match}}};
    SessionTurn turn{"search", "查找词条", "结果"};
    turn.searchMetadata = QString::fromUtf8(QJsonDocument(metadata).toJson(QJsonDocument::Compact));
    turn.hasSearchArtifact = true;
    turn.agent = true;
    match.insert("excerpt", "A test");
    auto other = match;
    other.insert("file", "subdir/second.txt");
    other.insert("excerpt", "second test");
    const QJsonObject result{{"kind", "literal"}, {"truncated", false}, {"skipped_files", 0},
                             {"hits", QJsonArray{match, other}}};
    port.artifact.body = QJsonDocument(result).toJson(QJsonDocument::Compact);
    port.artifact.sha256 = workspaceSearchArtifactDigest(port.artifact.body);
    port.state.turns = {turn};
    port.publish();
    wait();
    scene.button("LoomAiSearchResults")->click();
    wait();
    CHECK(port.searchRequests == 1);
    port.state.selectedId = "B";
    port.state.turns.clear();
    port.publish();
    port.searchReady.resolve();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiWorkspaceSearchResults"));
    port.state.selectedId = "A";
    port.state.turns = {turn};
    port.publish();
    scene.button("LoomAiSearchResults")->click();
    wait();
    auto* hits = child<QListWidget>(*scene.view, "LoomAiWorkspaceSearchResultRows");
    CHECK(hits->count() == 2);
    hits->setCurrentRow(1);
    CHECK(child<QPlainTextEdit>(*scene.view, "LoomAiWorkspaceSearchResultExcerpt")->toPlainText() == "second test");
    scene.button("LoomAiOpenWorkspaceSearchMatch")->click();
    wait();
    CHECK(browser->opened == "subdir/second.txt" && browser->query == "test");
    scene.button("LoomAiFiles")->click();
    wait();
    browser->opened.clear();
    port.state.workspaces[0].rootIdentity = "changed";
    port.artifact.sha256 = QByteArray(64, '0');
    port.publish();
    scene.button("LoomAiSearchResults")->click();
    wait();
    CHECK(child<QListWidget>(*scene.view, "LoomAiWorkspaceSearchResultRows")->count() == 1);
    scene.button("LoomAiOpenWorkspaceSearchMatch")->click();
    wait();
    CHECK(browser->opened.isEmpty() && child<QLabel>(*scene.view, "LoomAiError")->isVisible());
    scene.view->files()->detach();
}

struct DirectoryStub final : WorkspaceFilesPort {
    QStringList requested;
    QString nested = "manual";
    pr::Task<void> identify(QString, pr::CancellationToken, std::shared_ptr<WorkspaceRoot>) override
    { throw std::runtime_error("unexpected root change"); }
    pr::Task<void> readText(WorkspaceRoot, QString, QByteArray, pr::CancellationToken,
                            std::shared_ptr<WorkspaceText>) override
    { throw std::runtime_error("unexpected text read"); }
    pr::Task<void> list(WorkspaceRoot root, QString relative, pr::CancellationToken,
                        std::shared_ptr<WorkspaceListing> out) override
    {
        CHECK(root.identity == "verified");
        requested.append(relative);
        out->entries = {{"../escape", true}, {"private.txt", false}, {relative.isEmpty() ? QString("docs") : nested, true}};
        return pr::completedTask();
    }
};

struct ReferenceService final : DirectoryReferenceSessionPort {
    QVector<SubmitIntent> sent;
    QVector<DirectoryReference> refs;
    pr::CancellationToken cancellation;
    pr::Promise<void> response;
    pr::Task<void> submitWithDirectories(SubmitIntent request, QVector<DirectoryReference> directories,
                                         pr::CancellationToken token) override
    {
        sent.append(std::move(request));
        refs = std::move(directories);
        cancellation = token;
        return response.task();
    }
};

void directoryReferences()
{
    BrowserStub browser;
    pr::CancellationSource lifetime;
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    auto refs = std::make_shared<ReferenceService>();
    auto provider = scene.services.stage<DirectoryReferenceSessionPort>({directoryReferenceSessionKey}, refs).value();
    auto directory = std::make_shared<DirectoryStub>();
    directory->nested = "Sprint Notes";
    auto files = scene.services.stage<WorkspaceFilesPort>({workspaceFilesKey}, directory).value();
    CHECK(provider.publish().hasValue() && files.publish().hasValue());
    auto attach = [&] {
        scene.view->bindDirectoryReferences(scene.services.find<DirectoryReferenceSessionPort>({directoryReferenceSessionKey}).value());
    };
    auto mount = [&] {
        scene.view->files()->mount(browser, lifetime.token(), scene.services.find<WorkspaceFilesPort>({workspaceFilesKey}).value());
    };
    auto* editor = scene.editor();
    auto* choices = child<QListWidget>(*scene.view, "LoomAiComposerMenu");
    auto* send = scene.button("LoomAiSend");
    state.selectedWorkspaceId = "ws";
    state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
    state.selectedId = "A";
    session.publish();
    mount();
    auto focus = [&] {
        scene.view->activateWindow();
        editor->setFocus();
        editor->moveCursor(QTextCursor::End);
        wait();
    };
    focus();
    editor->insertPlainText("@do");
    wait();
    CHECK(choices->isHidden() && directory->requested.isEmpty());
    editor->clear();
    attach();
    const auto select = [&](bool nested) {
        focus();
        editor->insertPlainText("@do");
        wait();
        CHECK(choices->isVisible() && choices->count() == 1 && choices->currentItem()->text() == "docs/");
        if (nested) {
            QTest::keyClick(editor, Qt::Key_Tab);
            wait();
            CHECK(choices->currentItem()->text() == "Sprint Notes/");
        }
        QTest::keyClick(editor, Qt::Key_Return);
        wait();
        CHECK(!editor->extraSelections().isEmpty() && !scene.button("LoomAiRemoveAttachment")->isVisible());
    };
    editor->setPlainText("请说明 ");
    select(true);
    select(false);
    select(false);
    CHECK(editor->extraSelections().size() == 3 && !scene.button("LoomAiMode")->isChecked());
    editor->moveCursor(QTextCursor::Start);
    editor->insertPlainText("先");
    const QString prompt = "先请说明 @\"docs/Sprint Notes/\" @docs/ @docs/";
    CHECK(editor->toPlainText().trimmed() == prompt && session.submissions.isEmpty() && refs->sent.isEmpty());
    CHECK(editor->extraSelections().first().cursor.selectedText() == "@\"docs/Sprint Notes/\"");
    send->click();
    wait();
    CHECK(refs->sent.size() == 1 && refs->sent.first().text == prompt && !refs->sent.first().agent &&
          !refs->sent.first().search && !refs->sent.first().file && !refs->sent.first().document &&
          refs->refs.size() == 2 && refs->refs.first().relativeDirectory == "docs/Sprint Notes" &&
          refs->refs.first().workspaceId == "ws" && refs->refs.first().rootIdentity == "verified" &&
          refs->refs.last().relativeDirectory == "docs" && editor->isReadOnly());
    auto fail = [&] {
        refs->response.reject(pr::makeError(pr::ErrorCode::InvalidArgument, "目录引用已失效。草稿已保留。"));
        wait();
        refs->response = pr::Promise<void>();
    };
    state.selectedId = "B";
    session.publish();
    CHECK(refs->cancellation.isCancellationRequested() && editor->toPlainText().isEmpty());
    fail();
    CHECK(!child<QLabel>(*scene.view, "LoomAiError")->isVisible());
    editor->setPlainText("留在 B");
    state.selectedId = "A";
    session.publish();
    CHECK(editor->toPlainText().trimmed() == prompt && editor->extraSelections().size() == 3);
    send->click();
    wait();
    CHECK(refs->sent.size() == 2);
    scene.view->hide();
    CHECK(refs->cancellation.isCancellationRequested());
    fail();
    scene.view->show();
    wait();
    CHECK(editor->toPlainText().trimmed() == prompt && !editor->isReadOnly());
    send->click();
    wait();
    CHECK(refs->sent.size() == 3);
    scene.view->bindDirectoryReferences({});
    CHECK(refs->cancellation.isCancellationRequested());
    fail();
    send->click();
    wait();
    CHECK(session.submissions.isEmpty() && refs->sent.size() == 3);
    attach();
    state.workspaces[0].rootIdentity = "different";
    session.publish();
    send->click();
    wait();
    CHECK(editor->toPlainText().trimmed() == prompt && refs->sent.size() == 3 && session.submissions.isEmpty());
    state.workspaces[0].rootIdentity = "verified";
    session.publish();
    scene.button("LoomAiFiles")->click();
    wait();
    browser.callbacks.attachmentSelected(browser.scope.revision, "file.md", QByteArray(64, 'a'));
    send->click();
    wait();
    CHECK(child<QDialog>(*scene.view, "LoomAiApproveAttachment")->isVisible() && refs->sent.size() == 3);
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(refs->sent.size() == 4 && refs->sent.last().file &&
          refs->sent.last().file->approvedEndpoint == scene.models->route.endpoint);
    auto* stop = scene.button("LoomAiStop");
    CHECK(stop->isVisible() && stop->isEnabled() && stop->toolTip().contains("目录校验"));
    stop->click();
    CHECK(!stop->isEnabled() && refs->cancellation.isCancellationRequested() && session.cancelRun.isEmpty());
    fail();
    CHECK(editor->toPlainText().trimmed() == prompt && scene.button("LoomAiRemoveAttachment")->isVisible());
    send->click();
    wait();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(refs->sent.size() == 5 && !refs->cancellation.isCancellationRequested());
    refs->response.resolve();
    wait();
    CHECK(editor->toPlainText().isEmpty() && editor->extraSelections().isEmpty());

    // Editing inside or joining the token to another word removes only the affected binding.
    select(false);
    select(false);
    auto cursor = editor->extraSelections().last().cursor;
    cursor.setPosition(cursor.selectionStart() + 2);
    cursor.insertText("x");
    CHECK(editor->extraSelections().size() == 1);
    cursor.setPosition(0);
    cursor.insertText("x");
    CHECK(editor->extraSelections().isEmpty());
    scene.view->files()->detach();
    editor->setPlainText("literal @docs/");
    send->click();
    wait();
    CHECK(session.submissions.size() == 1 && session.submissions.first().text == "literal @docs/" &&
          !session.submissions.first().search && !session.submissions.first().agent);
    session.acceptance.resolve();
    wait();
    state.selectedId = "B";
    session.publish();
    CHECK(editor->toPlainText() == "留在 B");
    scene.view->bindDirectoryReferences({});
    (void)provider.retire();
    (void)provider.release();
    (void)files.retire();
    (void)files.release();
}

struct MaterialStub final : MaterialPreviewSessionPort {
    QVector<MaterialReference> entries;
    QVector<MaterialReference> requests;
    QByteArray bytes;
    pr::Promise<void> response;
    QVector<MaterialReference> materials(QString) const override { return entries; }
    pr::Task<void> preview(MaterialReference ref, std::shared_ptr<QByteArray> output) override
    {
        requests.append(ref);
        *output = bytes;
        return response.task();
    }
};

void materialPreview()
{
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    auto materials = std::make_shared<MaterialStub>();
    auto provider = scene.services.stage<MaterialPreviewSessionPort>({materialPreviewSessionKey}, materials).value();
    CHECK(provider.publish().hasValue());
    const auto bind = [&] {
        scene.view->bindMaterialPreviews(scene.services.find<MaterialPreviewSessionPort>({materialPreviewSessionKey}).value());
    };
    const auto buttons = [&] { return scene.view->findChildren<QPushButton*>("LoomAiMaterialReference"); };
    const auto button = [&](const QString& id, const QString& side) -> QPushButton* {
        for (auto* button : buttons()) {
            if (button->property("runId") == "r" && button->property("materialId") == id &&
                button->property("side") == side && button->isVisible()) return button;
        }
        return nullptr;
    };
    const auto dialog = [&] { return scene.view->findChild<QDialog*>("LoomAiReferencePreview"); };
    const auto text = [&] { return scene.view->findChild<QPlainTextEdit*>("LoomAiReferenceText"); };
    const auto resolve = [&] {
        materials->response.resolve();
        wait();
        materials->response = pr::Promise<void>();
    };
    auto digest = [](const QByteArray& bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(); };
    const QByteArray approved = "<b>提交时的原文</b>\n![图](file:///blocked)";
    MaterialReference first{"history", "A", "r", "m1", "a&b.txt", digest(approved), true};
    MaterialReference second{"history", "A", "r", "m2", "empty.txt", digest({}), false};
    auto foreign = first;
    foreign.sessionId = "B";
    materials->entries = {first, second, foreign};
    SessionTurn turn{"r", "问题", "回答"};
    turn.materialName = first.name;
    turn.references = QStringList{"m1"};
    state.turns = {turn};
    state.selectedId = "A";
    state.sessions = {{"A", "会话 A", "ws"}};
    state.selectedWorkspaceId = "ws";
    session.publish();
    CHECK(buttons().isEmpty());
    bind();
    wait();
    CHECK(buttons().size() == 3 && button("m1", "prompt") && button("m1", "answer") && button("m2", "prompt") &&
          !button("m2", "answer") && materials->requests.isEmpty());
    scene.editor()->setPlainText("保留草稿");
    materials->bytes = approved;
    button("m1", "answer")->click();
    wait();
    CHECK(dialog() && !text() && materials->requests.size() == 1 &&
          materials->requests.last().materialId == first.materialId && materials->requests.last().sha256 == first.sha256);
    resolve();
    CHECK(text() && text()->isReadOnly() && text()->toPlainText().toUtf8() == approved);
    CHECK(child<QLabel>(*dialog(), "LoomAiReferenceDigest")->text().contains(QString::fromLatin1(first.sha256)));
    dialog()->reject();
    wait();
    scene.button("LoomAiReport")->click();
    wait();
    const auto report = child<QTextBrowser>(*scene.view, "LoomAiReportContent")->toPlainText();
    CHECK(report.contains("a&b.txt · m1") && !report.contains("empty.txt") && !report.contains("提交时的原文"));
    child<QDialog>(*scene.view, "LoomAiReportPreview")->reject();
    wait();
    materials->bytes = "unverified body";
    button("m1", "prompt")->click();
    wait();
    resolve();
    CHECK(!text() && child<QLabel>(*dialog(), "LoomAiReferenceStatus")->text().contains("无法核实"));
    dialog()->reject();
    wait();
    materials->bytes.clear();
    button("m2", "prompt")->click();
    wait();
    resolve();
    CHECK(text() && text()->isReadOnly() && text()->toPlainText().isEmpty());
    state.sessions[0].archived = true;
    session.publish();
    wait();
    CHECK(!dialog() && scene.editor()->isReadOnly() && scene.editor()->toPlainText() == "保留草稿");
    materials->bytes = approved;
    button("m1", "answer")->click();
    wait();
    resolve();
    CHECK(text() && text()->isReadOnly());
    dialog()->reject();
    wait();
    button("m1", "prompt")->click();
    wait();
    materials->entries[0].sha256 = digest("different");
    session.publish();
    resolve();
    CHECK(!dialog() && !text());
    materials->entries[0] = first;
    session.publish();
    wait();
    button("m1", "answer")->click();
    wait();
    scene.view->bindMaterialPreviews({});
    bind();
    resolve();
    CHECK(!dialog() && !text());
    button("m1", "prompt")->click();
    wait();
    state.selectedId = "C";
    state.turns.clear();
    session.publish();
    resolve();
    CHECK(!dialog() && !text() && buttons().isEmpty() && session.submissions.isEmpty());
    scene.view->bindMaterialPreviews({});
    (void)provider.retire();
    (void)provider.release();
}

struct FileReviewStub final : WorkspaceReviewSessionPort {
    QString generation;
    QVector<WorkspaceReviewInfo> rows, previews;
    QVector<SubmitIntent> sent;
    WorkspaceReviewGrant grant;
    QVector<DirectoryReference> refs;
    pr::CancellationToken cancellation;
    pr::Promise<void> accepted, loaded;
    WorkspaceReviewReport report;

    QString reviewGeneration() const override { return generation; }
    pr::Task<void> submitWithReview(SubmitIntent input, WorkspaceReviewGrant scope,
                                   QVector<DirectoryReference> directories, pr::CancellationToken token) override
    {
        sent.append(std::move(input));
        grant = std::move(scope);
        refs = std::move(directories);
        cancellation = token;
        return accepted.task();
    }
    QVector<WorkspaceReviewInfo> reviews(QString) const override { return rows; }
    pr::Task<void> previewReview(WorkspaceReviewInfo item, std::shared_ptr<WorkspaceReviewReport> data) override
    {
        previews.append(std::move(item));
        *data = report;
        return loaded.task();
    }
};

struct FileReviewScene : Scene {
    SessionsStub& port = *sessions;
    SessionSnapshot& state = port.state;
    std::shared_ptr<FileReviewStub> service = std::make_shared<FileReviewStub>();
    pr::ProviderHandle provider = services.stage<WorkspaceReviewSessionPort>({workspaceReviewSessionKey}, service).value();
    QCheckBox* check = child<QCheckBox>(*view, "LoomAiReviewThisTurn");

    FileReviewScene()
    {
        CHECK(check->isHidden());
        CHECK(provider.publish().hasValue());
        view->bindWorkspaceReviews(services.find<WorkspaceReviewSessionPort>({workspaceReviewSessionKey}).value());
        CHECK(check->isHidden());
        state.selectedId = "A";
        state.sessions = {{"A", "会话", "ws"}};
        state.selectedWorkspaceId = "ws";
        state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
        port.publish();
        CHECK(check->isHidden());
        service->generation = "files:1";
        port.publish();
        CHECK(check->isVisible() && check->isEnabled() && !check->isChecked());
    }
    ~FileReviewScene()
    {
        view->bindWorkspaceReviews({});
        (void)provider.retire();
        (void)provider.release();
    }
    void fail()
    {
        service->accepted.reject(pr::makeError(pr::ErrorCode::InvalidArgument, "未受理"));
        wait();
        service->accepted = pr::Promise<void>();
    }
};

void workspaceReview()
{
    FileReviewScene scene;
    auto* check = scene.check;
    auto* notice = child<QLabel>(*scene.view, "LoomAiWorkspaceReviewNotice");
    auto* editor = scene.editor();
    const auto send = [&] { scene.button("LoomAiSend")->click(); wait(); };
    auto& port = scene.port;
    auto& state = port.state;
    auto& service = *scene.service;
    CHECK(!state.agentAvailable && notice->isHidden());
    state.workspaces[0].rootIdentity.clear();
    port.publish();
    CHECK(check->isHidden());
    state.workspaces[0].rootIdentity = "verified";
    port.publish();
    check->click();
    CHECK(notice->isVisible() && notice->text().contains("workspace") && notice->text().contains("隐藏") &&
          notice->text().contains("忽略") && notice->text().contains(".git") && notice->text().contains("不会发送给模型"));
    editor->setPlainText("普通问答");
    service.generation = "files:2";
    send();
    CHECK(!check->isChecked() && notice->isHidden() && editor->toPlainText() == "普通问答" &&
          service.sent.isEmpty() && port.submissions.isEmpty());
    check->click();
    send();
    send();
    CHECK(service.sent.size() == 1 && service.sent.last().text == "普通问答" && !service.sent.last().agent &&
          service.grant.workspaceId == "ws" && service.grant.rootIdentity == "verified" &&
          service.grant.generation == "files:2" && service.refs.isEmpty() && !check->isEnabled());
    scene.fail();
    CHECK(check->isEnabled() && check->isChecked() && editor->toPlainText() == "普通问答");
    send();
    service.accepted.resolve();
    wait();
    CHECK(service.sent.size() == 2 && !check->isChecked() && notice->isHidden() && editor->toPlainText().isEmpty());
    editor->setPlainText("第二轮");
    send();
    CHECK(port.submissions.size() == 1 && service.sent.size() == 2);
    port.acceptance.resolve();
    wait();
    state.agentAvailable = true;
    state.presets = {{"plan", "计划"}};
    port.publish();
    scene.button("LoomAiMode")->click();
    CHECK(check->isVisible() && scene.button("LoomAiMode")->isChecked());
    check->click();
    editor->setPlainText("普通 Agent");
    service.accepted = pr::Promise<void>();
    send();
    CHECK(service.sent.size() == 3 && service.sent.last().agent && service.sent.last().presetId.isEmpty());
    state.turns = {{"r", "普通 Agent", {}, {}, true}};
    port.publish();
    service.accepted.resolve();
    // 运行快照先禁用控件，受理回执再撤销本轮授权，等两个异步条件都成立。
    CHECK(QTest::qWaitFor([&] { return !check->isEnabled() && !check->isChecked(); }));
    scene.button("LoomAiStop")->click();
    CHECK(QTest::qWaitFor([&] { return port.cancelRun == "r"; }));
    state.turns.clear();
    port.publish();
    check->click();
    editor->setPlainText("/plan");
    send();
    CHECK(check->isHidden() && !check->isChecked() && service.sent.size() == 3);
    scene.button("LoomAiMode")->click();
    CHECK(check->isVisible());
    check->click();
    state.sessions.first().archived = true;
    port.publish();
    CHECK(!check->isChecked() && check->isHidden());
}

void workspaceReviewConsent()
{
    BrowserStub browser;
    pr::CancellationSource lifetime;
    FileReviewScene scene;
    auto& service = *scene.service;
    auto& state = scene.state;
    auto* check = scene.check;
    auto* editor = scene.editor();
    const auto send = [&] { scene.button("LoomAiSend")->click(); wait(); };
    check->click();
    state.workspaces[0].rootIdentity = "different";
    scene.port.publish();
    CHECK(!check->isChecked());
    state.workspaces[0].rootIdentity = "verified";
    state.historyApproval = "review-history";
    scene.port.publish();
    check->click();
    editor->setPlainText("请解释");
    send();
    CHECK(child<QDialog>(*scene.view, "LoomAiHistoryConsent")->isVisible());
    service.generation = "files:2";
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(!check->isChecked() && service.sent.isEmpty() && scene.port.submissions.isEmpty());
    state.historyApproval.clear();
    scene.port.publish();
    check->click();
    send();
    scene.view->hide();
    CHECK(service.cancellation.isCancellationRequested() && !check->isChecked());
    scene.fail();
    scene.view->show();
    check->click();
    send();
    state.selectedId = "B";
    scene.port.publish();
    CHECK(service.cancellation.isCancellationRequested() && !check->isChecked() && editor->toPlainText().isEmpty());
    scene.fail();
    state.selectedId = "A";
    scene.port.publish();
    CHECK(editor->toPlainText() == "请解释");
    auto refs = std::make_shared<ReferenceService>();
    auto provider = scene.services.stage<DirectoryReferenceSessionPort>({directoryReferenceSessionKey}, refs).value();
    auto files = scene.services.stage<WorkspaceFilesPort>({workspaceFilesKey}, std::make_shared<DirectoryStub>()).value();
    CHECK(provider.publish().hasValue() && files.publish().hasValue());
    scene.view->bindDirectoryReferences(scene.services.find<DirectoryReferenceSessionPort>({directoryReferenceSessionKey}).value());
    scene.view->files()->mount(browser, lifetime.token(), scene.services.find<WorkspaceFilesPort>({workspaceFilesKey}).value());
    scene.focusEditor();
    editor->moveCursor(QTextCursor::End);
    editor->insertPlainText(" @do");
    auto* candidates = child<QListWidget>(*scene.view, "LoomAiComposerMenu");
    CHECK(QTest::qWaitFor([&] { return candidates->isVisible() && candidates->currentItem() &&
                                      candidates->currentItem()->text() == "docs/"; }));
    QTest::keyClick(editor, Qt::Key_Return);
    CHECK(QTest::qWaitFor([&] { return editor->toPlainText().trimmed() == "请解释 @docs/"; }));
    scene.button("LoomAiFiles")->click();
    wait();
    browser.callbacks.attachmentSelected(browser.scope.revision, "file.md", QByteArray(64, 'a'));
    check->click();
    send();
    auto* message = child<QLabel>(*scene.view, "LoomAiConfirmMessage");
    CHECK(message->text().contains("file.md") && message->text().contains(".git") && service.sent.size() == 2);
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(service.sent.size() == 2 && check->isChecked());
    send();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(service.sent.size() == 3 && service.sent.last().file &&
          service.sent.last().file->approvedEndpoint == scene.models->route.endpoint &&
          service.refs.size() == 1 && service.refs.first().relativeDirectory == "docs" &&
          refs->sent.isEmpty() && scene.port.submissions.isEmpty());
    scene.button("LoomAiStop")->click();
    CHECK(service.cancellation.isCancellationRequested() && !check->isChecked() && scene.port.cancelRun.isEmpty());
    scene.fail();
    check->click();
    send();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(service.sent.size() == 4 && !service.cancellation.isCancellationRequested());
    scene.view->bindWorkspaceReviews({});
    CHECK(service.cancellation.isCancellationRequested() && check->isHidden() && !check->isChecked());
    scene.fail();
    CHECK(editor->toPlainText().trimmed() == "请解释 @docs/" && scene.button("LoomAiRemoveAttachment")->isVisible());
    scene.view->files()->detach();
    scene.view->bindDirectoryReferences({});
    (void)provider.retire();
    (void)files.retire();
    (void)provider.release();
    (void)files.release();
}

void workspaceReviewHistory()
{
    FileReviewScene scene;
    auto& service = *scene.service;
    auto& state = scene.state;
    const QString data = R"({"state":"complete","startedAtUtcMs":1700000000000,"endedAtUtcMs":1700000060000,
        "files":[{"path":"docs/old.txt","kind":"modified","added":1,"removed":1,"truncated":false},
                 {"path":".notes","kind":"added","added":2,"removed":0,"truncated":true},
                 {"path":"gone.txt","kind":"removed","added":0,"removed":1,"truncated":false}]})";
    service.rows = {{"history", "A", "r", data, true}, {"history", "B", "r", "foreign", true},
                    {"history", "A", "other", data, true}};
    service.report.changes = {
        {"docs/old.txt", WorkspaceReviewKind::Modified, 1, 1, {{"before", 1, 0}, {"<after>", 0, 1}, {"context", 2, 2}}},
        {".notes", WorkspaceReviewKind::Added, 2, 0, {{"note", 0, 1}}, true},
        {"gone.txt", WorkspaceReviewKind::Removed, 0, 1, {{"gone", 1, 0}}}};
    state.turns = {{"r", "问题", "答案"}};
    scene.port.publish();
    scene.editor()->setPlainText("不应改动的草稿");
    auto* summary = child<QLabel>(*scene.view, "LoomAiWorkspaceReviewSummary");
    CHECK(summary->textFormat() == Qt::PlainText && !summary->text().contains("before") &&
          summary->text().contains("新增 1") && summary->text().contains("修改 1") &&
          summary->text().contains("删除 1") && summary->text().contains("docs/old.txt"));
    const auto dialog = [&] { return scene.view->findChild<QDialog*>("LoomAiWorkspaceReview"); };
    const auto status = [&] { return child<QLabel>(*dialog(), "LoomAiWorkspaceReviewStatus")->text(); };
    const auto list = [&] { return child<QListWidget>(*dialog(), "LoomAiWorkspaceReviewFiles"); };
    const auto diff = [&] { return child<QPlainTextEdit>(*dialog(), "LoomAiWorkspaceReviewDiff"); };
    const auto open = [&] {
        const auto buttons = scene.view->findChildren<QPushButton*>("LoomAiOpenWorkspaceReview");
        CHECK(buttons.size() == 1 && buttons.first()->property("runId") == "r");
        buttons.first()->click();
        wait();
        CHECK(dialog() && dialog()->isVisible());
    };
    const auto close = [&] {
        scene.button("LoomAiCloseWorkspaceReview")->click();
        wait();
        CHECK(!dialog());
    };
    const auto resolve = [&] {
        service.loaded.resolve();
        wait();
        service.loaded = pr::Promise<void>();
    };
    open();
    CHECK(diff()->isHidden() && service.previews.size() == 1 && service.previews.first().metadata == data &&
          service.previews.first().sessionId == "A" && service.previews.first().historyId == "history");
    resolve();
    CHECK(status().contains("本地采集时间") &&
          status().contains(QDateTime::fromMSecsSinceEpoch(1700000000000LL).toString("yyyy-MM-dd HH:mm:ss")) &&
          status().contains(QDateTime::fromMSecsSinceEpoch(1700000060000LL).toString("yyyy-MM-dd HH:mm:ss")));
    CHECK(list()->count() == 3 && list()->item(0)->data(Qt::UserRole) == "docs/old.txt" &&
          list()->item(0)->data(Qt::UserRole + 1) == "modified" && list()->item(0)->data(Qt::UserRole + 2) == 1 &&
          list()->item(0)->data(Qt::UserRole + 3) == 1);
    CHECK(diff()->isReadOnly() && diff()->toPlainText() == "1\t\t- before\n\t1\t+ <after>\n2\t2\t  context");
    list()->setCurrentRow(1);
    CHECK(diff()->toPlainText().contains("\t1\t+ note") && diff()->toPlainText().contains("截断"));
    list()->setCurrentRow(2);
    CHECK(diff()->toPlainText() == "1\t\t- gone");
    close();
    service.report.changes[0].relativeFile = "another-file";
    open();
    resolve();
    CHECK(!diff()->toPlainText().contains("before") && list()->count() == 3);
    close();
    service.report.changes[0].relativeFile = "docs/old.txt";
    service.generation.clear();
    service.rows[0].previewAvailable = false;
    state.sessions.first().archived = true;
    scene.port.publish();
    open();
    CHECK(service.previews.size() == 2 && list()->count() == 3 && status().contains("已释放") &&
          diff()->isReadOnly() && diff()->toPlainText() == "此文件的差异正文已释放。");
    close();
    CHECK(scene.editor()->toPlainText() == "不应改动的草稿" && scene.check->isHidden());
    service.rows[0].metadata = R"({"state":"partial","files":[]})";
    scene.port.publish();
    open();
    CHECK(status().contains("部分比较") && diff()->isHidden() && list()->isHidden());
    close();
    service.rows[0].metadata = R"({"state":"unavailable","files":[]})";
    scene.port.publish();
    open();
    CHECK(status().contains("无法判断") && !status().contains("未发现"));
    close();
    service.rows[0].metadata = QString(data).replace(".notes", "../bad.txt");
    scene.port.publish();
    CHECK(!scene.view->findChild<QPushButton*>("LoomAiOpenWorkspaceReview"));
    service.rows[0].metadata = data;
    service.rows[0].previewAvailable = true;
    scene.port.publish();
    open();
    state.selectedId = "B";
    scene.port.publish();
    resolve();
    CHECK(!dialog() && !scene.view->findChild<QPushButton*>("LoomAiOpenWorkspaceReview"));
    state.selectedId = "A";
    scene.port.publish();
    open();
    scene.view->bindWorkspaceReviews({});
    resolve();
    CHECK(!dialog() && !scene.view->findChild<QPushButton*>("LoomAiOpenWorkspaceReview"));
}

void searchSkillCompletion()
{
    BrowserStub browser;
    pr::CancellationSource lifetime;
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    auto skill = std::make_shared<SearchSkillStub>();
    auto directories = std::make_shared<DirectoryStub>();
    auto provider = scene.services.stage<WorkspaceSearchSkillSessionPort>({workspaceSearchSkillSessionKey}, skill).value();
    auto listing = scene.services.stage<WorkspaceFilesPort>({workspaceFilesKey}, directories).value();
    CHECK(provider.publish().hasValue() && listing.publish().hasValue());
    scene.view->bindSearchSkills(scene.services.find<WorkspaceSearchSkillSessionPort>({workspaceSearchSkillSessionKey}).value());
    scene.view->files()->mount(browser, lifetime.token(), scene.services.find<WorkspaceFilesPort>({workspaceFilesKey}).value());
    state.agentAvailable = state.searchAvailable = true;
    state.selectedWorkspaceId = "ws";
    state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
    const auto revision = skillPresetId(workspaceSearchSkillId, "1.2.3", QString(64, 'b'), "Exact revision");
    state.presets = {{revision, "检索审阅"}};
    session.publish();
    scene.view->activateWindow();
    auto* editor = scene.editor();
    editor->setFocus();
    wait();
    editor->insertPlainText("/loom.workspace-search-review@1.2");
    wait();
    auto* choices = child<QListWidget>(*scene.view, "LoomAiComposerMenu");
    CHECK(choices->isVisible() && choices->count() == 1 && choices->item(0)->data(Qt::UserRole) == "preset:" + revision);
    QTest::keyClick(editor, Qt::Key_Return);
    wait();
    CHECK(editor->toPlainText().isEmpty() && scene.button("LoomAiMode")->toolTip().contains("@1.2.3"));
    editor->insertPlainText("检索 @do");
    wait();
    CHECK(choices->isVisible() && choices->currentItem()->text() == "docs/");
    QTest::keyClick(editor, Qt::Key_Return);
    wait();
    CHECK(editor->toPlainText().trimmed() == "检索");
    scene.button("LoomAiSend")->click();
    wait();
    auto* consent = child<QDialog>(*scene.view, "LoomAiApproveSearchSkill");
    CHECK(child<QLabel>(*consent, "LoomAiConfirmMessage")->text().contains("docs"));
    // Identical displayed version, new executable revision. The old approval must not be reusable.
    state.presets[0].id = skillPresetId(workspaceSearchSkillId, "1.2.3", QString(64, 'c'), "New revision");
    session.publish();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiApproveSearchSkill") && !scene.button("LoomAiSend")->isEnabled());
    CHECK(skill->submissions.isEmpty() && session.submissions.isEmpty());
    scene.button("LoomAiRemoveAttachment")->click();
    editor->setPlainText("/loom.workspace-search-review");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(scene.button("LoomAiMode")->toolTip().contains("@1.2.3"));
    editor->setPlainText("新会话检索");
    scene.button("LoomAiSend")->click();
    wait();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(skill->submissions.size() == 1 && skill->submissions.first().sessionId.isEmpty() &&
          skill->submissions.first().presetId == state.presets[0].id && skill->submissions.first().search &&
          skill->submissions.first().search->relativeDirectory.isEmpty());
    skill->acceptance.resolve();
    wait();
    scene.view->bindSearchSkills({});
    editor->setPlainText("/search");
    scene.button("LoomAiSend")->click();
    editor->setPlainText("普通检索");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(child<QDialog>(*scene.view, "LoomAiApproveAttachment")->isVisible());
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(session.submissions.size() == 1 && session.submissions.first().search && session.submissions.first().presetId.isEmpty());
    session.acceptance.resolve();
    wait();
    scene.view->files()->detach();
    (void)provider.retire();
    (void)provider.release();
    (void)listing.retire();
    (void)listing.release();
}

void completions()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto* editor = scene.editor();
    scene.focusEditor();
    editor->insertPlainText("/model");
    auto* choices = child<QListWidget>(*scene.view, "LoomAiComposerMenu");
    CHECK(QTest::qWaitFor([&] { return choices->isVisible() && choices->count() == 1; }));
    QTest::keyClick(editor, Qt::Key_Return);
    wait();
    CHECK(editor->toPlainText().isEmpty() && choices->isHidden());
    auto* model = child<QDialog>(*scene.view, "LoomAiModelSettings");
    CHECK(model->isVisible());
    model->reject();
    wait();
    scene.focusEditor();
    auto directory = std::make_shared<DirectoryStub>();
    auto provider = scene.services.stage<WorkspaceFilesPort>({workspaceFilesKey}, directory).value();
    CHECK(provider.publish().hasValue());
    BrowserStub browser;
    pr::CancellationSource lifetime;
    scene.view->files()->mount(browser, lifetime.token(), scene.services.find<WorkspaceFilesPort>({workspaceFilesKey}).value());
    port.state.selectedWorkspaceId = "ws";
    port.state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
    port.state.agentAvailable = true;
    port.state.searchAvailable = true;
    port.publish();
    editor->setPlainText("/search");
    scene.button("LoomAiSend")->click();
    wait();
    editor->insertPlainText("在此查找 @do");
    CHECK(QTest::qWaitFor([&] { return choices->isVisible() && choices->count() == 1 && choices->currentItem(); }));
    CHECK(choices->currentItem()->text() == "docs/");
    QTest::keyClick(editor, Qt::Key_Tab);
    CHECK(QTest::qWaitFor([&] { return choices->currentItem() && choices->currentItem()->text() == "manual/"; }));
    CHECK(directory->requested.size() == 2 && directory->requested.last() == "docs");
    QTest::keyClick(editor, Qt::Key_Return);
    wait();
    CHECK(scene.button("LoomAiMode")->isChecked());
    CHECK(scene.button("LoomAiRemoveAttachment")->accessibleName().contains("docs/manual"));
    CHECK(editor->toPlainText().trimmed() == "在此查找");
    CHECK(port.submissions.isEmpty());
    scene.view->files()->detach();
    CHECK(!scene.button("LoomAiRemoveAttachment")->isVisible());
    (void)provider.retire();
    (void)provider.release();
}

void documents()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto action = [&](const char* name) {
        scene.button("LoomAiMore")->click();
        wait();
        auto* menu = child<QMenu>(*scene.view, "LoomAiActions");
        child<QAction>(*menu, name)->trigger();
        menu->close();
        wait();
    };
    QTemporaryDir dir;
    CHECK(dir.isValid());
    auto choose = [&](const QByteArray& bytes) {
        const auto path = dir.filePath("local.md");
        QFile file(path);
        CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        action("LoomAiAddDocument");
        auto* picker = child<QFileDialog>(*scene.view, "LoomAiDocumentPicker");
        CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)));
        picker->reject();
        wait();
    };
    choose(QByteArray(32, '\0'));
    CHECK(!scene.button("LoomAiRemoveAttachment")->isVisible());
    choose("文档内容");
    CHECK(scene.button("LoomAiRemoveAttachment")->isVisible());
    scene.editor()->setPlainText("总结");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.isEmpty());
    // 挂回桌面仅恢复文字，旧文档与审批点击都不能转到新窗口。
    const QPointer<QPushButton> oldApproval = scene.button("LoomAiApprove");
    CHECK(QMetaObject::invokeMethod(oldApproval, "click", Qt::QueuedConnection));
    scene.mount();
    CHECK(!oldApproval && scene.editor()->toPlainText() == "总结");
    CHECK(!scene.button("LoomAiRemoveAttachment")->isVisible() && port.submissions.isEmpty());
    choose("文档内容");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.isEmpty());
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.size() == 1);
    auto document = port.submissions.first().document;
    CHECK(document && document->utf8 == "文档内容" && document->name == "local.md");
    CHECK(document->approvedModel == scene.models->route.model && document->approvedEndpoint == scene.models->route.endpoint);
    port.acceptance.resolve();
    wait();
    port.state.selectedId = "A";
    port.state.turns = {{"first", "问题", "完整\r\n公开回答"}, {"pending", "另一个问题", "中断", {}, false, true}};
    port.state.historyApproval = QByteArray(64, 'f');
    port.publish();
    auto excerpt = [&] {
        action("LoomAiAddExcerpt");
        auto* source = child<QPlainTextEdit>(*scene.view, "LoomAiExcerptSource");
        CHECK(source->toPlainText() == "完整\n公开回答");
        auto cursor = source->textCursor();
        cursor.setPosition(3);
        cursor.setPosition(5, QTextCursor::KeepAnchor);
        source->setTextCursor(cursor);
        scene.button("LoomAiUseExcerpt")->click();
        wait();
    };
    excerpt();
    scene.editor()->setPlainText("只引用两字");
    scene.button("LoomAiSend")->click();
    wait();
    port.state.turns.first().answer = "已更新";
    port.publish();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiApproveAttachment") && port.submissions.size() == 1);
    CHECK(!scene.button("LoomAiRemoveAttachment")->isVisible());
    port.state.turns.first().answer = "完整\n公开回答";
    port.publish();
    excerpt();
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiConfirmMessage")->text().contains("仅发送本轮问题和所选回答节录"));
    CHECK(!scene.view->findChild<QPushButton*>("LoomAiCurrentOnly"));
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.size() == 2);
    document = port.submissions.last().document;
    CHECK(document && document->name.contains("first") && document->utf8 == "公开");
    CHECK(port.submissions.last().currentOnly && port.submissions.last().historyApproval.isEmpty());
}

void historyConsent()
{
    Scene scene;
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.historyApproval = QByteArray(64, 'a');
    port.state.turns = {{"source", "问题", "可能包含资料的回答"}};
    port.state.turns.first().materialName = "old.png";
    port.state.agentAvailable = true;
    port.state.presets = {{"delegated-review", "委派审阅"}};
    port.publish();
    auto send = [&] {
        scene.button("LoomAiSend")->click();
        wait();
    };
    auto confirm = [&] {
        send();
        auto* dialog = child<QDialog>(*scene.view, "LoomAiHistoryConsent");
        const auto info = child<QLabel>(*dialog, "LoomAiConfirmMessage")->text();
        CHECK(info.contains("历史问答文字") && info.contains(scene.models->route.model) && info.contains(scene.models->route.endpoint));
        CHECK(info.contains("检索结果") && info.contains("工件"));
        CHECK(!info.contains("可能包含资料的回答"));
        CHECK(scene.button("LoomAiReject")->isDefault());
        return info;
    };
    scene.editor()->setPlainText("继续");
    confirm();
    CHECK(scene.activity() == "approval");
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(scene.activity() == "idle");
    CHECK(port.submissions.isEmpty() && scene.editor()->toPlainText() == "继续");
    confirm();
    port.state.historyApproval = QByteArray(64, 'b');
    port.publish();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiHistoryConsent") && port.submissions.isEmpty());
    confirm();
    ++scene.models->route.revision;
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.isEmpty() && scene.editor()->toPlainText() == "继续");
    confirm();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.size() == 1 && !port.submissions.first().currentOnly);
    CHECK(scene.activity() == "work");
    CHECK(port.submissions.first().historyApproval == port.state.historyApproval);
    port.acceptance.resolve();
    wait();
    port.acceptance = pr::Promise<void>();
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path = dir.filePath("new.md");
    QFile file(path);
    CHECK(file.open(QIODevice::WriteOnly) && file.write("sample") == 6);
    file.close();
    scene.editor()->setPlainText("/attach");
    send();
    auto* picker = child<QFileDialog>(*scene.view, "LoomAiDocumentPicker");
    CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)));
    picker->reject();
    wait();
    scene.editor()->setPlainText("只问这次");
    CHECK(confirm().contains("new.md"));
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(port.submissions.size() == 1 && scene.button("LoomAiRemoveAttachment")->isVisible());
    CHECK(confirm().contains("new.md"));
    scene.button("LoomAiCurrentOnly")->click();
    wait();
    CHECK(port.submissions.size() == 2 && port.submissions.last().currentOnly && port.submissions.last().historyApproval.isEmpty());
    CHECK(port.submissions.last().document && port.submissions.last().document->approvedModel == scene.models->route.model);
    port.acceptance.resolve();
    wait();
    port.acceptance = pr::Promise<void>();
    scene.editor()->setPlainText("/delegated-review");
    send();
    scene.editor()->setPlainText("委派审阅");
    send();
    CHECK(port.submissions.size() == 3 && port.submissions.last().presetId == "delegated-review");
    CHECK(port.submissions.last().currentOnly && port.submissions.last().historyApproval.isEmpty());
    port.acceptance.resolve();
    wait();
}

void textSkills()
{
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    const auto v1 = skillPresetId("test.notes", "1.0.0", QString(64, 'a'), "First");
    const auto v2 = skillPresetId("test.notes", "2.0.0", QString(64, 'b'), "Second");
    const auto special = skillPresetId(workspaceSearchSkillId, "1.2.3", QString(64, 'c'), "Search");
    state.agentAvailable = true;
    state.presets = {{v1, "笔记"}, {v2, "笔记"}, {special, "工作区检索"}, {"skill-routing", "自动选择技能"}};
    session.publish();
    QTemporaryDir dir;
    CHECK(dir.isValid());
    QFile draft(dir.filePath("draft.md"));
    CHECK(draft.open(QIODevice::WriteOnly) && draft.write("private draft material") > 0);
    draft.close();
    scene.button("LoomAiMore")->click();
    auto* menu = child<QMenu>(*scene.view, "LoomAiActions");
    child<QAction>(*menu, "LoomAiAddDocument")->trigger();
    menu->close();
    wait();
    auto* picker = child<QFileDialog>(*scene.view, "LoomAiDocumentPicker");
    CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, draft.fileName())));
    picker->reject();
    auto* editor = scene.editor();
    auto* scope = child<QLabel>(*scene.view, "LoomAiSkillScope");
    auto* remove = scene.button("LoomAiRemoveAttachment");
    scene.view->activateWindow();
    editor->setFocus();
    wait();
    editor->insertPlainText("新问题 /test.notes");
    wait();
    auto* choices = child<QListWidget>(*scene.view, "LoomAiComposerMenu");
    CHECK(choices->isVisible() && choices->count() == 2);
    CHECK(choices->item(1)->data(Qt::UserRole) == "preset:" + v2 && choices->item(1)->text().contains("@2.0.0"));
    choices->setCurrentRow(1);
    QTest::keyClick(editor, Qt::Key_Return);
    wait();
    CHECK(editor->toPlainText() == "新问题 " && remove->isVisible() && remove->text().contains("draft.md"));
    CHECK(scope->isVisible() && scope->toolTip() == v2 && scope->textFormat() == Qt::PlainText);
    CHECK(scope->text().contains("仅发送本轮输入的文字") && scope->text().contains("笔记") &&
          scope->text().contains("test.notes@2.0.0") && scope->text().contains("保留在草稿"));
    state.presets[1].id = skillPresetId("test.notes", "2.0.0", QString(64, 'b'), "Changed");
    session.publish();
    CHECK(!scene.button("LoomAiSend")->isEnabled() && scope->text().contains("不可用"));
    state.presets[1].id = v2;
    session.publish();
    auto sendText = [&](int count, const QString& preset, const QString& text) {
        scene.button("LoomAiSend")->click();
        wait();
        CHECK(session.submissions.size() == count);
        const auto& intent = session.submissions.last();
        CHECK(intent.agent && intent.presetId == preset && intent.text == text && intent.currentOnly);
        CHECK(!intent.file && !intent.document && !intent.image && !intent.search && intent.historyApproval.isEmpty());
        CHECK(!scene.view->findChild<QDialog*>("LoomAiApproveAttachment"));
    };
    sendText(1, v2, "新问题");
    SessionTurn accepted{"run", "新问题", "来自技能的回答"};
    accepted.agent = true;
    accepted.presetId = v2;
    state.turns = {accepted};
    state.selectedId = "A";
    state.sessions = {{"A", "新会话"}};
    state.historyApproval = "sensitive-history";
    session.publish();
    session.acceptance.resolve();
    // 进入新会话先清空编辑器，提交回执到达后才允许切换技能与模型。
    CHECK(QTest::qWaitFor([&] { return scene.button("LoomAiModel")->isEnabled(); }));
    CHECK(editor->toPlainText().isEmpty() && remove->isVisible() && remove->text().contains("draft.md"));
    session.acceptance = pr::Promise<void>();
    scene.button("LoomAiMore")->click();
    menu = child<QMenu>(*scene.view, "LoomAiActions");
    auto* presets = child<QMenu>(*menu, "LoomAiPresets");
    for (auto* action : presets->actions()) if (action->data() == "skill-routing") {
        CHECK(action->isEnabled());
        action->trigger();
    }
    menu->close();
    wait();
    CHECK(scope->isVisible() && scope->text().contains("可直接回答") && scope->text().contains("2 项技能"));
    CHECK(scope->toolTip() == "test.notes@1.0.0\ntest.notes@2.0.0");
    scene.button("LoomAiShowSkillVersions")->click();
    auto* versions = child<QPlainTextEdit>(*scene.view, "LoomAiSkillVersions");
    CHECK(versions->isVisible() && versions->isReadOnly() && versions->toPlainText() == scope->toolTip());
    editor->setPlainText("自动选择");
    state.presets.removeFirst();
    session.publish();
    CHECK(versions->toPlainText() == "test.notes@2.0.0");
    const auto only = state.presets.takeFirst();
    session.publish();
    CHECK(!scene.button("LoomAiSend")->isEnabled() && !versions->isVisible() && scope->toolTip().isEmpty());
    state.presets.prepend(only);
    session.publish();
    sendText(2, "skill-routing", "自动选择");
    session.acceptance.resolve();
    wait();
    CHECK(editor->toPlainText().isEmpty() && remove->isVisible() && remove->text().contains("draft.md"));
    scene.button("LoomAiMode")->click();
    CHECK(!scope->isVisible() && !scene.button("LoomAiShowSkillVersions")->isVisible());
    editor->setPlainText("恢复直接问答");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiConfirmMessage")->text().contains("draft.md"));
    CHECK(session.submissions.size() == 2);
    scene.button("LoomAiReject")->click();
    wait();
    state.selectedId = "B";
    state.turns.clear();
    session.publish();
    CHECK(!remove->isVisible());
}

void textSkillFile()
{
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    const auto version = skillPresetId("sample.text", "1.0.0", QString(64, 'f'), "text");
    state.agentAvailable = true;
    state.selectedId = "A";
    state.selectedWorkspaceId = "ws";
    state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
    state.sessions = {{"A", "历史", "ws"}};
    state.presets = {{version, "文本"}};
    auto browser = std::make_shared<BrowserStub>();
    pr::CancellationSource lifetime;
    scene.view->files()->mount(*browser, lifetime.token());
    session.publish();
    scene.button("LoomAiFiles")->click();
    wait();
    browser->callbacks.attachmentSelected(browser->scope.revision, "file.md", QByteArray(64, 'a'));
    auto* remove = scene.button("LoomAiRemoveAttachment");
    CHECK(remove->isVisible());
    scene.editor()->setPlainText("/sample.text");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiSkillScope")->isVisible());
    scene.editor()->setPlainText("只发文字");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(session.submissions.size() == 1 && !session.submissions.first().file);
    session.acceptance.resolve();
    wait();
    CHECK(remove->isVisible() && remove->text().contains("file.md"));
    state.workspaces[0].rootIdentity = "rotated";
    session.publish();
    CHECK(!remove->isVisible());
    scene.view->files()->detach();
}

void presets()
{
    Scene scene;
    auto& port = *scene.sessions;
    port.state.agentAvailable = true;
    port.state.questionAvailable = true;
    port.state.presets = {{"plan", "制定计划"}, {"skill-routing", "自动选择技能"}};
    port.publish();
    auto* editor = scene.editor();
    editor->setFocus();
    editor->insertPlainText("/plan");
    QTest::keyClick(editor, Qt::Key_Return);
    wait();
    CHECK(scene.button("LoomAiMode")->isChecked());
    editor->setPlainText("先制定计划");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.size() == 1 && port.submissions[0].agent && port.submissions[0].presetId == "plan");
    port.acceptance.resolve();
    wait();
    SessionTurn turn{"plan-run", "先制定计划", "计划如下"};
    turn.events = {{"step1", "plan_step", "检查需求", false}, {"step2", "plan_step", "制定计划", true}};
    turn.agent = true;
    turn.presetId = "plan";
    port.state.selectedId = "A";
    port.state.turns = {turn};
    port.publish();
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiPlanProgress")->text().contains("1 / 2"));
    CHECK(!child<QTextBrowser>(*scene.view, "LoomAiReply")->isVisible());
    CHECK(scene.button("LoomAiCopy")->isVisible() && scene.button("LoomAiReport")->isVisible());
    auto* item = child<QCheckBox>(*scene.view, "LoomAiPlanStep");
    item->click();
    wait();
    CHECK(port.stepId == "step1" && port.stepChecked && !item->isChecked());
    port.state.turns.first().events.first().checked = true;
    port.publish();
    CHECK(child<QLabel>(*scene.view, "LoomAiPlanProgress")->text().contains("2 / 2"));
    editor->setPlainText("答复");
    port.state.presets.clear();
    port.publish();
    CHECK(!scene.button("LoomAiSend")->isEnabled());
    scene.button("LoomAiMode")->click();
    CHECK(scene.button("LoomAiSend")->isEnabled());
    editor->clear();
    editor->setFocus();
    editor->insertPlainText("/ask");
    QTest::keyClick(editor, Qt::Key_Return);
    wait();
    editor->setPlainText("先向我询问");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.size() == 2 && port.submissions.last().presetId == "user-question");
    SessionTurn pending{"ask-run", "先向我询问", {}};
    pending.agent = true;
    pending.presetId = "user-question";
    pending.model = scene.models->route.model;
    pending.endpoint = scene.models->route.endpoint;
    pending.question = UserQuestionBatch{{"history", "A", {}, "ask-run"}, 1, "call1",
        {{"q1", "使用什么语言？", {}, {}, false}, {"q2", "可选补充", {}, {}, false}}};
    port.state.turns.append(pending);
    port.state.busy = true;
    port.publish();
    wait();
    CHECK(!editor->isVisible());
    CHECK(scene.activity() == "approval");
    const auto stages = scene.view->findChildren<QPushButton*>("LoomAiRunActivity");
    CHECK(stages.size() == 2 && !stages.first()->isVisible());
    CHECK(stages.last()->isVisible() && stages.last()->accessibleName().contains("等待你的答复"));
    child<QPlainTextEdit>(*scene.view, "LoomAiQuestionCustomText")->setPlainText("中文");
    scene.button("LoomAiQuestionNext")->click();
    scene.button("LoomAiQuestionSkip")->click();
    scene.button("LoomAiSubmitQuestion")->click();
    scene.button("LoomAiSubmitQuestion")->click();
    wait();
    CHECK(port.answers.size() == 1 && port.answers[0].answers[0].customText == "中文" && port.answers[0].answers[1].skipped);
    port.state.turns.last().question.reset();
    port.state.turns.last().answer = "完成";
    port.state.busy = false;
    port.publish();
    wait();
    CHECK(editor->isVisible());
    CHECK(scene.activity() == "idle");
}

void persistence()
{
    QTemporaryDir dir;
    CHECK(dir.isValid());
    QVector<SessionRow> rows = {{"a","not persisted", "x"}, {"s","hidden", "x", false, true},
                                {"b","also private", "x"}, {"c","other", "y"}};
    CatalogSettings settings;
    settings.layout = CatalogSettings::Layout::Tree;
    settings.collapsed.insert("x");
    settings.order.startManual(rows);
    CHECK(settings.order.move({rows[0], rows[2]}, false, "a", "b", false));
    CHECK(!settings.order.move(rows, false, "a", "c", false));
    CHECK(settings.save(dir.path(), "D:/private/history"));
    QFile file(dir.filePath("loom-ai-ui.json"));
    CHECK(file.open(QIODevice::ReadOnly));
    const auto data = file.readAll();
    file.close();
    CHECK(!data.contains("private") && !data.contains("not persisted"));
    auto loaded = CatalogSettings::read(dir.path(), "D:/private/history");
    CHECK(loaded.layout == CatalogSettings::Layout::Tree && loaded.collapsed.contains("x"));
    auto grouped = loaded.order.visibleOrder(rows, false);
    CHECK(grouped[0].id == "b" && grouped[1].id == "s" && grouped[2].id == "a");
    CHECK(loaded.order.visibleOrder(rows, true)[0].id == "a");
    CHECK(!CatalogSettings::read(dir.path(), "different").order.manual());
    CHECK(CatalogSettings::remove(dir.path()) && !file.exists());
    CHECK(CatalogSettings::remove(dir.path()));
}

struct DetailStub final : SessionDetailsPort {
    SessionDetailsSnapshot state;
    std::function<void(const SessionDetailsSnapshot&)> observer;
    SessionImage image;
    std::unique_ptr<SessionSubscription> watch(std::function<void(const SessionDetailsSnapshot&)> handler) override
    {
        observer = std::move(handler);
        observer(state);
        return std::make_unique<Watch>([this] { observer = {}; });
    }
    pr::Task<void> diagnostics(QString session, std::shared_ptr<SessionDiagnostic> out) override
    {
        CHECK(session == state.sessionId);
        out->document = QJsonDocument(QJsonObject{{"runs", QJsonArray{QJsonObject{{"status", "completed"}}}}});
        out->codes = {"private-code"};
        return pr::completedTask();
    }
    pr::Task<void> historyImage(QString session, QString run, std::shared_ptr<SessionImage> out) override
    {
        CHECK(session == state.sessionId && state.imageNames.value(run) == image.name);
        *out = image;
        return pr::completedTask();
    }
};

/** @brief 无窗口期间历史库切换，即使工作区与会话标识相同也必须清除所有旧稿。 */
void remountHistory()
{
    Scene scene;
    auto details = std::make_shared<DetailStub>();
    auto provider = scene.services.stage<SessionDetailsPort>({sessionDetailsKey}, details).value();
    CHECK(provider.publish().hasValue());
    const auto source = scene.services.find<SessionDetailsPort>({sessionDetailsKey}).value();
    details->state.historyId = "first";
    scene.view->bindDetails(source);
    scene.editor()->setPlainText("无会话");
    scene.sessions->state.selectedId = "A";
    scene.sessions->publish();
    scene.editor()->setPlainText("旧库 A");
    scene.mount();
    scene.view->bindDetails(source);
    CHECK(scene.editor()->toPlainText() == "旧库 A");
    scene.view.reset();
    details->state.historyId = "second";
    scene.mount();
    scene.view->bindDetails(source);
    CHECK(scene.editor()->toPlainText().isEmpty());
    scene.sessions->state.selectedId.clear();
    scene.sessions->publish();
    CHECK(scene.editor()->toPlainText().isEmpty());
    scene.view->bindDetails({});
    (void)provider.retire();
    (void)provider.release();
}

SessionTurn resultTurn(QString run, QString preset, QString answer)
{
    SessionTurn turn{run, "问题-" + run, answer};
    turn.agent = true;
    turn.presetId = preset;
    return turn;
}

void verifyNoReplay(const SessionsStub& session)
{
    CHECK(session.submissions.isEmpty() && session.commands.isEmpty() && session.answers.isEmpty());
    CHECK(session.cancelRun.isEmpty() && !session.decisions && session.stepId.isEmpty() && !session.searchRequests);
}

void deliverableCatalog()
{
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    state.selectedId = "A";
    state.sessions = {{"A", "父会话", ""}, {"B", "分支", ""}};
    state.turns = {{"chat", "普通提问", "普通回答"}, resultTurn("wait", "plan-review", "待批准"),
                   resultTurn("d", "delegated-review", "委派"), resultTurn("cancel", "plan", "取消"),
                   resultTurn("error", "team-text", "错误"), resultTurn("live", "material-workflow", "部分回答")};
    state.turns[3].cancelled = true;
    state.turns[4].error = "failed";
    state.turns[5].running = true;
    session.publish();
    wait();
    CHECK(scene.button("LoomAiDeliverables")->isVisible());
    CHECK(scene.button("LoomAiDeliverables")->property("count").toInt() == 0);
    scene.button("LoomAiDeliverables")->click();
    wait();
    CHECK(!scene.button("LoomAiPreviewDeliverable")->isEnabled());
    scene.button("LoomAiDeliverablesClose")->click();
    wait();
    auto materials = std::make_shared<MaterialStub>();
    materials->entries = {{"history", "A", "m", "source", "sample.md", QByteArray(64, 'a'), true}};
    auto provider = scene.services.stage<MaterialPreviewSessionPort>({materialPreviewSessionKey}, materials).value();
    CHECK(provider.publish().hasValue());
    scene.view->bindMaterialPreviews(scene.services.find<MaterialPreviewSessionPort>({materialPreviewSessionKey}).value());
    state.turns.last().running = false;
    state.turns.last().answer.clear();
    auto plan = resultTurn("a", "plan-review", "审核后的计划");
    plan.events = {{"step", "plan_step", "第一步", true}};
    auto material = resultTurn("m", "material-workflow", "引文摘要");
    material.materialName = "sample.md";
    material.references = QStringList{"source"};
    state.turns += QVector<SessionTurn>{resultTurn("p", "plan", "普通计划"), plan, material,
        resultTurn("workflow", "workflow-template", "模板报告"), resultTurn("team", "team-text", "集体报告")};
    session.publish();
    wait();
    CHECK(scene.button("LoomAiDeliverables")->isVisible());
    scene.button("LoomAiDeliverables")->click();
    wait();
    auto* list = child<QListWidget>(*scene.view, "LoomAiDeliverableList");
    auto* query = child<QLineEdit>(*scene.view, "LoomAiDeliverableQuery");
    QStringList ids;
    for (int i = 0; i < list->count(); ++i) ids << list->item(i)->data(Qt::UserRole).toString();
    CHECK(ids == QStringList({"p", "a", "m", "workflow", "team"}));
    query->setText("没有命中");
    CHECK(!list->count() && !scene.button("LoomAiPreviewDeliverable")->isEnabled());
    query->setText("计划");
    CHECK(list->count() == 2);
    query->setText("问题-m");
    CHECK(list->count() == 1 && list->currentItem()->data(Qt::UserRole) == "m");
    scene.button("LoomAiPreviewDeliverable")->click();
    wait();
    const auto text = child<QTextBrowser>(*scene.view, "LoomAiReportContent")->toPlainText();
    CHECK(text.contains("引文摘要") && text.contains("sample.md") && text.contains("source"));
    scene.button("LoomAiExportMarkdown")->click();
    wait();
    QPointer<QFileDialog> picker = child<QFileDialog>(*scene.view, "LoomAiReportPicker");
    query->setText("集体报告");
    wait();
    CHECK(!picker && !scene.view->findChild<QDialog*>("LoomAiReportPreview"));
    CHECK(list->count() == 1 && list->currentItem()->data(Qt::UserRole) == "team");
    scene.button("LoomAiRevealDeliverable")->click();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiDeliverablesDialog"));
    const auto* reply = qobject_cast<QTextBrowser*>(scene.view->focusWidget());
    CHECK(reply && reply->toPlainText() == "集体报告");
    scene.button("LoomAiDeliverables")->click();
    scene.button("LoomAiPreviewDeliverable")->click();
    wait();
    CHECK(scene.view->findChild<QDialog*>("LoomAiReportPreview"));
    state.selectedId = "B"; // A branch can retain the original run identifiers.
    session.publish();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiDeliverablesDialog"));
    CHECK(!scene.view->findChild<QDialog*>("LoomAiReportPreview"));
    CHECK(materials->requests.isEmpty());
    verifyNoReplay(session);
    scene.view->bindMaterialPreviews({});
    (void)provider.retire();
    (void)provider.release();
}

void questionHistory()
{
    struct History final : QuestionHistorySessionPort {
        std::function<void(const QuestionHistorySnapshot&)> observer;
        std::unique_ptr<SessionSubscription> watch(std::function<void(const QuestionHistorySnapshot&)> fn) override
        {
            observer = std::move(fn);
            return std::make_unique<Watch>([this] { observer = {}; });
        }
    };
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    state.selectedId = "A";
    state.sessions = {{"A", "询问记录", ""}};
    state.questionAvailable = true;
    const UserQuestionBatch earlier{{"H", "A", {}, "run"}, 1, "call1", {{"q", "语言？", {}, {}, false}}};
    const UserQuestionSubmission reply{userQuestionDigest(earlier), {{"q", {}, "中文", false}}};
    auto turn = resultTurn("run", "user-question", {});
    turn.model = scene.models->route.model;
    turn.endpoint = scene.models->route.endpoint;
    turn.question = UserQuestionBatch{earlier.scope, 2, "call2", {{"q2", "格式？", {}, {}, false}}};
    state.turns = {turn};
    session.publish();
    auto* card = child<QFrame>(*scene.view, "LoomAiUserQuestion");
    CHECK(QTest::qWaitFor([&] { return card->isVisible() && !card->layout()->geometry().isEmpty(); }));
    auto details = std::make_shared<DetailStub>();
    details->state.historyId = "H";
    details->state.sessionId = "A";
    auto past = std::make_shared<History>();
    auto owner = scene.services.stage<SessionDetailsPort>({sessionDetailsKey}, details).value();
    auto provider = scene.services.stage<QuestionHistorySessionPort>({questionHistorySessionKey}, past).value();
    CHECK(owner.publish().hasValue() && provider.publish().hasValue());
    scene.view->bindDetails(scene.services.find<SessionDetailsPort>({sessionDetailsKey}).value());
    scene.view->bindQuestionHistory(scene.services.find<QuestionHistorySessionPort>({questionHistorySessionKey}).value());
    const auto stale = past->observer;
    auto* batches = child<QComboBox>(*scene.view, "LoomAiQuestionBatches");
    QuestionHistorySnapshot snapshot{"H", "A", {}, false, {{earlier, reply, QuestionHistoryStatus::Answered}}};
    auto invalid = snapshot;
    invalid.items.first().submission->batchSha256 = "bad";
    stale(invalid);
    CHECK(batches->count() == 1);
    stale(snapshot);
    CHECK(batches->count() == 2);
    auto* oldButton = scene.button("LoomAiSubmitQuestion");
    batches->setCurrentIndex(1);
    oldButton->click();
    auto* text = child<QPlainTextEdit>(*scene.view, "LoomAiQuestionCustomText");
    CHECK(text->isReadOnly() && text->toPlainText() == "中文" && session.answers.isEmpty());
    CHECK(!scene.view->findChild<QPushButton*>("LoomAiSubmitQuestion"));
    details->state.historyId = "different";
    details->observer(details->state);
    CHECK(batches->count() == 1);
    details->state.historyId = "H";
    details->observer(details->state);
    CHECK(batches->count() == 2);
    state.turns.first().question.reset();
    session.publish();
    CHECK(batches->count() == 1 && scene.activity() == "idle");
    state.turns.first().question = turn.question;
    session.publish();
    CHECK(scene.activity() == "approval");
    scene.view->bindQuestionHistory({});
    stale(snapshot);
    CHECK(!past->observer && batches->count() == 1 && scene.button("LoomAiSubmitQuestion")->isEnabled());
    scene.view->bindDetails({});
    (void)provider.retire();
    (void)provider.release();
    (void)owner.retire();
    (void)owner.release();
}

void childNavigation()
{
    Scene scene;
    auto& session = *scene.sessions;
    auto& state = session.state;
    state.selectedId = "A";
    state.sessions = {{"A", "很长的父会话标题，允许在较窄的窗口查看", ""}};
    state.turns = {resultTurn("d", "delegated-review", "委派回答"), resultTurn("t", "team-text", "团队回答")};
    session.publish();
    auto details = std::make_shared<DetailStub>();
    auto provider = scene.services.stage<SessionDetailsPort>({sessionDetailsKey}, details).value();
    CHECK(provider.publish().hasValue());
    auto& data = details->state;
    data.historyId = "H";
    data.sessionId = "A";
    data.catalog = state.sessions;
    data.reports = {
        {"d", "dc", "delegated-review", "委派问题", "委派结论", "local", "completed", {}},
        {"t", "tc", "reviewer", "团队问题", "未结算不可见", "local", "board-running", {}},
        {"t", "ts", "summarizer", "团队问题", {}, "local", "board-pending", {}},
        {"foreign", "fc", "reviewer", "其他会话", "不可见", "local", "completed", {}}};
    scene.view->bindDetails(scene.services.find<SessionDetailsPort>({sessionDetailsKey}).value());
    scene.editor()->setPlainText("保留草稿");
    wait();
    CHECK(scene.button("LoomAiChildSessions")->isVisible());
    scene.button("LoomAiChildSessions")->click();
    wait();
    QPointer<QDialog> page = child<QDialog>(*scene.view, "LoomAiChildReports");
    auto* roles = child<QComboBox>(*page, "LoomAiChildRoles");
    auto* body = child<QTextBrowser>(*page, "LoomAiChildReportText");
    auto* prompt = child<QPlainTextEdit>(*page, "LoomAiChildPrompt");
    CHECK(page->isVisible() && !page->isWindow() && !scene.editor()->isVisible());
    CHECK(roles->count() == 3 && roles->currentData() == "d" && roles->currentData(Qt::UserRole + 1) == "dc");
    CHECK(prompt->isReadOnly() && prompt->toPlainText() == "委派问题");
    CHECK(body->isReadOnly() && body->toPlainText() == "委派结论");
    scene.button("LoomAiChildExport")->click();
    wait();
    CHECK(child<QTextBrowser>(*page, "LoomAiReportContent")->toPlainText().contains("委派结论"));
    roles->setCurrentIndex(1);
    wait();
    CHECK(!page->findChild<QDialog*>("LoomAiReportPreview") && !scene.button("LoomAiChildExport")->isEnabled());
    CHECK(roles->currentData() == "t" && page->property("childId") == "tc" && body->toPlainText() == "运行中");
    auto& live = data.reports[1];
    live.status = "board-completed";
    details->observer(data);
    CHECK(page && body->toPlainText().contains("等待团队结算") && !body->toPlainText().contains("不可见"));
    live.status = "completed";
    live.report = "最终审核";
    data.reports[2].status = "failed";
    data.reports[2].error = "结算失败";
    details->observer(data);
    CHECK(page && roles->currentData(Qt::UserRole + 1) == "tc" && body->toPlainText() == "最终审核");
    roles->setCurrentIndex(2);
    CHECK(body->toPlainText() == "结算失败" && !scene.button("LoomAiChildExport")->isEnabled());
    CHECK(scene.button("LoomAiChildParent")->accessibleName().contains("父会话标题"));
    scene.button("LoomAiChildParent")->click();
    wait();
    CHECK(!page && scene.editor()->isVisible() && scene.editor()->toPlainText() == "保留草稿");
    auto* reply = qobject_cast<QTextBrowser*>(scene.view->focusWidget());
    CHECK(reply && reply->toPlainText() == "团队回答");

    scene.view->resize(330, 540);
    scene.button("LoomAiSessionsToggle")->click();
    wait();
    CHECK(scene.button("LoomAiSessionsToggle")->isChecked());
    CHECK(scene.button("LoomAiConversationResults")->isVisible());
    scene.button("LoomAiConversationResults")->click();
    auto* menu = child<QMenu>(*scene.view, "LoomAiConversationResultsMenu");
    child<QAction>(*menu, "LoomAiOpenChildSessions")->trigger();
    menu->close();
    wait();
    page = child<QDialog>(*scene.view, "LoomAiChildReports");
    CHECK(scene.view->rect().contains(page->geometry()));
    CHECK(page->rect().contains(scene.button("LoomAiChildParent")->geometry()));
    CHECK(page->rect().contains(child<QComboBox>(*page, "LoomAiChildRoles")->geometry()));
    QTest::keyClick(child<QComboBox>(*page, "LoomAiChildRoles"), Qt::Key_Escape);
    wait();
    CHECK(!page && scene.button("LoomAiSessionsToggle")->isChecked());
    reply = qobject_cast<QTextBrowser*>(scene.view->focusWidget());
    CHECK(reply && reply->toPlainText() == "委派回答");

    state.turns.last().running = true;
    state.turns.last().answer.clear();
    session.publish();
    wait();
    for (auto* button : scene.view->findChildren<QPushButton*>("LoomAiTurnResource"))
        if (button->property("runId") == "t") button->click();
    wait();
    page = child<QDialog>(*scene.view, "LoomAiChildReports");
    CHECK(page->property("runId") == "t");
    scene.button("LoomAiChildParent")->click();
    wait();
    const auto* parent = qobject_cast<QTextBrowser*>(scene.view->focusWidget());
    CHECK(parent && parent->toPlainText() == "问题-t");
    scene.view->resize(920, 640);
    wait();
    scene.button("LoomAiChildSessions")->click();
    wait();
    CHECK(scene.view->findChild<QDialog*>("LoomAiChildReports"));
    details->state.historyId = "another";
    details->observer(data);
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiChildReports"));
    scene.view->bindDetails({});
    CHECK(!scene.button("LoomAiChildSessions")->isVisible());
    verifyNoReplay(session);
    (void)provider.retire();
    (void)provider.release();
}

void detailViews()
{
    Scene scene;
    scene.models->route.imageInputEnabled = true;
    scene.view->hide();
    scene.view->show();
    auto service = std::make_shared<DetailStub>();
    auto provider = scene.services.stage<SessionDetailsPort>({sessionDetailsKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.turns = {{"run", "隐藏提问", "受保护的正文"}};
    port.publish();
    auto& data = service->state;
    data.sessionId = "A";
    data.tasks = data.runs = data.completedRuns = 1;
    data.inputTokens = 78;
    data.completedCalls = 2;
    data.reportedCalls = 1;
    data.reports = {{"run", "rev", "reviewer", "审核问题", "**审核**", "model", "completed", {}},
                    {"run", "sum", "summarizer", "总结问题", "团队总结", "model", "completed", {}}};
    scene.view->bindDetails(scene.services.find<SessionDetailsPort>({sessionDetailsKey}).value());
    scene.button("LoomAiTurnResource")->click();
    wait();
    CHECK(child<QTextBrowser>(*scene.view, "LoomAiChildReportText")->toPlainText() == "审核");
    child<QComboBox>(*scene.view, "LoomAiChildRoles")->setCurrentIndex(1);
    CHECK(child<QComboBox>(*scene.view, "LoomAiChildRoles")->currentText() == "总结 · 已完成");
    CHECK(child<QTextBrowser>(*scene.view, "LoomAiChildReportText")->toPlainText() == "团队总结");
    scene.button("LoomAiChildExport")->click();
    wait();
    CHECK(child<QTextBrowser>(*scene.view, "LoomAiReportContent")->toPlainText().contains("团队总结"));
    child<QDialog>(*scene.view, "LoomAiReportPreview")->reject();
    child<QDialog>(*scene.view, "LoomAiChildReports")->reject();
    wait();
    scene.button("LoomAiMore")->click();
    wait();
    child<QAction>(*scene.view, "LoomAiStatistics")->trigger();
    child<QMenu>(*scene.view, "LoomAiActions")->close();
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiStatisticsUsage")->text().contains("78"));
    scene.button("LoomAiOpenDiagnostics")->click();
    wait();
    auto* diagnostics = child<QPlainTextEdit>(*scene.view, "LoomAiConversationDiagnosticsJson");
    CHECK(QTest::qWaitFor([&] { return diagnostics->toPlainText().contains("completed"); }));
    CHECK(!diagnostics->toPlainText().contains("private-code"));
    CHECK(child<QLabel>(*scene.view, "LoomAiDiagnosticRunCode")->text() == "private-code");
    child<QDialog>(*scene.view, "LoomAiConversationDiagnostics")->reject();
    child<QDialog>(*scene.view, "LoomAiSessionStatistics")->reject();
    wait();
    data.reports.clear();
    data.imageNames.insert("run", "history.png");
    service->image = {"history.png", {}, "image/png", "old", "stale"};
    QImage sample(4,4,QImage::Format_RGB32);
    sample.fill(Qt::green);
    QBuffer output(&service->image.bytes);
    output.open(QIODevice::WriteOnly);
    CHECK(sample.save(&output, "PNG"));
    output.close();
    service->observer(data);
    scene.button("LoomAiTurnResource")->click();
    wait();
    scene.button("LoomAiReuseImage")->click();
    wait();
    scene.editor()->setPlainText("再看一次");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.isEmpty() && scene.button("LoomAiApprove")->isVisible());
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.size() == 1 && port.submissions.first().image);
    CHECK(port.submissions.first().image->approvedEndpoint == scene.models->route.endpoint);
    port.acceptance.resolve();
    wait();
    scene.view->bindDetails({});
    CHECK(!service->observer && scene.button("LoomAiTurnResource")->isHidden());
    (void)provider.retire();
    (void)provider.release();
}

struct WorkflowStub final : WorkflowSessionPort {
    WorkflowSessionSnapshot state;
    std::function<void(const WorkflowSessionSnapshot&)> observer;
    int starts = 0, resumes = 0, cancellations = 0;
    std::unique_ptr<SessionSubscription> watch(std::function<void(const WorkflowSessionSnapshot&)> handler) override
    {
        observer = std::move(handler);
        observer(state);
        return std::make_unique<Watch>([this] { observer = {}; });
    }
    pr::Task<void> start(SubmitIntent intent, QString id, QVector<WorkflowTextField> fields) override
    {
        CHECK(id == "template" && intent.sessionId == state.sessionId && fields.size() == 1);
        CHECK(intent.agent && !intent.image && !intent.file && !intent.search && !intent.document);
        CHECK(fields.first().id == "topic" && fields.first().text == "目标文本");
        ++starts;
        return pr::completedTask();
    }
    pr::Task<void> resume(WorkflowRunIdentity identity, ModelRoute route) override
    {
        CHECK(sameWorkflowIdentity(state.workflows.first().identity, identity) && !route.model.isEmpty());
        ++resumes;
        return pr::completedTask();
    }
    pr::Task<void> cancel(WorkflowRunIdentity identity) override
    {
        CHECK(sameWorkflowIdentity(state.workflows.first().identity, identity));
        ++cancellations;
        return pr::completedTask();
    }
};

void workflows()
{
    Scene scene;
    auto service = std::make_shared<WorkflowStub>();
    auto provider = scene.services.stage<WorkflowSessionPort>({workflowSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto& port = *scene.sessions;
    port.state.selectedId = "A";
    port.state.agentAvailable = true;
    port.publish();
    auto& state = service->state;
    state.sessionId = "A";
    state.templates = {{"template", "流程", {{"topic", "主题"}}}};
    scene.view->bindWorkflows(scene.services.find<WorkflowSessionPort>({workflowSessionKey}).value());
    scene.editor()->setPlainText("/workflow");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(!scene.button("LoomAiWorkflowStart")->isEnabled());
    child<QPlainTextEdit>(*scene.view, "LoomAiWorkflowInput")->setPlainText("目标文本");
    scene.button("LoomAiWorkflowStart")->click();
    wait();
    CHECK(service->starts == 1 && port.submissions.isEmpty());
    WorkflowRunSnapshot workflow;
    workflow.identity = {{"history", "A", {}, "task", "workflow"}, "template", QByteArray(64, '0'), QByteArray(64, 'a')};
    workflow.status = WorkflowStatus::Interrupted;
    workflow.stages = {{"step", "审核", WorkflowStatus::Interrupted, {{"member", "审核员", WorkflowStatus::Interrupted}}}};
    state.workflows = {workflow};
    service->observer(state);
    port.state.turns = {{"workflow", "流程", {}}};
    port.publish();
    scene.button("LoomAiTurnResource")->click();
    wait();
    auto* tree = child<QTreeWidget>(*scene.view, "LoomAiWorkflowStages");
    CHECK(tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->childCount() == 1);
    scene.button("LoomAiWorkflowResume")->click();
    wait();
    CHECK(service->resumes == 1);
    state.workflows.first().status = WorkflowStatus::Running;
    service->observer(state);
    CHECK(!scene.button("LoomAiWorkflowResume")->isVisible());
    scene.button("LoomAiWorkflowCancel")->click();
    wait();
    CHECK(service->cancellations == 1);
    scene.view->bindWorkflows({});
    wait();
    CHECK(!service->observer && !scene.view->findChild<QDialog*>("LoomAiWorkflowStatus"));
    (void)provider.retire();
    (void)provider.release();
}

struct TitleStub final : TitleSessionPort {
    bool enabled = false;
    int calls = 0;
    bool autoTitle() const override { return enabled; }
    pr::Task<void> setAutoTitle(bool value) override
    {
        ++calls;
        enabled = value;
        return pr::completedTask();
    }
};

void automaticTitles()
{
    Scene scene;
    auto service = std::make_shared<TitleStub>();
    auto provider = scene.services.stage<TitleSessionPort>({titleSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    scene.view->bindTitles(scene.services.find<TitleSessionPort>({titleSessionKey}).value());
    auto toggle = [&] {
        scene.button("LoomAiSessionMenu")->click();
        wait();
        auto* action = child<QAction>(*scene.view, "LoomAiAutoTitle");
        CHECK(action->isChecked() == service->enabled);
        action->trigger();
        for (auto* menu : scene.view->findChildren<QMenu*>()) menu->close();
        wait();
    };
    toggle();
    CHECK(child<QLabel>(*scene.view, "LoomAiConfirmMessage")->text().contains("首个问题"));
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(!service->enabled && service->calls == 0);
    toggle();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(service->enabled && service->calls == 1);
    toggle();
    CHECK(!service->enabled && service->calls == 2);
    toggle();
    scene.view->bindTitles({});
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiTitleConsent"));
    CHECK(service->calls == 2);
    (void)provider.retire();
    (void)provider.release();
}

struct AutoCompactionStub final : AutoCompactionSessionPort {
    mutable AutoCompactionState state{"history", true, false};
    mutable ModelRoute observed;
    mutable int reads = 0;
    int changes = 0;
    bool hold = false;
    pr::Promise<void> pending;
    AutoCompactionState autoCompaction(ModelRoute route) const override
    {
        ++reads;
        if (route.revision != observed.revision) state.enabled = false;
        observed = route;
        return state;
    }
    pr::Task<void> setAutoCompaction(QString history, ModelRoute route, bool enabled) override
    {
        CHECK(history == state.historyId && route.model == observed.model && route.endpoint == observed.endpoint &&
              route.revision == observed.revision && (!enabled || state.supported));
        ++changes;
        if (hold) return pending.task();
        state.enabled = enabled;
        return pr::completedTask();
    }
};

void stopAutomaticCompaction()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto& summary = *scene.summaries;
    auto* send = scene.button("LoomAiSend");
    auto* stop = scene.button("LoomAiStop");
    port.state.selectedId = "A";
    port.state.sessions = {{"A", "问答"}, {"B", "其他会话"}};
    port.state.turns = {{"first", "第一问", "第一答"}, {"last", "第二问", "第二答"}};
    port.publish();
    summary.state.sessionId = "A";
    summary.state.activeText = "较早的摘要";
    summary.state.available = true;
    const auto busy = [&](bool value) {
        summary.state.busy = value;
        summary.observer(summary.state);
    };
    const auto start = [&] {
        port.acceptance = pr::Promise<void>();
        scene.editor()->setPlainText("请保留本轮草稿");
        send->click();
        wait();
        CHECK(stop->isHidden());
        busy(true);
        CHECK(stop->isVisible() && stop->isEnabled() && stop->toolTip().contains("自动压缩"));
        CHECK(!send->isVisible());
    };
    busy(true); // A manual preview without a direct submit belongs to its own dialog.
    CHECK(stop->isHidden());
    busy(false);
    start();
    stop->click();
    stop->click();
    wait();
    CHECK(summary.discarded == 1 && port.cancelRun.isEmpty() && !stop->isEnabled());
    busy(false);
    port.acceptance.reject(pr::makeError(pr::ErrorCode::OperationCancelled, "cancelled"));
    wait();
    CHECK(send->isEnabled() && send->isVisible() && !stop->isVisible());
    CHECK(scene.editor()->toPlainText() == "请保留本轮草稿" && summary.state.activeText == "较早的摘要");
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->text().contains("已取消"));

    start();
    port.acceptance.resolve();
    // The UI completion callback has not run yet. A newly started manual preview must survive.
    stop->click();
    wait();
    CHECK(summary.discarded == 1 && stop->isHidden() && port.cancelRun.isEmpty());
    busy(false);
    start();
    QTest::mousePress(stop, Qt::LeftButton);
    busy(false);
    SessionTurn active{"accepted", "请保留本轮草稿"};
    active.running = true;
    port.state.turns.append(active);
    port.publish();
    port.acceptance.resolve();
    wait();
    QTest::mouseRelease(stop, Qt::LeftButton);
    wait();
    CHECK(summary.discarded == 1 && port.cancelRun.isEmpty());
    CHECK(stop->isEnabled() && stop->isVisible());
    stop->click();
    wait();
    CHECK(port.cancelRun == "accepted");
    port.state.turns.removeLast();
    port.publish();
    start();
    port.state.selectedId = "B";
    port.publish();
    summary.state.sessionId = "B";
    busy(true);
    CHECK(stop->isHidden());
    stop->click();
    port.acceptance.reject(pr::makeError(pr::ErrorCode::ServiceRetiring, "retired"));
    wait();
    CHECK(summary.discarded == 1 && scene.editor()->toPlainText().isEmpty());
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->isHidden());
}

void automaticCompaction()
{
    Scene scene;
    auto& sessions = *scene.sessions;
    sessions.state.selectedId = "A";
    sessions.state.turns = {{"first", "第一问", "第一答"}, {"last", "第二问", "第二答"}};
    sessions.publish();
    auto& summaries = *scene.summaries;
    summaries.state.sessionId = "A";
    summaries.state.available = true;
    summaries.observer(summaries.state);
    auto service = std::make_shared<AutoCompactionStub>();
    auto provider = scene.services.stage<AutoCompactionSessionPort>({autoCompactionSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    const auto attach = [&] {
        scene.view->bindAutoCompaction(scene.services.find<AutoCompactionSessionPort>({autoCompactionSessionKey}).value());
    };
    const auto menu = [&] {
        scene.button("LoomAiSessionMenu")->click();
        wait();
        return scene.view->findChild<QAction*>("LoomAiAutoCompaction");
    };
    const auto closeMenu = [&] {
        for (auto* item : scene.view->findChildren<QMenu*>()) item->close();
        wait();
    };
    const auto toggle = [&] {
        auto* action = menu();
        CHECK(action && action->isEnabled() && action->isCheckable() && action->isChecked() == service->state.enabled);
        action->trigger();
        closeMenu();
    };
    const auto consent = [&] { return scene.view->findChild<QDialog*>("LoomAiAutoCompactionConsent"); };
    const auto enable = [&] {
        toggle();
        CHECK(consent() && scene.button("LoomAiReject")->isDefault());
        scene.button("LoomAiApprove")->click();
        wait();
    };
    CHECK(!menu());
    closeMenu();
    attach();
    service->state.supported = false;
    CHECK(!menu()->isEnabled());
    closeMenu();
    service->state.supported = true;
    toggle();
    CHECK(consent() && !service->state.enabled && !scene.view->findChild<QAction*>("LoomAiAutoTitle"));
    const auto message = child<QLabel>(*consent(), "LoomAiConfirmMessage")->text();
    CHECK(message.contains(scene.models->route.model) && message.contains(scene.models->route.endpoint) &&
          message.contains("/tokenize") && message.contains("历史问答文字") && message.contains("额外调用") &&
          message.contains("旧附件原件") && message.contains("重新保存模型设置"));
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(!service->state.enabled && service->changes == 0);

    toggle();
    service->state.historyId = "different";
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(!consent() && service->changes == 0);
    toggle();
    ++scene.models->route.revision;
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(!consent() && service->changes == 0);
    scene.view->hide();
    scene.view->show();
    wait();
    toggle();
    sessions.state.selectedId = "B";
    sessions.publish();
    wait();
    CHECK(!consent() && service->changes == 0);
    sessions.state.selectedId = "A";
    sessions.publish();
    toggle();
    summaries.state.available = false;
    summaries.observer(summaries.state);
    wait();
    CHECK(!consent() && service->changes == 0);
    summaries.state.available = true;
    summaries.observer(summaries.state);
    toggle();
    scene.view->bindAutoCompaction({});
    wait();
    CHECK(!consent() && service->changes == 0);
    attach();
    toggle();
    scene.view->hide();
    wait();
    CHECK(!consent() && service->changes == 0);
    scene.view->show();
    wait();

    auto titles = std::make_shared<TitleStub>();
    auto title = scene.services.stage<TitleSessionPort>({titleSessionKey}, titles).value();
    CHECK(title.publish().hasValue());
    scene.view->bindTitles(scene.services.find<TitleSessionPort>({titleSessionKey}).value());
    enable();
    CHECK(service->state.enabled && service->changes == 1 && !titles->enabled && titles->calls == 0);
    CHECK(menu()->isChecked());
    CHECK(!child<QAction>(*scene.view, "LoomAiAutoTitle")->isChecked());
    closeMenu();
    toggle();
    CHECK(!consent() && !service->state.enabled && service->changes == 2 && summaries.discarded == 0);
    scene.editor()->setPlainText("/compact");
    QTest::keyClick(scene.editor(), Qt::Key_Return);
    wait();
    auto* manual = child<QDialog>(*scene.view, "LoomAiSummary");
    scene.button("LoomAiGenerateSummary")->click();
    wait();
    CHECK(summaries.endRun == "first" && service->changes == 2);
    manual->reject();
    wait();

    // The new revision must be observed immediately, even before reopening the menu.
    enable();
    scene.button("LoomAiModel")->click();
    CHECK(scene.button("LoomAiModelManage")->isVisible());
    scene.button("LoomAiModelManage")->click();
    wait();
    auto* settings = child<QDialog>(*scene.view, "LoomAiModelSettings");
    child<QLineEdit>(*settings, "LoomAiModelId")->setText("new-model");
    const auto reads = service->reads;
    child<QPushButton>(*settings, "LoomAiSaveModel")->click();
    wait();
    CHECK(service->reads > reads && service->observed.model == "new-model" &&
          service->observed.revision == scene.models->route.revision && !service->state.enabled);
    CHECK(!menu()->isChecked());
    closeMenu();
    enable();

    QTemporaryDir temp;
    CHECK(temp.isValid());
    QFile material(temp.filePath("current.txt"));
    CHECK(material.open(QIODevice::WriteOnly) && material.write("test material") > 0);
    material.close();
    sessions.state.historyApproval = "history-approval";
    sessions.publish();
    scene.editor()->setPlainText("/attach");
    scene.button("LoomAiSend")->click();
    wait();
    auto* picker = child<QFileDialog>(*scene.view, "LoomAiDocumentPicker");
    CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, material.fileName())));
    picker->reject();
    wait();
    scene.editor()->setPlainText("本轮问题");
    scene.button("LoomAiSend")->click();
    wait();
    const auto consentText = child<QLabel>(*scene.view, "LoomAiConfirmMessage")->text();
    CHECK(consentText.contains("/tokenize") && consentText.contains("仅发送本轮") && consentText.contains("current.txt"));
    service->state.enabled = false;
    scene.button("LoomAiCurrentOnly")->click();
    wait();
    CHECK(sessions.submissions.isEmpty() && scene.editor()->toPlainText() == "本轮问题" &&
          scene.button("LoomAiRemoveAttachment")->isVisible());
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(!child<QLabel>(*scene.view, "LoomAiConfirmMessage")->text().contains("/tokenize"));
    scene.button("LoomAiReject")->click();
    wait();

    service->hold = true;
    enable();
    CHECK(!menu()->isEnabled());
    closeMenu();
    scene.view->bindAutoCompaction({});
    attach();
    service->pending.reject(pr::makeError(pr::ErrorCode::ServiceRetiring, "stale setting"));
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->text() != "stale setting");
    CHECK(menu()->isEnabled() && !titles->enabled && titles->calls == 0);
    closeMenu();
    scene.view->bindAutoCompaction({});
    scene.view->bindTitles({});
    (void)provider.retire();
    (void)provider.release();
    (void)title.retire();
    (void)title.release();
}

struct GoalsStub final : GoalSessionPort {
    GoalSessionSnapshot state;
    QVector<GoalCommand> commands;
    std::function<void(const GoalSessionSnapshot&)> observer;
    std::unique_ptr<SessionSubscription> watch(std::function<void(const GoalSessionSnapshot&)> handler) override
    {
        observer = std::move(handler);
        observer(state);
        return std::make_unique<Watch>([this] { observer = {}; });
    }
    pr::Task<void> command(GoalCommand input) override
    {
        commands.append(std::move(input));
        return pr::completedTask();
    }
};

void goals()
{
    Scene scene;
    auto service = std::make_shared<GoalsStub>();
    auto provider = scene.services.stage<GoalSessionPort>({goalSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto& port = *scene.sessions;
    auto browser = std::make_shared<BrowserStub>();
    pr::CancellationSource lifetime;
    scene.view->files()->mount(*browser, lifetime.token());
    port.state.selectedWorkspaceId = "ws";
    port.state.workspaces = {{"ws", "项目", "D:/workspace", "verified"}};
    port.state.agentAvailable = port.state.searchAvailable = true;
    port.publish();
    auto& state = service->state;
    state.workspaceId = "ws";
    state.maySave = state.modelControl = true;
    state.workspaceSearchGeneration = "scope:1";
    scene.view->bindGoals(scene.services.find<GoalSessionPort>({goalSessionKey}).value());
    scene.editor()->setPlainText("/goal");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(!scene.button("LoomAiGoalStart")->isEnabled());
    child<QPlainTextEdit>(*scene.view, "LoomAiGoalObjective")->setPlainText("阶段报告");
    child<QSpinBox>(*scene.view, "LoomAiGoalBudget")->setValue(3);
    auto* control = child<QCheckBox>(*scene.view, "LoomAiGoalModelControl");
    auto* search = child<QCheckBox>(*scene.view, "LoomAiGoalWorkspaceSearch");
    CHECK(search->isVisible() && control->isVisible() && !control->isChecked() && !search->isChecked());
    control->click();
    CHECK(search->isEnabled());
    search->click();
    CHECK(control->isEnabled() && control->isChecked());
    scene.button("LoomAiGoalStart")->click();
    wait();
    CHECK(port.submissions.isEmpty() && service->commands.size() == 1);
    auto command = service->commands.first();
    CHECK(command.action == GoalAction::SaveAndRun && command.sessionId.isEmpty() && command.workspaceId == "ws");
    CHECK(command.roundLimit == 3 && command.objective == "阶段报告" && command.route.model == scene.models->route.model);
    CHECK(command.search && command.search->rootIdentity == "verified" && command.modelControl);
    CHECK(command.workspaceSearchGeneration == "scope:1");

    port.state.selectedId = state.sessionId = "A";
    port.publish();
    state.goalId = "goal";
    state.objective = "阶段报告";
    state.roundLimit = 3;
    state.admittedRounds = 1;
    state.revision = 42;
    state.mayPause = true;
    state.maySave = false;
    service->observer(state);
    auto* button = scene.button("LoomAiGoal");
    CHECK(button->isVisible() && button->text().contains("1/3"));
    button->click();
    wait();
    CHECK(child<QPlainTextEdit>(*scene.view, "LoomAiGoalObjective")->isReadOnly());
    scene.button("LoomAiGoalPause")->click();
    wait();
    CHECK(service->commands.last().action == GoalAction::Pause && service->commands.last().revision == 42);
    CHECK(!service->commands.last().search);
    state.mayPause = false;
    state.mayResume = state.maySave = state.mayClear = true;
    service->observer(state);
    button->click();
    wait();
    CHECK(!scene.button("LoomAiGoalStart")->isEnabled() && scene.button("LoomAiGoalResume")->isEnabled());
    child<QSpinBox>(*scene.view, "LoomAiGoalBudget")->setValue(2);
    CHECK(scene.button("LoomAiGoalStart")->isEnabled() && !scene.button("LoomAiGoalResume")->isEnabled());
    ++state.revision;
    service->observer(state);
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiGoalDialog"));
    button->click();
    wait();
    child<QCheckBox>(*scene.view, "LoomAiGoalModelControl")->click();
    scene.button("LoomAiGoalResume")->click();
    wait();
    CHECK(service->commands.last().action == GoalAction::Resume && service->commands.last().modelControl);
    CHECK(!service->commands.last().search && service->commands.last().revision == 43);
    button->click();
    wait();
    scene.button("LoomAiGoalClear")->click();
    wait();
    CHECK(service->commands.last().action == GoalAction::Clear && service->commands.size() == 4);
    scene.view->bindGoals({});
    CHECK(!service->observer && !button->isVisible());
    scene.editor()->setPlainText("/goal");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.isEmpty() && service->commands.size() == 4);
    scene.view->files()->detach();
    (void)provider.retire();
    (void)provider.release();
}

struct ReminderStub final : ReminderSessionPort {
    ReminderSnapshot state;
    QVector<ReminderCommand> changes;
    int suggestions = 0;
    pr::CancellationToken cancellation;
    pr::Promise<void> pending;
    bool delayed = false;
    ReminderSnapshot reminders() const override { return state; }
    pr::Task<void> changeReminder(ReminderCommand cmd) override
    {
        CHECK(cmd.historyId == state.historyId && cmd.sessionId == state.sessionId);
        changes.append(cmd);
        return pr::completedTask();
    }
    pr::Task<void> suggestReminder(ReminderSnapshot approved, QString input, std::optional<qint64> exact,
                                   ModelRoute route, pr::CancellationToken cancel, std::shared_ptr<ReminderSuggestion> out) override
    {
        CHECK(approved.rows.size() == state.rows.size() && approved.sessionId == state.sessionId);
        CHECK(input == "改为每天" && exact.has_value() && route.model == "qwen35-4b");
        cancellation = cancel;
        ++suggestions;
        out->proposal = {ReminderProposalKind::Update, "R1", {}, {"新标题", "新内容",
            ReminderTiming{0, 0, ReminderCalendarRule{ReminderCalendarKind::Daily, "Asia/Shanghai", 10, 30}}}};
        out->expected = state.rows.first();
        return delayed ? pending.task() : pr::completedTask();
    }
};

/** @brief 等待提醒回执、审批窗口与服务撤销完成，再核对各次变更和草稿。 */
void reminders()
{
    Scene scene;
    auto service = std::make_shared<ReminderStub>();
    auto provider = scene.services.stage<ReminderSessionPort>({reminderSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto& port = *scene.sessions;
    auto& state = service->state;
    port.state.selectedId = state.sessionId = "A";
    port.publish();
    state.historyId = "H";
    state.available = state.proposalAvailable = true;
    const auto due = QDateTime::currentMSecsSinceEpoch() + 300000;
    state.rows = {{{{"H", "id", "A", "活动提醒", "旧内容", due, 0}, due}, {}},
                  {{{"H", "old", "A", "已停用", "隐藏", due, 0}, 0, 0, 0, true}, {}}};
    state.inbox = {{"id", "旧标题", "提醒文本", due - 300000}};
    scene.view->bindReminders(scene.services.find<ReminderSessionPort>({reminderSessionKey}).value());
    scene.editor()->setPlainText("/reminder");
    scene.button("LoomAiSend")->click();
    QPointer<QDialog> dlg = child<QDialog>(*scene.view, "LoomAiReminderDialog");
    auto* title = child<QLineEdit>(*dlg, "LoomAiReminderTitle");
    auto* body = child<QPlainTextEdit>(*dlg, "LoomAiReminderPrompt");
    auto fill = [&] { title->setText("事项"); body->setPlainText("核对报告"); };
    fill();
    auto* create = scene.button("LoomAiCreateReminder");
    auto& changes = service->changes;
    // 替身先记录动作，界面收到异步回执后才允许下一次点击。
    auto awaitChange = [&](int count) {
        CHECK(QTest::qWaitFor([&] { return changes.size() == count && dlg && dlg->isEnabled(); }));
    };
    create->click();
    awaitChange(1);
    CHECK(title->text().isEmpty() && body->toPlainText().isEmpty());
    CHECK(changes.size() == 1 && changes[0].action == ReminderAction::Create);
    CHECK(changes[0].edit.timing && changes[0].edit.timing->firstAtUtcMs > 0 && !changes[0].edit.timing->calendar);
    fill();
    auto* kind = child<QComboBox>(*dlg, "LoomAiReminderKind");
    kind->setCurrentIndex(kind->findData("weekly"));
    child<QCheckBox>(*dlg, "LoomAiReminderDay3")->setChecked(true);
    create->click();
    awaitChange(2);
    CHECK(changes.size() == 2 && changes.last().edit.timing->calendar);
    CHECK(changes.last().edit.timing->calendar->kind == ReminderCalendarKind::Weekly);
    CHECK(changes.last().edit.timing->calendar->weekdays & 4);
    child<QListWidget>(*dlg, "LoomAiReminderSchedules")->setCurrentRow(0);
    scene.button("LoomAiEditReminder")->click();
    child<QLineEdit>(*dlg, "LoomAiReminderEditTitle")->setText("已改");
    scene.button("LoomAiSaveReminderEdit")->click();
    awaitChange(3);
    CHECK(changes.size() == 3 && changes.last().action == ReminderAction::Edit);
    CHECK(changes.last().expected && changes.last().expected->entry.definition.id == "id");
    CHECK(changes.last().edit.title == "已改" && !changes.last().edit.timing);
    scene.button("LoomAiCancelReminder")->click();
    scene.button("LoomAiReject")->click();
    CHECK(QTest::qWaitFor([&] { return !dlg->findChild<QDialog*>("LoomAiReminderCancelConfirm"); }));
    CHECK(changes.size() == 3);
    scene.button("LoomAiCancelReminder")->click();
    scene.button("LoomAiApprove")->click();
    awaitChange(4);
    CHECK(changes.size() == 4 && changes.last().action == ReminderAction::Cancel);
    auto review = [&] { return dlg->findChild<QDialog*>("LoomAiReminderProposalReview"); };
    auto suggest = [&] {
        const auto expected = service->suggestions + 1;
        scene.button("LoomAiManageReminderByText")->click();
        auto* refs = child<QPlainTextEdit>(*dlg, "LoomAiReminderProposalReferences");
        CHECK(refs->toPlainText() == "R1 · 活动提醒");
        CHECK(child<QLabel>(*dlg, "LoomAiReminderProposalScope")->text().contains(scene.models->route.endpoint));
        child<QPlainTextEdit>(*dlg, "LoomAiReminderProposalInput")->setPlainText("改为每天");
        child<QCheckBox>(*dlg, "LoomAiReminderProposalUseExactTime")->setChecked(true);
        scene.button("LoomAiSendReminderProposal")->click();
        CHECK(QTest::qWaitFor([&] {
            return service->suggestions == expected && (service->delayed || review());
        }));
    };
    suggest();
    CHECK(service->suggestions == 1 && changes.size() == 4);
    CHECK(child<QPlainTextEdit>(*dlg, "LoomAiReminderProposalDetails")->toPlainText().contains("Asia/Shanghai"));
    review()->reject();
    CHECK(QTest::qWaitFor([&] { return !review(); }));
    CHECK(changes.size() == 4);
    service->delayed = true;
    suggest();
    state.proposalAvailable = false;
    // 先观察到定时刷新收回提议入口，再交付延迟结果。
    CHECK(QTest::qWaitFor([&] { return scene.button("LoomAiManageReminderByText")->isHidden(); }));
    state.proposalAvailable = true;
    service->delayed = false;
    service->pending.resolve();
    CHECK(QTest::qWaitFor([&] { return review() != nullptr; }));
    service->pending = pr::Promise<void>();
    scene.button("LoomAiConfirmReminderProposal")->click();
    awaitChange(5);
    CHECK(changes.size() == 5 && changes.last().action == ReminderAction::Edit && changes.last().id == "id");
    CHECK(changes.last().edit.title == "新标题");
    CHECK(QTest::qWaitFor([&] { return !review(); }));
    suggest();
    ++scene.models->route.revision;
    scene.button("LoomAiConfirmReminderProposal")->click();
    CHECK(QTest::qWaitFor([&] { return !review(); }));
    CHECK(changes.size() == 5);
    scene.editor()->setPlainText("原草稿");
    scene.button("LoomAiUseReminder")->click();
    CHECK(QTest::qWaitFor([&] { return !dlg; }));
    CHECK(scene.editor()->toPlainText() == "原草稿\n提醒文本" && port.submissions.isEmpty());
    scene.editor()->setPlainText("/reminder");
    scene.button("LoomAiSend")->click();
    dlg = child<QDialog>(*scene.view, "LoomAiReminderDialog");
    service->delayed = true;
    suggest();
    scene.view->bindReminders({});
    CHECK(QTest::qWaitFor([&] { return !dlg; }));
    CHECK(service->cancellation.isCancellationRequested() && !scene.view->findChild<QDialog*>("LoomAiReminderDialog"));
    service->pending.resolve();
    CHECK(QTest::qWaitFor([&] { return provider.snapshot().value().activeCalls == 0; }));
    CHECK(changes.size() == 5 && port.submissions.isEmpty());
    (void)provider.retire();
    (void)provider.release();
}

struct ScheduleStub final : ScheduleSessionPort {
    ScheduleSnapshot state;
    QVector<SubmitIntent> intents;
    QStringList cancels;
    ScheduleSnapshot schedules() const override { return state; }
    pr::Task<void> schedule(SubmitIntent intent, QString historyId, qint64 due, qint64 expires,
                            std::optional<ReminderCalendarRule> rule, int maxRuns,
                            QString templateId, QVector<WorkflowTextField> fields) override
    {
        CHECK(intent.sessionId == state.sessionId && historyId == state.historyId && !intent.file && !intent.image);
        CHECK(intent.workspaceId == state.workspaceId && intent.agent && !intent.submissionId.isEmpty());
        if (templateId.isEmpty()) {
            CHECK(!rule && maxRuns == 1 && due > 0 && expires > due && fields.isEmpty());
            CHECK(intent.text == "总结" && intent.document && intent.document->name == "source.md");
            CHECK(intent.document->approvedEndpoint == intent.route.endpoint && intent.document->approvedModel == intent.route.model);
        } else {
            CHECK(templateId == "template" && rule && maxRuns == 4 && due == 0 && expires > 0);
            CHECK(!intent.document && fields.size() == 1 && fields.first().id == "topic" && fields.first().text == "明确需求");
        }
        intents.append(intent);
        return pr::completedTask();
    }
    pr::Task<void> cancel(QString history, QString session, QString id) override
    {
        CHECK(history == state.historyId && session == state.sessionId);
        cancels << id;
        return pr::completedTask();
    }
};

void schedules()
{
    Scene scene;
    auto service = std::make_shared<ScheduleStub>();
    auto provider = scene.services.stage<ScheduleSessionPort>({scheduleSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto& port = *scene.sessions;
    auto& state = service->state;
    port.state.selectedId = state.sessionId = "A";
    port.state.selectedWorkspaceId = state.workspaceId = "ws";
    port.state.agentAvailable = true;
    port.state.presets = {{"material-workflow", "资料摘要"}};
    port.publish();
    state.historyId = "history";
    state.available = state.recurring = state.templateOnce = state.templateRecurring = true;
    state.rows = {{"existing", "报告", "model", "等待中", 0, true}};
    scene.view->bindSchedules(scene.services.find<ScheduleSessionPort>({scheduleSessionKey}).value());
    auto sendText = [&](const QString& text) {
        scene.editor()->setPlainText(text);
        scene.button("LoomAiSend")->click();
        wait();
    };
    sendText("/schedule");
    auto* dialog = child<QDialog>(*scene.view, "LoomAiScheduledWorkflowDialog");
    scene.button("LoomAiScheduledWorkflowCancel")->click();
    wait();
    CHECK(service->cancels.size() == 1 && service->cancels.first() == "existing");
    const QByteArray contents("资料快照");
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path = dir.filePath("source.md");
    auto write = [&](QByteArray bytes) {
        QFile file(path);
        CHECK(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
    };
    write(contents);
    scene.button("LoomAiScheduledWorkflowChoose")->click();
    wait();
    auto* picker = child<QFileDialog>(*dialog, "LoomAiScheduledWorkflowPicker");
    CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)));
    picker->reject();
    child<QPlainTextEdit>(*dialog, "LoomAiScheduledWorkflowPrompt")->setPlainText("总结");
    scene.button("LoomAiScheduledWorkflowReviewButton")->click();
    wait();
    CHECK(service->intents.isEmpty() && port.submissions.isEmpty());
    CHECK(child<QPlainTextEdit>(*scene.view, "LoomAiScheduledWorkflowReviewPreview")->toPlainText() == "资料快照");
    CHECK(child<QLabel>(*scene.view, "LoomAiScheduledWorkflowReviewSha256")->text() ==
          QString::fromLatin1(QCryptographicHash::hash(contents, QCryptographicHash::Sha256).toHex()));
    write("内容已改变");
    scene.button("LoomAiScheduledWorkflowConfirm")->click();
    wait();
    CHECK(service->intents.size() == 1 && service->intents.last().document->utf8 == contents);
    scene.button("LoomAiScheduledWorkflowReviewButton")->click();
    wait();
    ++scene.models->route.revision;
    scene.button("LoomAiScheduledWorkflowConfirm")->click();
    wait();
    CHECK(service->intents.size() == 1);
    dialog->reject();
    wait();

    auto workflow = std::make_shared<WorkflowStub>();
    auto workflows = scene.services.stage<WorkflowSessionPort>({workflowSessionKey}, workflow).value();
    CHECK(workflows.publish().hasValue());
    workflow->state.sessionId = "A";
    workflow->state.templates = {{"template", "流程", {{"topic", "主题"}}}};
    scene.view->bindWorkflows(scene.services.find<WorkflowSessionPort>({workflowSessionKey}).value());
    sendText("/workflow");
    child<QPlainTextEdit>(*scene.view, "LoomAiWorkflowInput")->setPlainText("明确需求");
    scene.button("LoomAiWorkflowSchedule")->click();
    wait();
    auto* kind = child<QComboBox>(*scene.view, "LoomAiScheduledWorkflowKind");
    kind->setCurrentIndex(kind->findData("daily"));
    child<QSpinBox>(*scene.view, "LoomAiScheduledWorkflowMaxRuns")->setValue(4);
    scene.button("LoomAiScheduledWorkflowReviewButton")->click();
    wait();
    CHECK(child<QPlainTextEdit>(*scene.view, "LoomAiScheduledWorkflowReviewPrompt")->toPlainText().contains("明确需求"));
    scene.button("LoomAiScheduledWorkflowConfirm")->click();
    wait();
    CHECK(service->intents.size() == 2 && workflow->starts == 0 && port.submissions.isEmpty());
    scene.view->bindSchedules({});
    scene.view->bindWorkflows({});
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiScheduledWorkflowDialog"));
    (void)provider.retire();
    (void)provider.release();
    (void)workflows.retire();
    (void)workflows.release();

    sendText("/material-workflow");
    sendText("资料摘要");
    CHECK(port.submissions.isEmpty() && scene.button("LoomAiMode")->isChecked());
    sendText("/attach");
    auto* file = child<QFileDialog>(*scene.view, "LoomAiDocumentPicker");
    CHECK(QMetaObject::invokeMethod(file, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)));
    file->reject();
    sendText("资料摘要");
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.size() == 1 && port.submissions.first().presetId == "material-workflow");
    CHECK(port.submissions.first().agent && port.submissions.first().document->utf8 == "内容已改变");
    port.acceptance.resolve();
    wait();
}

struct ArtifactStub final : ReadArtifactSessionPort {
    ReadArtifactSnapshot state;
    ReadArtifactPreview preview;
    int retained = 0, opened = 0;
    bool delayed = false;
    pr::Promise<void> ready;
    QVector<SubmitIntent> intents;
    QVector<ReadArtifactExcerpt> excerpts;
    ReadArtifactSnapshot readArtifacts() const override { return state; }
    pr::Task<void> approveAndRetain(QString run, QString action) override
    {
        CHECK(state.pendingReads.value(run) == action);
        ++retained;
        return pr::completedTask();
    }
    pr::Task<void> openReadArtifact(QString session, QString run, std::shared_ptr<ReadArtifactPreview> out) override
    {
        CHECK(state.sessionId == session && state.artifacts.contains(run));
        ++opened;
        *out = preview;
        return delayed ? ready.task() : pr::completedTask();
    }
    pr::Task<void> submitReadExcerpt(SubmitIntent input, ReadArtifactExcerpt excerpt) override
    {
        CHECK(input.currentOnly && !input.agent && !input.document && !input.image && !input.search && !input.file);
        CHECK(input.presetId.isEmpty() && input.historyApproval.isEmpty() && input.sessionId == state.sessionId);
        CHECK(input.workspaceId == state.workspaceId && input.route.model == preview.route.model);
        CHECK(excerpt.runId == preview.runId && excerpt.permit == preview.permit);
        intents.append(input);
        excerpts.append(excerpt);
        return pr::completedTask();
    }
};

void readArtifacts()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto service = std::make_shared<ArtifactStub>();
    auto provider = scene.services.stage<ReadArtifactSessionPort>({readArtifactSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto& state = service->state;
    state.sessionId = port.state.selectedId = "A";
    state.workspaceId = port.state.selectedWorkspaceId = "workspace";
    state.available = port.state.agentAvailable = true;
    port.state.workspaces = {{"workspace", "工作区", "D:/local", "root"}};
    port.state.sessions = {{"A", "本地原文", "workspace"}};
    SessionTurn turn{"R", "检索", {}, {}, true};
    turn.agent = true;
    turn.pendingActionId = "search";
    turn.pendingActionSummary = "查找目录";
    auto publish = [&] {
        port.state.turns = {turn};
        port.publish();
        wait();
    };
    publish();
    auto* retain = child<QCheckBox>(*scene.view, "LoomAiRetainWorkspaceReadArtifact");
    auto* allow = scene.button("LoomAiAllowTool");
    CHECK(!retain->isVisible());
    scene.view->bindReadArtifacts(scene.services.find<ReadArtifactSessionPort>({readArtifactSessionKey}).value());
    CHECK(!retain->isVisible());
    auto ask = [&](QString action) {
        turn.pendingActionId = action;
        turn.pendingActionSummary = "读取说明.md";
        state.pendingReads.insert("R", action);
        publish();
        CHECK(retain->isVisible() && !retain->isChecked());
    };
    ask("read1");
    allow->click();
    wait();
    CHECK(port.decisions == 1 && port.approved && service->retained == 0);
    ask("read2");
    retain->click();
    scene.button("LoomAiDenyTool")->click();
    wait();
    CHECK(port.decisions == 2 && !port.approved && service->retained == 0);
    ask("read3");
    retain->click();
    state.available = false;
    allow->click();
    wait();
    CHECK(!retain->isVisible() && allow->isEnabled() && port.decisions == 2 && service->retained == 0);
    state.available = true;
    ask("read4");
    retain->click();
    QTest::mousePress(allow, Qt::LeftButton);
    ask("read5");
    QTest::mouseRelease(allow, Qt::LeftButton);
    CHECK(service->retained == 0 && port.decisions == 2);
    retain->click();
    allow->click();
    wait();
    CHECK(service->retained == 1 && port.decisions == 2);

    turn.running = false;
    turn.answer = "检索报告";
    turn.searchMetadata = "metadata";
    turn.pendingActionId.clear();
    turn.pendingActionSummary.clear();
    state.pendingReads.clear();
    state.artifacts.append("R");
    port.state.historyApproval = QByteArray(64, '1');
    publish();
    auto* open = scene.button("LoomAiOpenWorkspaceReadArtifact");
    CHECK(open->isVisible() && scene.button("LoomAiSearchResults")->isVisible());
    auto& preview = service->preview;
    const auto prefix = QString::fromUtf8("首行🙂\n");
    const auto wanted = QString::fromUtf8("片段\n正文");
    preview = {"A", "workspace", "R", "说明.md", prefix + wanted + "a" + QString(5000, QChar(u'文')),
               QByteArray(64, 'a'), "single-use", false, scene.models->route};
    auto select = [&](int start, int length) {
        auto* body = child<QPlainTextEdit>(*scene.view, "LoomAiWorkspaceReadArtifactText");
        CHECK(body->isReadOnly());
        auto cursor = body->textCursor();
        cursor.setPosition(start);
        cursor.setPosition(start + length, QTextCursor::KeepAnchor);
        body->setTextCursor(cursor);
    };
    scene.button("LoomAiMode")->click();
    CHECK(scene.button("LoomAiMode")->isChecked());
    open->click();
    wait();
    auto* use = scene.button("LoomAiUseWorkspaceReadArtifact");
    CHECK(!use->isEnabled());
    select(2, 1); // Only the high surrogate of the emoji.
    CHECK(!use->isEnabled());
    select(prefix.size() + wanted.size(), 1367);
    CHECK(!use->isEnabled());
    select(prefix.size() + wanted.size(), 1366); // One ASCII byte and 1365 three-byte characters.
    CHECK(use->isEnabled());
    select(prefix.size(), wanted.size());
    use->click();
    wait();
    CHECK(!scene.button("LoomAiMode")->isChecked() && !scene.button("LoomAiMode")->isEnabled());
    CHECK(scene.button("LoomAiRemoveAttachment")->isVisible());
    scene.editor()->setPlainText("概述这段");
    auto confirm = [&] {
        scene.button("LoomAiSend")->click();
        wait();
        CHECK(child<QPlainTextEdit>(*scene.view, "LoomAiConfirmExcerpt")->toPlainText() == wanted);
        CHECK(child<QLabel>(*scene.view, "LoomAiConfirmMessage")->text().contains("说明.md"));
        CHECK(!scene.view->findChild<QDialog*>("LoomAiHistoryConsent"));
    };
    confirm();
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(service->intents.isEmpty() && scene.editor()->toPlainText() == "概述这段");
    confirm();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.isEmpty() && service->intents.size() == 1 && service->intents.first().text == "概述这段");
    const auto& selection = service->excerpts.first();
    CHECK(selection.start == prefix.size() && selection.length == wanted.size());
    CHECK(selection.selectionSha256 == QCryptographicHash::hash(wanted.toUtf8(), QCryptographicHash::Sha256).toHex());
    CHECK(scene.editor()->toPlainText().isEmpty() && !scene.button("LoomAiRemoveAttachment")->isVisible());

    open->click();
    wait();
    select(prefix.size(), wanted.size());
    scene.button("LoomAiUseWorkspaceReadArtifact")->click();
    wait();
    scene.editor()->setPlainText("变更后保留草稿");
    confirm();
    ++scene.models->route.revision;
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(service->intents.size() == 1 && port.submissions.isEmpty());
    CHECK(!scene.button("LoomAiRemoveAttachment")->isVisible() && scene.editor()->toPlainText() == "变更后保留草稿");
    preview.archived = port.state.sessions.first().archived = true;
    preview.permit.clear();
    publish();
    open->click();
    wait();
    select(prefix.size(), wanted.size());
    CHECK(!scene.button("LoomAiUseWorkspaceReadArtifact")->isEnabled());
    child<QDialog>(*scene.view, "LoomAiWorkspaceReadArtifact")->reject();
    wait();
    service->delayed = true;
    open->click();
    wait();
    scene.view->bindReadArtifacts({});
    service->ready.resolve();
    wait();
    CHECK(!scene.view->findChild<QDialog*>("LoomAiWorkspaceReadArtifact"));
    CHECK(!open->isVisible() && scene.button("LoomAiSearchResults")->isVisible());
    (void)provider.retire();
    (void)provider.release();
}

struct PlanReviewStub final : PlanReviewSessionPort {
    PlanReviewSnapshot state;
    QVector<PlanReviewDecision> decisions;
    pr::Promise<void> pending;
    PlanReviewSnapshot planReview() const override { return state; }
    pr::Task<void> decidePlan(PlanReviewScope scope, PlanReviewDecision decision) override
    {
        CHECK(state.draft && scope.historyId == "history" && scope.conversationId == "A");
        CHECK(scope.workspaceId == "ws" && scope.runId == "review");
        CHECK(matchesPlanReviewDecision(*state.draft, decision));
        decisions.append(decision);
        return pending.task();
    }
};

void planReview()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto service = std::make_shared<PlanReviewStub>();
    auto& review = service->state;
    using State = PlanReviewState;
    using Choice = PlanReviewChoice;
    auto provider = scene.services.stage<PlanReviewSessionPort>({planReviewSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto attach = [&] { scene.view->bindPlanReviews(scene.services.find<PlanReviewSessionPort>({planReviewSessionKey}).value()); };
    auto visible = [&](const char* id) { return scene.view->findChild<QWidget*>(id) != nullptr; };
    auto status = [&] { return child<QLabel>(*scene.view, "LoomAiPlanReviewStatus")->text(); };
    auto send = [&](const QString& value) {
        scene.editor()->setPlainText(value);
        scene.button("LoomAiSend")->click();
        wait();
    };
    port.state.selectedId = "A";
    port.state.selectedWorkspaceId = "ws";
    port.state.sessions = {{"A", "测试计划", "ws"}};
    port.state.agentAvailable = true;
    port.state.presets = {{"plan-review", "制定计划并审核"}};
    port.state.historyApproval = QByteArray(64, 'a');
    port.publish();
    send("/plan-review");
    CHECK(port.submissions.isEmpty() && !scene.button("LoomAiMode")->isChecked());
    review.available = true;
    attach();
    send("/plan-review");
    CHECK(scene.button("LoomAiMode")->isChecked());
    send("请先生成计划供审核");
    CHECK(visible("LoomAiHistoryConsent") && port.submissions.isEmpty());
    scene.view->bindPlanReviews({});
    wait();
    CHECK(!visible("LoomAiHistoryConsent") && port.submissions.isEmpty());
    attach();
    send("请先生成计划供审核");
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(port.submissions.size() == 1);
    auto input = port.submissions.first();
    CHECK(input.presetId == "plan-review" && input.agent && !input.currentOnly && input.historyApproval == port.state.historyApproval);
    port.acceptance.resolve();
    wait();

    SessionTurn turn{"review", input.text, {}};
    turn.agent = true;
    turn.presetId = "plan-review";
    port.state.turns = {turn};
    review.draft = PlanReviewDraft{{"history", "A", "ws", "review"}, {{{"<b>核对需求</b>"}, {"分配任务"}}}};
    review.digest = planReviewDigest(*review.draft);
    review.state = State::Pending;
    review.mayDecide = true;
    port.publish();
    wait();
    CHECK(status() == "等待审核" && !visible("LoomAiPlanStep"));
    CHECK(scene.activity() == "approval");
    auto* steps = child<QPlainTextEdit>(*scene.view, "LoomAiPlanReviewSteps");
    CHECK(steps->isReadOnly() && steps->toPlainText() == "1. <b>核对需求</b>\n2. 分配任务");
    CHECK(!scene.button("LoomAiCopy")->isVisible());
    auto* stale = scene.button("LoomAiApprovePlanReview");
    QTest::mousePress(stale, Qt::LeftButton);
    review.draft->plan.steps[0].text = "更新后的计划";
    review.digest = planReviewDigest(*review.draft);
    port.publish();
    QTest::mouseRelease(stale, Qt::LeftButton);
    wait();
    CHECK(service->decisions.isEmpty());
    // The provider can change between the last published snapshot and a click.
    review.digest = "tampered";
    scene.button("LoomAiRejectPlanReview")->click();
    wait();
    CHECK(service->decisions.isEmpty() && !visible("LoomAiPlanReview"));
    CHECK(scene.activity() == "idle");
    review.draft->scope.workspaceId = "other";
    review.digest = planReviewDigest(*review.draft);
    port.publish();
    CHECK(!visible("LoomAiPlanReview"));
    review.draft->scope.workspaceId = "ws";
    review.digest = planReviewDigest(*review.draft);
    port.state.sessions.first().archived = true;
    port.publish();
    CHECK(!scene.button("LoomAiApprovePlanReview")->isEnabled());
    port.state.sessions.first().archived = false;
    review.available = false;
    port.publish();
    CHECK(!scene.button("LoomAiRejectPlanReview")->isEnabled());
    CHECK(scene.activity() == "idle");
    review.available = true;
    port.publish();
    scene.button("LoomAiApprovePlanReview")->click();
    scene.button("LoomAiRejectPlanReview")->click();
    wait();
    CHECK(service->decisions.size() == 1 && service->decisions.last().choice == Choice::Approve);
    CHECK(scene.activity() == "work");
    review.state = State::Decided;
    review.choice = Choice::Approve;
    review.busy = true;
    port.publish();
    scene.button("LoomAiCancelPlanReview")->click();
    wait();
    CHECK(port.cancelRun == "review");
    scene.view->bindPlanReviews({});
    review.busy = false;
    service->pending.resolve();
    service->pending = pr::Promise<void>();
    attach();
    wait();
    CHECK(status().contains("已记录批准") && !visible("LoomAiRejectPlanReview") && !visible("LoomAiApprovePlanReview"));
    CHECK(scene.activity() == "approval");
    CHECK(service->decisions.size() == 1);
    scene.button("LoomAiContinuePlanReview")->click();
    wait();
    CHECK(service->decisions.size() == 2 && service->decisions.last().choice == Choice::Approve);
    review.state = State::Approved;
    review.mayDecide = false;
    port.state.turns.first().answer = "- [ ] 更新后的计划\n- [ ] 分配任务";
    port.state.turns.first().events = {{"s1", "plan_step", "更新后的计划"}, {"s2", "plan_step", "分配任务"}};
    port.publish();
    service->pending.resolve();
    wait();
    CHECK(status() == "计划已批准" && !visible("LoomAiPlanReviewSteps") && !visible("LoomAiContinuePlanReview"));
    CHECK(scene.activity() == "idle");
    CHECK(!child<QTextBrowser>(*scene.view, "LoomAiReply")->isVisible());
    CHECK(scene.button("LoomAiCopy")->isVisible() && scene.button("LoomAiReport")->isVisible());
    child<QCheckBox>(*scene.view, "LoomAiPlanStep")->click();
    wait();
    CHECK(port.stepId == "s1" && port.stepChecked);
    port.state.sessions.first().archived = true;
    port.publish();
    CHECK(!child<QCheckBox>(*scene.view, "LoomAiPlanStep")->isEnabled());
    port.state.sessions.first().archived = false;
    port.state.turns = {turn};
    review.choice = Choice::Unspecified;
    review.state = State::Pending;
    review.mayDecide = true;
    service->pending = pr::Promise<void>();
    port.publish();
    scene.button("LoomAiRejectPlanReview")->click();
    wait();
    CHECK(service->decisions.size() == 3 && service->decisions.last().choice == Choice::Reject);
    review.choice = Choice::Reject;
    review.state = State::Decided;
    service->pending.reject(pr::makeError(pr::ErrorCode::ConfigConflict, "verification interrupted"));
    port.publish();
    wait();
    CHECK(status().contains("已记录拒绝") && !visible("LoomAiApprovePlanReview"));
    CHECK(scene.button("LoomAiContinuePlanReview")->text().contains("拒绝"));
    service->pending = pr::Promise<void>();
    scene.button("LoomAiContinuePlanReview")->click();
    wait();
    CHECK(service->decisions.size() == 4 && service->decisions.last().choice == Choice::Reject);
    review.state = State::Rejected;
    review.mayDecide = false;
    port.publish();
    service->pending.resolve();
    wait();
    CHECK(status() == "计划已拒绝" && !visible("LoomAiPlanStep") && !visible("LoomAiContinuePlanReview"));
    review.state = State::Expired;
    port.publish();
    CHECK(status() == "审核已失效" && !visible("LoomAiApprovePlanReview"));
    port.state.selectedId = "B";
    port.publish();
    CHECK(!visible("LoomAiPlanReview") && port.submissions.size() == 1);
    scene.view->bindPlanReviews({});
    (void)provider.retire();
    (void)provider.release();
}

struct RetryStub final : RetrySessionPort {
    QVector<RetryOffer> offers;
    QVector<QByteArray> tokens;
    QStringList requests;
    ModelRoute route;
    pr::Promise<void> acceptance;
    QVector<RetryOffer> retries() const override { return offers; }
    pr::Task<void> retry(QByteArray token, QString requestId, ModelRoute selected) override
    {
        tokens.push_back(token);
        requests.push_back(requestId);
        route = selected;
        return acceptance.task();
    }
};

void retry()
{
    Scene scene;
    auto& sessions = *scene.sessions;
    auto& state = sessions.state;
    auto& route = scene.models->route;
    auto retries = std::make_shared<RetryStub>();
    auto provider = scene.services.stage<RetrySessionPort>({retrySessionKey}, retries).value();
    CHECK(provider.publish().hasValue());
    const auto attach = [&] {
        scene.view->bindRetries(scene.services.find<RetrySessionPort>({retrySessionKey}).value());
    };
    const auto button = [&](const QString& run) -> QPushButton* {
        for (auto* item : scene.view->findChildren<QPushButton*>("LoomAiRetryTurn"))
            if (item->property("runId").toString() == run && item->isVisible()) return item;
        return nullptr;
    };
    const auto consent = [&] { return scene.view->findChild<QDialog*>("LoomAiRetryConsent"); };
    const auto open = [&](const QString& run) {
        CHECK(button(run));
        button(run)->click();
        wait();
        CHECK(consent() && consent()->isVisible() && scene.button("LoomAiReject")->isDefault());
        CHECK(!scene.view->findChild<QDialog*>("LoomAiHistoryConsent"));
        auto* body = child<QLabel>(*consent(), "LoomAiConfirmMessage");
        CHECK(body->textFormat() == Qt::PlainText);
        return body->text();
    };
    state.selectedId = "A";
    state.sessions = {{"A", "Retry"}};
    state.historyApproval = "existing-history-consent-required";
    state.agentAvailable = true;
    state.presets = {{"skill-routing", "自动技能"}};
    SessionTurn failed{"failed", "<b>原问题</b>\n第二行", {}, "服务不可用"};
    failed.model = route.model;
    failed.endpoint = route.endpoint;
    failed.materialName = "original.md";
    SessionTurn cancelled{"cancelled", "取消的任务", {}, {}, false, true, true};
    cancelled.model = route.model;
    cancelled.endpoint = route.endpoint;
    cancelled.presetId = "skill-routing";
    SessionTurn image{"image", "说明图片", {}, "已中断", false, true};
    image.model = route.model;
    image.endpoint = route.endpoint;
    image.materialName = "original.png";
    auto completed = failed;
    completed.runId = "completed";
    completed.error.clear();
    completed.answer = "完成";
    state.turns = {failed, cancelled, image, completed};
    retries->offers = {
        {"A", "failed", route.model, route.endpoint, {}, false, false, {"original.md"}, {}, "source-a"},
        {"A", "cancelled", route.model, route.endpoint, "skill-routing", true, false, {}, {"摘要", "分类"}, "source-b"},
        {"A", "image", route.model, route.endpoint, {}, false, true, {"original.png"}, {}, "source-c"},
        {"A", "completed", route.model, route.endpoint, {}, false, false, {}, {}, "invalid"}
    };
    sessions.publish();
    CHECK(!button("failed"));
    attach();
    wait();
    CHECK(button("failed"));
    CHECK(button("cancelled"));
    CHECK(!button("image") && !button("completed"));
    state.agentAvailable = false;
    sessions.publish();
    CHECK(!button("cancelled") && button("failed"));
    state.agentAvailable = true;
    state.sessions[0].archived = true;
    sessions.publish();
    CHECK(!button("failed") && !button("cancelled"));
    state.sessions[0].archived = false;
    retries->offers[0].endpoint += "/different";
    sessions.publish();
    CHECK(!button("failed"));
    retries->offers[0].endpoint = route.endpoint;
    retries->offers[0].attachmentNames.clear();
    sessions.publish();
    CHECK(!button("failed"));
    retries->offers[0].attachmentNames.append("original.md");
    sessions.publish();

    QTemporaryDir dir;
    CHECK(dir.isValid());
    QFile draft(dir.filePath("draft.md"));
    CHECK(draft.open(QIODevice::WriteOnly) && draft.write("draft material") > 0);
    draft.close();
    scene.button("LoomAiMore")->click();
    wait();
    auto* menu = child<QMenu>(*scene.view, "LoomAiActions");
    child<QAction>(*menu, "LoomAiAddDocument")->trigger();
    menu->close();
    wait();
    auto* picker = child<QFileDialog>(*scene.view, "LoomAiDocumentPicker");
    CHECK(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, draft.fileName())));
    picker->reject();
    wait();
    scene.editor()->setPlainText("未发送的新问题");
    const auto preserved = [&] {
        CHECK(scene.editor()->toPlainText() == "未发送的新问题" && sessions.submissions.isEmpty());
        CHECK(scene.button("LoomAiRemoveAttachment")->isVisible() &&
              scene.button("LoomAiRemoveAttachment")->accessibleName().contains("draft.md"));
    };
    const auto message = open("failed");
    CHECK(scene.activity() == "approval");
    CHECK(message.contains(route.model) && message.contains(route.endpoint) && message.contains("original.md") &&
          message.contains("不附加会话历史") && !message.contains("draft.md") && !message.contains("未发送的新问题"));
    auto* prompt = child<QPlainTextEdit>(*consent(), "LoomAiRetryPrompt");
    CHECK(prompt->isReadOnly() && prompt->toPlainText() == failed.prompt);
    scene.button("LoomAiReject")->click();
    wait();
    CHECK(!consent() && retries->tokens.isEmpty());
    CHECK(scene.activity() == "idle");
    preserved();
    state.turns[0].agent = retries->offers[0].agent = true;
    state.turns[0].presetId = retries->offers[0].presetId = "material-workflow";
    sessions.publish();
    const auto workflow = open("failed");
    CHECK(workflow.contains("原资料") && workflow.contains("已批准的读取回执") &&
          workflow.contains("不会重复已完成的读取") && workflow.contains("仍需单独授权"));
    scene.button("LoomAiReject")->click();
    wait();
    state.turns[0].agent = retries->offers[0].agent = false;
    state.turns[0].presetId.clear();
    retries->offers[0].presetId.clear();
    sessions.publish();
    preserved();
    for (int n = 0; n < 31; ++n) retries->offers[1].skillChoices.append(QString(255, 'x') + QString::number(n));
    const auto agent = open("cancelled");
    CHECK(agent.contains("自动技能") && agent.contains("skill-routing"));
    auto* skills = child<QPlainTextEdit>(*consent(), "LoomAiRetrySkills");
    CHECK(skills->isReadOnly() && skills->height() <= 95 &&
          skills->toPlainText() == retries->offers[1].skillChoices.join('\n'));
    CHECK(scene.button("LoomAiApprove")->isVisible() && consent()->height() < scene.view->height());
    retries->offers[1].skillChoices.removeLast();
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(!consent() && retries->tokens.isEmpty());
    open("cancelled");
    retries->offers[1].token = "rotated";
    sessions.publish();
    wait();
    CHECK(!consent() && retries->tokens.isEmpty());

    open("failed");
    ++route.revision;
    route.imageInputEnabled = true;
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(!consent() && retries->tokens.isEmpty() && button("image"));
    CHECK(open("image").contains("original.png"));
    route.imageInputEnabled = false;
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(!button("image") && retries->tokens.isEmpty());
    open("failed");
    ++route.revision;
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(retries->tokens.isEmpty());
    open("failed");
    scene.view->bindRetries({});
    wait();
    CHECK(!consent() && !button("failed") && retries->tokens.isEmpty());
    attach();
    open("failed");
    scene.view->hide();
    wait();
    CHECK(!consent() && retries->tokens.isEmpty());
    scene.view->show();
    wait();
    preserved();

    open("failed");
    auto* confirm = scene.button("LoomAiApprove");
    confirm->click();
    confirm->click();
    wait();
    CHECK(retries->tokens.size() == 1 && retries->tokens.first() == "source-a" && !retries->requests.first().isEmpty());
    CHECK(scene.activity() == "work");
    CHECK(retries->route.model == route.model && retries->route.endpoint == route.endpoint &&
          retries->route.revision == route.revision && !button("cancelled") && !scene.button("LoomAiSend")->isEnabled());
    preserved();
    retries->acceptance.reject(pr::makeError(pr::ErrorCode::ConfigConflict, "retry declined"));
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->text() == "retry declined");
    CHECK(scene.activity() == "idle");
    preserved();
    retries->acceptance = pr::Promise<void>();
    open("failed");
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(retries->requests.size() == 2 && retries->requests.first() != retries->requests.last());
    retries->offers.removeFirst();
    sessions.publish();
    retries->acceptance.resolve();
    wait();
    CHECK(!button("failed") && scene.button("LoomAiSend")->isEnabled());
    preserved();

    retries->acceptance = pr::Promise<void>();
    open("cancelled");
    scene.button("LoomAiApprove")->click();
    wait();
    CHECK(retries->tokens.size() == 3 && retries->tokens.last() == "rotated");
    scene.view->bindRetries({});
    attach();
    retries->acceptance.reject(pr::makeError(pr::ErrorCode::ServiceRetiring, "obsolete"));
    wait();
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->text() != "obsolete" && scene.button("LoomAiSend")->isEnabled());
    preserved();
    open("cancelled");
    state.selectedId = "B";
    sessions.publish();
    wait();
    CHECK(!consent() && !button("cancelled") && retries->tokens.size() == 3);
    scene.view->bindRetries({});
    (void)provider.retire();
    (void)provider.release();
}

void preview()
{
    const auto font = QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyh.ttc");
    if (font >= 0) QApplication::setFont(QFont(QFontDatabase::applicationFontFamilies(font).first(), 10));
    auto palette = QApplication::palette();
    palette.setColor(QPalette::Window, QColor("#1c1d20"));
    palette.setColor(QPalette::WindowText, QColor("#f1f1f1"));
    palette.setColor(QPalette::Base, QColor("#232426"));
    palette.setColor(QPalette::Text, QColor("#f1f1f1"));
    palette.setColor(QPalette::Button, QColor("#28292a"));
    palette.setColor(QPalette::ButtonText, QColor("#f1f1f1"));
    QApplication::setPalette(palette);
    activityFlow(true);
    Scene scene;
    auto& port = *scene.sessions;
    scene.view->setAutoFillBackground(true);
    port.state.sessions = {{"A", "项目发布清单及回滚步骤审核", {}, true, false},
        {"B", "概述页面和工作区的区别", "space", false, false},
        {"D", "生成文档", "space", false, false}, {"C", "历史", {}, false, false}};
    port.state.workspaces = {{"space", "工作项目"}};
    port.state.selectedId = "B";
    port.state.turns = {{"run-2", "「开始」页面和工作区有什么区别？",
        "「开始」显示**插件管理**和对话。工作区决定当前会话使用哪些材料。\n\n"
        "1. 展开插件抽屉查看已安装插件。\n2. 点击箭头收起抽屉后输入消息。", {}, false, false}};
    port.publish();
    scene.button("LoomAiSessionsToggle")->click();
    wait();
    CHECK(scene.view->grab().save("chat.png"));
    scene.view->resize(420, 470);
    wait();
    auto* sidebar = child<QFrame>(*scene.view, "LoomAiSidebar");
    for (const auto* b : scene.view->findChildren<QPushButton*>("LoomAiRowMenu"))
        CHECK(b->mapTo(sidebar, b->rect().topRight()).x() < sidebar->width());
    CHECK(scene.view->grab().save("narrow.png"));
    scene.button("LoomAiModel")->click();
    CHECK(scene.button("LoomAiModelManage")->isVisible());
    scene.button("LoomAiModelManage")->click();
    wait();
    CHECK(child<QDialog>(*scene.view, "LoomAiModelSettings")->grab().save("models.png"));
    child<QDialog>(*scene.view, "LoomAiModelSettings")->reject();
    port.state.agentAvailable = true;
    port.state.turns.first().running = true;
    port.state.turns.first().agent = true;
    port.state.turns.first().answer.clear();
    port.state.turns.first().materialName = "说明.md";
    port.state.turns.first().pendingActionId = "read";
    port.state.turns.first().pendingActionSummary = "读取工作区中的说明.md";
    port.state.turns.first().endpoint = scene.models->route.endpoint;
    port.state.turns.first().model = scene.models->route.model;
    port.state.turns.first().events = {{"read", "工具", "请求读取资料"}};
    port.publish();
    scene.button("LoomAiMode")->click();
    wait();
    CHECK(scene.view->grab().save("agent-narrow.png"));
    scene.view->resize(880, 630);
    wait();
    CHECK(scene.view->grab().save("agent.png"));
}
} // namespace

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    try {
        if (app.arguments().contains("--preview")) { preview(); return 0; }
        const auto group = app.arguments().value(1);
        bool ran = false;
        auto run = [&](const char* name, std::initializer_list<void(*)()> cases) {
            if (!group.isEmpty() && group != name) return;
            ran = true;
            for (auto test : cases) test();
        };
        run("overview", {firstPanelLayout, interruptLabelMeasurement, overviewControls, quickModelSelection,
                         overviewLayout, conversationWidth});
        run("start_conversation", {admission, remountDraft, remountAdmission, remountHistory,
                                   activityScope, readingArea, navigation, settings, modelDiscovery});
        run("activity", {activityUpdates, activityStates, activityReading, activityWrapping, activityTheme});
        run("session_history", {catalog, summaries, persistence, detailViews, automaticTitles});
        run("materials", {browser, imageInput, documents});
        run("history_consent", {historyConsent});
        run("agent", {enhanced, goalApproval, search, completions, presets});
        run("workflows", {workflows, goals});
        run("reminders", {reminders});
        run("schedules", {schedules});
        run("read_artifacts", {readArtifacts});
        run("plan_review", {planReview});
        run("retry", {retry});
        run("auto_compaction", {automaticCompaction, stopAutomaticCompaction});
        run("search_skill", {searchSkill, searchSkillCompletion});
        run("directory_references", {directoryReferences});
        run("material_preview", {materialPreview});
        run("workspace_review", {workspaceReview, workspaceReviewConsent, workspaceReviewHistory});
        run("conversation_results", {deliverableCatalog, childNavigation, questionHistory});
        run("text_skills", {textSkills, textSkillFile});
        CHECK(ran);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "UI test failed: " << e.what() << '\n';
        return 1;
    }
}
