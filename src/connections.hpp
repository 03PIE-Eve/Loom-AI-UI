#pragma once
#include "files.hpp"

namespace loom::chat {
// Each optional service has a separate runtime lifetime. A missing or replaced
// enhancement must not retire the Start widget or interrupt direct chat.
template<class Port>
class Connection final : public std::enable_shared_from_this<Connection<Port>> {
public:
    using Source = std::optional<pr::ServiceRef<Port>>;
    using Setter = void (Workbench::*)(Source);
    explicit Connection(Setter setter) : setter_(setter) {}

    void bind(Workbench* view)
    {
        if (view_) (view_.data()->*setter_)({});
        view_ = view;
        if (view_ && source_) (view_.data()->*setter_)(source_);
    }

    pr::Result<void> observe(const pr::Context& context, const char* key)
    {
        pr::Runtime watcher([self = this->shared_from_this(), key](pr::Context child) {
            const auto found = child.consume<Port>({key});
            if (!found.hasValue()) return pr::failedTask(found.error());
            const auto bound = child.effect([self, ref = found.value()](pr::EffectSetupContext setup) {
                const auto cleanup = setup.addCleanup([self] {
                    self->update({});
                    return pr::completedTask();
                });
                if (!cleanup.hasValue()) return pr::failedTask(cleanup.error());
                self->update(ref);
                return pr::completedTask();
            }, key);
            return bound.hasValue() ? bound.value().ready() : pr::failedTask(bound.error());
        }, {pr::ServiceRequirement::of<Port>({key})});
        const auto child = context.inject(watcher);
        return child.hasValue() ? pr::Result<void>::success() : pr::Result<void>::failure(child.error());
    }

private:
    void update(Source source)
    {
        source_ = std::move(source);
        if (view_) (view_.data()->*setter_)(source_);
    }
    QPointer<Workbench> view_;
    Source source_;
    Setter setter_;
};

struct Connections {
    using Catalog = Connection<ports::ModelCatalogPort>;
    using Details = Connection<ports::SessionDetailsPort>;
    using Workflows = Connection<ports::WorkflowSessionPort>;
    using QuestionHistory = Connection<ports::QuestionHistorySessionPort>;
    using Goals = Connection<ports::GoalSessionPort>;
    using History = Connection<ports::HistorySearchSessionPort>;
    using Titles = Connection<ports::TitleSessionPort>;
    using AutoCompaction = Connection<ports::AutoCompactionSessionPort>;
    using Reminders = Connection<ports::ReminderSessionPort>;
    using Schedules = Connection<ports::ScheduleSessionPort>;
    using Artifacts = Connection<ports::ReadArtifactSessionPort>;
    using Reviews = Connection<ports::PlanReviewSessionPort>;
    using Retries = Connection<ports::RetrySessionPort>;
    using SearchSkills = Connection<ports::WorkspaceSearchSkillSessionPort>;
    using Directories = Connection<ports::DirectoryReferenceSessionPort>;
    using Previews = Connection<ports::MaterialPreviewSessionPort>;
    using FileReviews = Connection<ports::WorkspaceReviewSessionPort>;
    std::shared_ptr<FilesConnection> files = std::make_shared<FilesConnection>();
    std::shared_ptr<Catalog> catalog = std::make_shared<Catalog>(&Workbench::bindModelCatalog);
    std::shared_ptr<Details> details = std::make_shared<Details>(&Workbench::bindDetails);
    std::shared_ptr<Workflows> workflows = std::make_shared<Workflows>(&Workbench::bindWorkflows);
    std::shared_ptr<QuestionHistory> questionHistory = std::make_shared<QuestionHistory>(&Workbench::bindQuestionHistory);
    std::shared_ptr<Goals> goals = std::make_shared<Goals>(&Workbench::bindGoals);
    std::shared_ptr<History> history = std::make_shared<History>(&Workbench::bindHistorySearch);
    std::shared_ptr<Titles> titles = std::make_shared<Titles>(&Workbench::bindTitles);
    std::shared_ptr<AutoCompaction> compaction = std::make_shared<AutoCompaction>(&Workbench::bindAutoCompaction);
    std::shared_ptr<Reminders> reminders = std::make_shared<Reminders>(&Workbench::bindReminders);
    std::shared_ptr<Schedules> schedules = std::make_shared<Schedules>(&Workbench::bindSchedules);
    std::shared_ptr<Artifacts> artifacts = std::make_shared<Artifacts>(&Workbench::bindReadArtifacts);
    std::shared_ptr<Reviews> reviews = std::make_shared<Reviews>(&Workbench::bindPlanReviews);
    std::shared_ptr<Retries> retries = std::make_shared<Retries>(&Workbench::bindRetries);
    std::shared_ptr<SearchSkills> searchSkills = std::make_shared<SearchSkills>(&Workbench::bindSearchSkills);
    std::shared_ptr<Directories> directories = std::make_shared<Directories>(&Workbench::bindDirectoryReferences);
    std::shared_ptr<Previews> previews = std::make_shared<Previews>(&Workbench::bindMaterialPreviews);
    std::shared_ptr<FileReviews> fileReviews = std::make_shared<FileReviews>(&Workbench::bindWorkspaceReviews);
    void bind(Workbench* view)
    {
        files->bind(view->files());
        catalog->bind(view);
        details->bind(view);
        workflows->bind(view);
        questionHistory->bind(view);
        goals->bind(view);
        history->bind(view);
        titles->bind(view);
        compaction->bind(view);
        reminders->bind(view);
        schedules->bind(view);
        artifacts->bind(view);
        reviews->bind(view);
        retries->bind(view);
        searchSkills->bind(view);
        directories->bind(view);
        previews->bind(view);
        fileReviews->bind(view);
    }
};
} // namespace loom::chat
