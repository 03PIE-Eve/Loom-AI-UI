#include "workbench.hpp"
#include "files.hpp"
#include <plugin_runtime/qt/scheduler.hpp>

#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QFileDialog>
#include <QFontDatabase>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTest>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <iostream>
#include <stdexcept>

using namespace loom::chat;
using namespace loom_ai::ports;

namespace {
#define CHECK(test) do { if (!(test)) throw std::runtime_error(#test); } while (false)
void wait()
{
    QTest::qWait(25);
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
    pr::Promise<QStringList> response;
    pr::CancellationToken request;
    pr::Task<QStringList> discover(QString, pr::CancellationToken cancel) override
    {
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
    std::unique_ptr<Workbench> view;

    Scene()
    {
        CHECK(settings.publish().hasValue());
        CHECK(history.publish().hasValue());
        CHECK(summary.publish().hasValue());
        view = std::make_unique<Workbench>(services.find<SessionPort>({sessionKey}).value(),
            services.find<ModelSettingsPort>({modelSettingsKey}).value(),
            services.find<SessionSummaryPort>({sessionSummaryKey}).value(), scheduler);
        CHECK(view->connected());
        view->setProperty("PluginRuntimeReducedMotion", true);
        view->resize(920, 640);
        view->show();
        wait();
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
};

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
    QTest::keyClick(editor, Qt::Key_Return);
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(port.submissions.size() == 1);
    CHECK(!port.submissions[0].submissionId.isEmpty());
    CHECK(port.submissions[0].text == "测试");
    CHECK(port.submissions[0].route.model == "qwen35-4b");
    CHECK(editor->toPlainText() == "测试\n");
    port.acceptance.reject(pr::makeError(pr::ErrorCode::InvalidArgument, "request rejected"));
    wait();
    CHECK(editor->toPlainText() == "测试\n");
    CHECK(child<QLabel>(*scene.view, "LoomAiError")->text() == "request rejected");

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
    CHECK(editor->toPlainText() == "下次的草稿");
    CHECK(port.submissions.size() == 2);
    scene.button("LoomAiStop")->click();
    wait();
    CHECK(port.cancelRun == "run-1");
    port.state.turns[0].running = false;
    port.state.turns[0].cancelled = true;
    port.publish();
    CHECK(scene.button("LoomAiStop")->isHidden());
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
    wait();
    auto* dialog = child<QDialog>(*scene.view, "LoomAiModelSettings");
    CHECK(child<QLineEdit>(*dialog, "LoomAiCredential")->text().isEmpty());
    child<QPushButton>(*dialog, "LoomAiDiscover")->click();
    wait();
    child<QLineEdit>(*dialog, "LoomAiEndpoint")->setText("http://127.0.0.1:8001/v1/chat/completions");
    CHECK(scene.models->request.isCancellationRequested());
    scene.models->response.resolve(QStringList{"stale"});
    wait();
    auto* model = child<QLineEdit>(*dialog, "LoomAiModelId");
    CHECK(model->text() == "qwen35-4b");
    model->setText("local");
    child<QPushButton>(*dialog, "LoomAiSaveModel")->click();
    wait();
    CHECK(scene.models->current().model == "local");
    CHECK(scene.button("LoomAiModel")->text().contains("local"));
    scene.editor()->setPlainText("再见");
    scene.button("LoomAiSend")->click();
    wait();
    CHECK(scene.sessions->submissions[0].route.revision == 2);
    scene.view.reset();
    scene.sessions->acceptance.resolve();
    wait();
    CHECK(!scene.sessions->observer);
}

void catalog()
{
    Scene scene;
    auto& port = *scene.sessions;
    port.state.workspaces = {{"child", "子项目", "D:/Loom/work"}, {"root", "父项目", "D:/Loom"},
                             {"other", "相近前缀", "D:/Loom2"}};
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
    struct Panel final : WorkspaceBrowserPanel {
        BrowserStub* owner;
        QWidget frame;
        explicit Panel(BrowserStub* source) : owner(source) { owner->content = &frame; }
        QWidget& widget() noexcept override { return frame; }
        void setScope(const WorkspaceBrowserScope& current) override { owner->scope = current; }
        void open(const WorkspaceBrowserTarget&, const QString&) override {}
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
    CHECK(!toggle->isVisible());
    const auto ref = scene.services.find<WorkspaceBrowserPort>({workspaceBrowserKey}).value();
    binding.attach(ref, lifetime.token());
    CHECK(toggle->isVisible() && !browser->content->isVisible());
    port.state.selectedWorkspaceId = "project";
    port.state.workspaces = {{"project", "项目"}};
    port.publish();
    toggle->click();
    wait();
    CHECK(browser->content->isVisible() && browser->scope.workspaceId == "project");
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
    CHECK(browser->content.isNull() && !toggle->isVisible() && !remove->isVisible());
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

void enhanced()
{
    Scene scene;
    auto& port = *scene.sessions;
    auto* mode = scene.button("LoomAiMode");
    CHECK(mode->isHidden());
    port.state.agentAvailable = true;
    port.publish();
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
    port.state.turns = {run};
    port.publish();
    port.acceptance.resolve();
    wait();
    scene.button("LoomAiRunActivity")->click();
    CHECK(child<QLabel>(*scene.view, "LoomAiEvents")->text().contains("已选择资料"));
    CHECK(child<QLabel>(*scene.view, "LoomAiToolSummary")->text().contains("读取 test.txt"));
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
    for (bool pdf : {false, true}) {
        scene.button(pdf ? "LoomAiExportPdf" : "LoomAiExportMarkdown")->click();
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
        admission();
        navigation();
        settings();
        catalog();
        summaries();
        browser();
        imageInput();
        enhanced();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "UI test failed: " << e.what() << '\n';
        return 1;
    }
}
