#include "sidebar.hpp"
#include "transcript.hpp"
#include "materials.hpp"

#include <plugin_runtime/qt/scheduler.hpp>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <iostream>
#include <stdexcept>

using namespace loom::chat;
using namespace loom_ai::ports;

namespace {
#define CHECK(value) do { if (!(value)) throw std::runtime_error(#value); } while (false)
#define UNTIL(value) CHECK(QTest::qWaitFor([&] { return (value); }, 1500))

template<class T>
T* child(QWidget& view, const char* name)
{
    auto* result = view.findChild<T*>(name);
    if (!result) throw std::runtime_error(name);
    return result;
}

struct SearchService final : HistorySearchSessionPort {
    struct Request {
        HistoryQuery query;
        pr::CancellationToken token;
        std::shared_ptr<HistoryResults> results;
        pr::Promise<void> ready;
    };
    QVector<Request> requests;
    int releases = 0, selections = 0;
    QString history, result;
    int index = -1;
    pr::Promise<void> selected;
    Task search(HistoryQuery query, pr::CancellationToken token, std::shared_ptr<HistoryResults> output) override
    {
        requests.append(Request{std::move(query), token, output, {}});
        return requests.last().ready.task();
    }
    void respond(int request, bool ranked = false)
    {
        auto& entry = requests[request];
        *entry.results = {"page-" + QString::number(request), ranked,
            {{"A", "first", "对话", "marker", false}, {"A", "target", "对话", "marker", true}}};
        entry.ready.resolve();
    }
    Task openHit(QString id, QString page, int row) override
    {
        ++selections;
        history = id;
        result = page;
        index = row;
        return selected.task();
    }
    Task releaseIndex() override { ++releases; return pr::completedTask(); }
};

void menuAction(Sidebar& sidebar, const QString& text)
{
    child<QPushButton>(sidebar, "LoomAiSessionMenu")->click();
    auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    CHECK(menu);
    for (auto* action : menu->findChildren<QAction*>()) {
        if (action->text() != text) continue;
        action->trigger();
        menu->close();
        QTest::qWait(15);
        return;
    }
    throw std::runtime_error(text.toStdString());
}

void historySearch()
{
    QTemporaryDir profile;
    CHECK(profile.isValid());
    auto scheduler = std::make_shared<pr::qt::QtScheduler>();
    pr::ServiceRegistry registry{scheduler};
    auto service = std::make_shared<SearchService>();
    auto provider = registry.stage<HistorySearchSessionPort>({historySearchSessionKey}, service).value();
    CHECK(provider.publish().hasValue());
    auto ref = registry.find<HistorySearchSessionPort>({historySearchSessionKey}).value();
    auto& requests = service->requests;
    SessionSnapshot state;
    state.sessions = {{"A", "private title", "alpha"}};
    state.workspaces = {{"alpha", "Alpha"}};
    {
        QWidget owner;
        auto* layout = new QHBoxLayout(&owner);
        Sidebar sidebar(&owner, [](SessionCommand) {}, [](QMenu*) {}, profile.path());
        GlassMap glass(&owner);
        Transcript log(&owner, glass, {}, {}, {}, {}, {});
        layout->addWidget(&sidebar);
        layout->addWidget(&log, 1);
        owner.resize(830, 510);
        owner.show();
        sidebar.render(state);
        sidebar.setCatalog("history-A", state.sessions);
        auto* search = child<QPushButton>(sidebar, "LoomAiHistorySearch");
        CHECK(search->isHidden());
        int revealed = 0;
        bool found = false;
        sidebar.bindHistorySearch(ref, scheduler, [&](const HistoryHit& hit, const QString& query) {
            ++revealed;
            found = log.revealMessage(hit.sessionId, hit.runId, hit.answer, query);
        });
        CHECK(!search->isHidden());
        search->click();
        auto* dialog = child<QDialog>(owner, "LoomAiHistorySearchDialog");
        auto* query = child<QLineEdit>(*dialog, "LoomAiHistoryQuery");
        auto* indexed = child<QCheckBox>(*dialog, "LoomAiIndexedHistorySearch");
        auto* hits = child<QListWidget>(*dialog, "LoomAiHistoryHits");
        auto* status = child<QLabel>(*dialog, "LoomAiHistorySearchStatus");
        CHECK(!indexed->isChecked());
        query->setText(QString(129, 'a'));
        CHECK(status->text().contains("过长"));
        query->setText("ignore");
        query->setText("  private    query  ");
        CHECK(requests.isEmpty());
        UNTIL(requests.size() == 1);
        CHECK(requests[0].query.historyId == "history-A" && !requests[0].query.archived &&
              !requests[0].query.indexed && !requests[0].query.workspaceId && requests[0].query.text == "private query");
        query->setText("marker");
        CHECK(requests[0].token.isCancellationRequested());
        UNTIL(requests.size() == 2);
        service->respond(1);
        UNTIL(hits->count() == 2 && status->text().contains("最近"));
        indexed->click();
        CHECK(requests[1].token.isCancellationRequested() && hits->count() == 0);
        UNTIL(requests.size() == 3 && requests[2].query.indexed);
        service->respond(2, true);
        UNTIL(status->text().contains("相关度"));
        service->respond(0);
        QTest::qWait(20);
        CHECK(hits->count() == 2 && status->text().contains("相关度"));
        CHECK(hits->item(0)->data(Qt::UserRole).toString() == "A" && !hits->item(0)->data(Qt::UserRole + 2).toBool());
        CHECK(hits->item(1)->data(Qt::UserRole + 1).toString() == "target" && hits->item(1)->data(Qt::UserRole + 2).toBool());
        hits->setCurrentRow(1);
        QTest::keyClick(hits, Qt::Key_Return);
        UNTIL(service->selections == 1);
        CHECK(service->history == "history-A" && service->result == "page-2" && service->index == 1);
        CHECK(!requests[2].token.isCancellationRequested() && !hits->isEnabled() && revealed == 0);
        log.display("A", {{"first", "marker", "first marker"}, {"target", "marker", "last marker"}}, false);
        service->selected.resolve();
        UNTIL(revealed == 1 && !owner.findChild<QDialog*>("LoomAiHistorySearchDialog"));
        CHECK(found && requests[2].token.isCancellationRequested());
        const auto replies = log.findChildren<QTextBrowser*>("LoomAiReply");
        CHECK(replies.size() == 2 && !replies[0]->textCursor().hasSelection());
        CHECK(replies[1]->textCursor().selectedText() == "marker");
        CHECK(!log.revealMessage("other", "target", true, "marker"));
        CHECK(!log.revealMessage("A", "no-run", false, "marker"));
        CHECK(log.revealMessage("A", "first", false, "marker"));
        CHECK(child<QTextBrowser>(log, "LoomAiPrompt")->textCursor().selectedText() == "marker");
        const QString prompt = "  🧭  起点   Alpha\t  Beta\n\n   终点  之后";
        log.display("A", {{"spaces", prompt, "其他文字\n\nAlpha\n\nBeta 之后"}}, false);
        log.navigate("alpha beta 终点");
        auto* directory = child<QDialog>(log, "LoomAiMessageDirectory");
        CHECK(child<QListWidget>(*directory, "LoomAiMessageList")->count() == 0);
        directory->reject();
        CHECK(log.revealMessage("A", "spaces", false, "alpha beta 终点"));
        const auto promptCursor = child<QTextBrowser>(log, "LoomAiPrompt")->textCursor();
        CHECK(promptCursor.selectionStart() == prompt.indexOf("Alpha"));
        CHECK(promptCursor.selectionEnd() == prompt.indexOf("终点") + 2);
        CHECK(promptCursor.selectedText().simplified() == "Alpha Beta 终点");
        CHECK(log.revealMessage("A", "spaces", true, "alpha beta"));
        CHECK(child<QTextBrowser>(log, "LoomAiReply")->textCursor().selectedText().simplified() == "Alpha Beta");
        SessionTurn plan{"plan", "marker", "- [ ] marker"};
        plan.events = {{"id", "plan_step", "marker"}};
        log.display("A", {plan}, true);
        CHECK(log.revealMessage("A", "plan", true, "marker"));
        CHECK(!child<QCheckBox>(log, "LoomAiPlanStep")->isEnabled());
        bool highlighted = false;
        for (auto* line : log.findChildren<QLabel*>()) if (line->selectedText() == "marker") highlighted = true;
        CHECK(highlighted);
        QFile prefs(profile.filePath("loom-ai-ui.json"));
        CHECK(prefs.open(QIODevice::ReadOnly));
        const auto bytes = prefs.readAll();
        CHECK(!bytes.contains("private") && !bytes.contains("marker") && !bytes.contains("history-A"));
        CHECK(CatalogSettings::read(profile.path(), "history-A").indexedHistorySearch);
        CHECK(!CatalogSettings::read(profile.path(), "history-B").indexedHistorySearch);
    }

    {
        Sidebar sidebar(nullptr, [](SessionCommand) {}, [](QMenu*) {}, profile.path());
        sidebar.show();
        sidebar.render(state);
        sidebar.setCatalog("history-A", state.sessions);
        int reveals = 0;
        sidebar.bindHistorySearch(ref, scheduler, [&](const HistoryHit&, const QString&) { ++reveals; });
        auto* search = child<QPushButton>(sidebar, "LoomAiHistorySearch");
        menuAction(sidebar, "Alpha");
        menuAction(sidebar, "查看已归档");
        search->click();
        auto* indexed = child<QCheckBox>(sidebar, "LoomAiIndexedHistorySearch");
        CHECK(indexed->isChecked());
        auto* query = child<QLineEdit>(sidebar, "LoomAiHistoryQuery");
        auto* status = child<QLabel>(sidebar, "LoomAiHistorySearchStatus");
        query->setText("蓝色");
        UNTIL(requests.size() == 4);
        CHECK(requests[3].query.workspaceId == QString("alpha") && requests[3].query.archived);
        service->respond(3);
        UNTIL(status->text().contains("字面匹配"));
        service->selected = pr::Promise<void>();
        QTest::keyClick(query, Qt::Key_Return);
        UNTIL(service->selections == 2);
        service->selected.reject(pr::makeError(pr::ErrorCode::InvalidArgument, "stale hit"));
        UNTIL(status->text() == "stale hit");
        CHECK(reveals == 0 && child<QListWidget>(sidebar, "LoomAiHistoryHits")->count() == 0);
        indexed->click();
        UNTIL(service->releases == 1 && requests.size() == 5);
        CHECK(!requests[4].query.indexed && requests[3].token.isCancellationRequested());
        sidebar.setCatalog("history-B", state.sessions);
        CHECK(requests[4].token.isCancellationRequested());
        service->respond(4);
        UNTIL(!sidebar.findChild<QDialog*>("LoomAiHistorySearchDialog"));
        menuAction(sidebar, "未分组");
        search->click();
        child<QLineEdit>(sidebar, "LoomAiHistoryQuery")->setText("marker");
        UNTIL(requests.size() == 6);
        CHECK(requests[5].query.workspaceId && requests[5].query.workspaceId->isEmpty());
        child<QDialog>(sidebar, "LoomAiHistorySearchDialog")->reject();
        CHECK(requests[5].token.isCancellationRequested());
        UNTIL(!sidebar.findChild<QDialog*>("LoomAiHistorySearchDialog"));
        search->click();
        service->respond(5);
        QTest::qWait(20);
        CHECK(child<QListWidget>(sidebar, "LoomAiHistoryHits")->count() == 0);
        child<QLineEdit>(sidebar, "LoomAiHistoryQuery")->setText("marker");
        UNTIL(requests.size() == 7);
        sidebar.bindHistorySearch({}, scheduler, {});
        CHECK(search->isHidden() && requests[6].token.isCancellationRequested());
        service->respond(6);
        QTest::qWait(20);
        CHECK(!sidebar.findChild<QDialog*>("LoomAiHistorySearchDialog") && reveals == 0);
        sidebar.focusSearch();
        CHECK(child<QLineEdit>(sidebar, "LoomAiSessionQuery")->isVisible());
    }
    (void)provider.retire();
    (void)provider.release();
    (void)scheduler->close();
}
} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try {
        historySearch();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "History search test failed: " << error.what() << '\n';
        return 1;
    }
}
