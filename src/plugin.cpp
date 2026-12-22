#include "workbench.hpp"
#include "files.hpp"
#include "connections.hpp"
#include "catalog_settings.hpp"
#include <QStandardPaths>
#include <plugin_runtime/module/qt_plugin.hpp>
#include <plugin_runtime/qt/scheduler.hpp>
#include <plugin_runtime/ui/start_page.hpp>
#include <plugin_runtime/ui/commands.hpp>

namespace pr = plugin_runtime;
namespace ui = plugin_runtime::ui;
using namespace loom_ai::ports;

namespace {
using Connections = loom::chat::Connections;

pr::Task<void> bindStart(const pr::Context& context, const loom::chat::Scheduler& scheduler,
                         const std::shared_ptr<Connections>& bindings, const loom::chat::Sessions& sessions,
                         const std::shared_ptr<loom::chat::ComposerDrafts>& drafts)
{
    const auto start = context.consume<ui::StartPageServiceV1>({ui::startPageServiceKey});
    const auto commands = context.consume<ui::CommandService>({"ui.commands"});
    const auto summary = context.consume<SessionSummaryPort>({sessionSummaryKey});
    const auto models = context.consume<ModelSettingsPort>({modelSettingsKey});
    if (!start.hasValue()) return pr::failedTask(start.error());
    if (!commands.hasValue()) return pr::failedTask(commands.error());
    if (!summary.hasValue()) return pr::failedTask(summary.error());
    if (!models.hasValue()) return pr::failedTask(models.error());

    std::optional<pr::Result<std::shared_ptr<ui::StartPageHandleV1>>> page;
    const auto mounted = start.value().withService([&](ui::StartPageServiceV1& service) {
        page.emplace(service.add(context, {"conversation",
            [sessions, settings = models.value(), summaries = summary.value(), scheduler, bindings, drafts]()
                -> std::unique_ptr<QWidget> {
                auto view = std::make_unique<loom::chat::Workbench>(sessions, settings, summaries, scheduler, drafts);
                if (!view->connected()) return {};
                bindings->bind(view.get());
                return view;
            }}));
    });
    if (!mounted.hasValue()) return pr::failedTask(mounted.error());
    if (!page->hasValue()) return pr::failedTask(page->error());
    const auto handle = page->value();
    std::optional<pr::Result<ui::CommandHandle>> command;
    const auto registered = commands.value().withService([&](ui::CommandService& service) {
        command.emplace(service.add(context, {"open", "Open conversation on Start", [handle] {
            const auto shown = handle->reveal();
            return shown.hasValue() ? pr::completedTask() : pr::failedTask(shown.error());
        }, [handle] {
            const auto state = handle->snapshot();
            return state.hasValue() && state.value().widgetAlive && !state.value().retiring;
        }}));
    });
    if (!registered.hasValue()) return pr::failedTask(registered.error());
    if (!command->hasValue()) return pr::failedTask(command->error());

    pr::Promise<void> ready;
    const auto pending = std::make_shared<int>(2);
    for (const auto& task : {handle->ready(), command->value().ready()}) {
        task.thenOn(scheduler, [ready, pending](const pr::Result<void>& result) {
            if (!result.hasValue()) ready.reject(result.error());
            else if (--*pending == 0) ready.resolve();
        });
    }
    return ready.task();
}
} // namespace

