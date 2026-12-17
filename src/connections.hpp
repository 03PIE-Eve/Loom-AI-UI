/** @file connections.hpp
 * @brief 为可重建的会话视图保留当前可用的增强服务。
 */
#pragma once
#include "files.hpp"
#include <plugin_runtime/composition.hpp>

namespace loom::chat {
/** @brief 每项增强独立观察，服务退出时只解除本项绑定。 */
template<class Port>
class Connection final : public std::enable_shared_from_this<Connection<Port>> {
public:
    using Source = std::optional<pr::ServiceRef<Port>>;
    using Setter = void (Workbench::*)(Source);
    /** @brief 记录视图上同时处理绑定和撤销的成员函数。 */
    explicit Connection(Setter setter) : setter_(setter) {}

    /** @brief 先撤下旧视图的订阅，再将仍有效的服务交给新视图。 */
    void bind(Workbench* view)
    {
        if (view_) (view_.data()->*setter_)({});
        view_ = view;
        if (view_ && source_) (view_.data()->*setter_)(source_);
    }

    /** @brief 订阅归属插件实例，回调只访问仍在存活的视图。 */
    pr::Result<pr::Instance> observe(const pr::Context& context, const char* key)
    {
        return pr::observeService<Port>(context, {key}, [self = this->shared_from_this()](Source source) {
            self->update(std::move(source));
        });
    }

private:
    /** @brief 服务可能早于视图到达，解绑时同步清空缓存。 */
    void update(Source source)
    {
        source_ = std::move(source);
        if (view_) (view_.data()->*setter_)(source_);
    }
    QPointer<Workbench> view_;
    Source source_;
    Setter setter_;
};

/** @brief 开始页重建时复用同一组增强观察者。 */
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
    /** @brief 将文件浏览和其他增强一起交给新页面。 */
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
