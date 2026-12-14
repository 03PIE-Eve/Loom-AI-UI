#include "workbench.hpp"
#include "files.hpp"
#include <plugin_runtime/module/qt_plugin.hpp>
#include <plugin_runtime/qt/scheduler.hpp>
#include <plugin_runtime/ui/start_page.hpp>
#include <plugin_runtime/ui/commands.hpp>

namespace pr = plugin_runtime;
namespace ui = plugin_runtime::ui;
using namespace loom_ai::ports;

namespace {
using FilesConnection = loom::chat::FilesConnection;

pr::Task<void> bindStart(const pr::Context& context, const loom::chat::Scheduler& scheduler,
                         const std::shared_ptr<FilesConnection>& files)
{
    const auto start = context.consume<ui::StartPageServiceV1>({ui::startPageServiceKey});
    const auto commands = context.consume<ui::CommandService>({"ui.commands"});
    const auto session = context.consume<SessionPort>({sessionKey});
    const auto summary = context.consume<SessionSummaryPort>({sessionSummaryKey});
    const auto models = context.consume<ModelSettingsPort>({modelSettingsKey});
    if (!start.hasValue()) return pr::failedTask(start.error());
    if (!commands.hasValue()) return pr::failedTask(commands.error());
    if (!session.hasValue()) return pr::failedTask(session.error());
    if (!summary.hasValue()) return pr::failedTask(summary.error());
    if (!models.hasValue()) return pr::failedTask(models.error());

    std::optional<pr::Result<std::shared_ptr<ui::StartPageHandleV1>>> page;
    const auto mounted = start.value().withService([&](ui::StartPageServiceV1& service) {
        page.emplace(service.add(context, {"conversation",
            [sessions = session.value(), settings = models.value(), summaries = summary.value(), scheduler, files]()
                -> std::unique_ptr<QWidget> {
                auto view = std::make_unique<loom::chat::Workbench>(sessions, settings, summaries, scheduler);
                if (!view->connected()) return {};
                files->bind(view->files());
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
        // The child waits for all providers. Their retirement withdraws both UI effects together.
        const auto files = std::make_shared<FilesConnection>();
        pr::Runtime connection([scheduler = std::make_shared<pr::qt::QtScheduler>(this), files](pr::Context child) {
            return bindStart(child, scheduler, files);
        }, {pr::ServiceRequirement::of<ui::StartPageServiceV1>({ui::startPageServiceKey}),
            pr::ServiceRequirement::of<ui::CommandService>({"ui.commands"}),
            pr::ServiceRequirement::of<SessionPort>({sessionKey}),
            pr::ServiceRequirement::of<SessionSummaryPort>({sessionSummaryKey}),
            pr::ServiceRequirement::of<ModelSettingsPort>({modelSettingsKey})});
        const auto linked = context.inject(connection);
        if (!linked.hasValue()) return pr::failedTask(linked.error());

        pr::Runtime browser([files](pr::Context child) {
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

class UiFactory final : public QObject, public pr::module::IQtPluginV1 {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.pluginruntime.IQtPluginV1/1.0" FILE "plugin_runtime_plugin_metadata.json")
    Q_INTERFACES(plugin_runtime::module::IQtPluginV1)
public:
    QStringList pluginIds() const override { return {QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID)}; }
    QObject* create(const QString& id) override
    {
        return id == QStringLiteral(PLUGIN_RUNTIME_QT_UI_PLUGIN_ID) ? new UiInstance : nullptr;
    }
};
#include "plugin.moc"