class UiInstance final : public QObject, public pr::module::IQtInstanceV1 {
    Q_OBJECT
    Q_INTERFACES(plugin_runtime::module::IQtInstanceV1)
public:
    pr::Task<void> activate(pr::Context context) override
    {
        // 会话服务换代时撤回全部草稿。单独重挂桌面只重建开始页和命令。
        const auto bindings = std::make_shared<Connections>();
        pr::Runtime connection([scheduler = std::make_shared<pr::qt::QtScheduler>(this), bindings](pr::Context owner) {
            const auto sessions = owner.consume<SessionPort>({sessionKey});
            if (!sessions.hasValue()) return pr::failedTask(sessions.error());
            pr::Runtime page([scheduler, bindings, source = sessions.value(),
                              drafts = std::make_shared<loom::chat::ComposerDrafts>()](pr::Context child) {
                return bindStart(child, scheduler, bindings, source, drafts);
            }, {pr::ServiceRequirement::of<ui::StartPageServiceV1>({ui::startPageServiceKey}),
                pr::ServiceRequirement::of<ui::CommandService>({"ui.commands"}),
                pr::ServiceRequirement::of<SessionSummaryPort>({sessionSummaryKey}),
                pr::ServiceRequirement::of<ModelSettingsPort>({modelSettingsKey})});
            const auto mounted = owner.inject(page);
            return mounted.hasValue() ? pr::completedTask() : pr::failedTask(mounted.error());
        }, {pr::ServiceRequirement::of<SessionPort>({sessionKey})});
        const auto linked = context.inject(connection);
        if (!linked.hasValue()) return pr::failedTask(linked.error());

        const auto catalog = bindings->catalog->observe(context, modelCatalogKey);
        if (!catalog.hasValue()) return pr::failedTask(catalog.error());
        const auto details = bindings->details->observe(context, sessionDetailsKey);
        if (!details.hasValue()) return pr::failedTask(details.error());
        const auto workflows = bindings->workflows->observe(context, workflowSessionKey);
        if (!workflows.hasValue()) return pr::failedTask(workflows.error());
        const auto questions = bindings->questionHistory->observe(context, questionHistorySessionKey);
        if (!questions.hasValue()) return pr::failedTask(questions.error());
        const auto goals = bindings->goals->observe(context, goalSessionKey);
        if (!goals.hasValue()) return pr::failedTask(goals.error());
        const auto history = bindings->history->observe(context, historySearchSessionKey);
        if (!history.hasValue()) return pr::failedTask(history.error());
        const auto titles = bindings->titles->observe(context, titleSessionKey);
        if (!titles.hasValue()) return pr::failedTask(titles.error());
        const auto compaction = bindings->compaction->observe(context, autoCompactionSessionKey);
        if (!compaction.hasValue()) return pr::failedTask(compaction.error());
        const auto reminders = bindings->reminders->observe(context, reminderSessionKey);
        if (!reminders.hasValue()) return pr::failedTask(reminders.error());
        const auto schedules = bindings->schedules->observe(context, scheduleSessionKey);
        if (!schedules.hasValue()) return pr::failedTask(schedules.error());
        const auto artifacts = bindings->artifacts->observe(context, readArtifactSessionKey);
        if (!artifacts.hasValue()) return pr::failedTask(artifacts.error());
        const auto reviews = bindings->reviews->observe(context, planReviewSessionKey);
        if (!reviews.hasValue()) return pr::failedTask(reviews.error());
        const auto retries = bindings->retries->observe(context, retrySessionKey);
        if (!retries.hasValue()) return pr::failedTask(retries.error());
        const auto searchSkills = bindings->searchSkills->observe(context, workspaceSearchSkillSessionKey);
        if (!searchSkills.hasValue()) return pr::failedTask(searchSkills.error());
        const auto references = bindings->directories->observe(context, directoryReferenceSessionKey);
        if (!references.hasValue()) return pr::failedTask(references.error());
        const auto previews = bindings->previews->observe(context, materialPreviewSessionKey);
        if (!previews.hasValue()) return pr::failedTask(previews.error());
        const auto fileReviews = bindings->fileReviews->observe(context, workspaceReviewSessionKey);
        if (!fileReviews.hasValue()) return pr::failedTask(fileReviews.error());
        pr::Runtime browser([files = bindings->files](pr::Context child) {
            const auto browser = child.consume<WorkspaceBrowserPort>({workspaceBrowserKey});
            if (!browser.hasValue()) return pr::failedTask(browser.error());
            const auto directory = child.consume<WorkspaceFilesPort>({workspaceFilesKey});
            if (!directory.hasValue()) return pr::failedTask(directory.error());
            const auto binding = child.effect([files, source = browser.value(), listing = directory.value()]
                                              (pr::EffectSetupContext setup) {
                const auto cleanup = setup.addCleanup([files] {
                    files->detach();
                    return pr::completedTask();
                });
                if (!cleanup.hasValue()) return pr::failedTask(cleanup.error());
                files->attach(source, setup.cancellation(), listing);
                return pr::completedTask();
            }, workspaceBrowserKey);
            return binding.hasValue() ? binding.value().ready() : pr::failedTask(binding.error());
        }, {pr::ServiceRequirement::of<WorkspaceBrowserPort>({workspaceBrowserKey}),
            pr::ServiceRequirement::of<WorkspaceFilesPort>({workspaceFilesKey})});
        const auto optional = context.inject(browser);
        return optional.hasValue() ? pr::completedTask() : pr::failedTask(optional.error());
    }
};

class UiFactory final : public QObject, public pr::module::IQtPluginV1, public pr::module::IQtPluginDataUninstallV1 {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.pluginruntime.IQtPluginV1/1.0" FILE "plugin_runtime_plugin_metadata.json")
    Q_INTERFACES(plugin_runtime::module::IQtPluginV1 plugin_runtime::module::IQtPluginDataUninstallV1)
public:
    QStringList pluginIds() const override { return {QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID)}; }
    QObject* create(const QString& id) override
    {
        return id == QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID) ? new UiInstance : nullptr;
    }
    pr::Result<void> deleteLocalData(const QString& id, const QStringList&) override
    {
        if (id != QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID))
            return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::ConfigInvalid, "Unknown UI plugin"));
        const auto profile = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        if (!loom::chat::CatalogSettings::remove(profile))
            return pr::Result<void>::failure(pr::makeError(pr::ErrorCode::ConfigIo, "Could not remove loom-ai-ui.json"));
        return pr::Result<void>::success();
    }
};
#include "plugin.moc"
