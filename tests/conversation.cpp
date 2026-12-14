#include "workbench.hpp"
#include <plugin_runtime/qt/scheduler.hpp>

#include <QApplication>
#include <QDialog>
#include <QFontDatabase>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTest>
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
};

struct Scene {
    std::shared_ptr<pr::qt::QtScheduler> scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::ServiceRegistry services{scheduler};
    std::shared_ptr<ModelsStub> models = std::make_shared<ModelsStub>();
    std::shared_ptr<SessionsStub> sessions = std::make_shared<SessionsStub>();
    pr::ProviderHandle settings = services.stage<ModelSettingsPort>({modelSettingsKey}, models).value();
    pr::ProviderHandle history = services.stage<SessionPort>({sessionKey}, sessions).value();
    std::unique_ptr<Workbench> view;

    Scene()
    {
        CHECK(settings.publish().hasValue());
        CHECK(history.publish().hasValue());
        view = std::make_unique<Workbench>(services.find<SessionPort>({sessionKey}).value(),
            services.find<ModelSettingsPort>({modelSettingsKey}).value(), scheduler);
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
        (void)settings.release();
        (void)history.release();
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
}
} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try {
        if (app.arguments().contains("--preview")) { preview(); return 0; }
        admission();
        navigation();
        settings();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "UI test failed: " << e.what() << '\n';
        return 1;
    }
}
