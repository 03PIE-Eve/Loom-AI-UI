/** @file workbench.hpp
 * @brief 声明工作台的会话视图及桌面挂载期间的状态。
 */
#pragma once

#include <loom_ai/compaction.hpp>
#include <loom_ai/auto_compaction.hpp>
#include <loom_ai/directory_reference_session.hpp>
#include <loom_ai/material_preview_session.hpp>
#include <loom_ai/model_catalog.hpp>
#include <loom_ai/goal_session.hpp>
#include <loom_ai/history_search_session.hpp>
#include <loom_ai/plan_review_session.hpp>
#include <loom_ai/read_artifact_session.hpp>
#include <loom_ai/reminder_session.hpp>
#include <loom_ai/retry_session.hpp>
#include <loom_ai/schedule_session.hpp>
#include <loom_ai/title_session.hpp>
#include <loom_ai/workflow_session.hpp>
#include <loom_ai/question_history_session.hpp>
#include <loom_ai/workspace_search_skill_session.hpp>
#include <loom_ai/workspace_review_session.hpp>
#include "history_excerpt.hpp"
#include <QHash>
#include <QPointer>
#include <QWidget>
#include <optional>

class QFrame;
class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QVariantAnimation;
class QDialog;
class QMenu;
class QVBoxLayout;
namespace loom_ai::ports { struct WorkspaceBrowserScope; }

namespace loom::chat {
namespace pr = plugin_runtime;
namespace ports = loom_ai::ports;
using Models = pr::ServiceRef<ports::ModelSettingsPort>;
using ModelCatalog = std::optional<pr::ServiceRef<ports::ModelCatalogPort>>;
using Sessions = pr::ServiceRef<ports::SessionPort>;
using Summaries = pr::ServiceRef<ports::SessionSummaryPort>;
using Details = std::optional<pr::ServiceRef<ports::SessionDetailsPort>>;
using Workflows = std::optional<pr::ServiceRef<ports::WorkflowSessionPort>>;
using QuestionHistory = std::optional<pr::ServiceRef<ports::QuestionHistorySessionPort>>;
using Goals = std::optional<pr::ServiceRef<ports::GoalSessionPort>>;
using HistorySearch = std::optional<pr::ServiceRef<ports::HistorySearchSessionPort>>;
using Titles = std::optional<pr::ServiceRef<ports::TitleSessionPort>>;
using AutoCompaction = std::optional<pr::ServiceRef<ports::AutoCompactionSessionPort>>;
using Reminders = std::optional<pr::ServiceRef<ports::ReminderSessionPort>>;
using Schedules = std::optional<pr::ServiceRef<ports::ScheduleSessionPort>>;
using ReadArtifacts = std::optional<pr::ServiceRef<ports::ReadArtifactSessionPort>>;
using PlanReviews = std::optional<pr::ServiceRef<ports::PlanReviewSessionPort>>;
using Retries = std::optional<pr::ServiceRef<ports::RetrySessionPort>>;
using SearchSkills = std::optional<pr::ServiceRef<ports::WorkspaceSearchSkillSessionPort>>;
using DirectoryReferences = std::optional<pr::ServiceRef<ports::DirectoryReferenceSessionPort>>;
using MaterialPreviews = std::optional<pr::ServiceRef<ports::MaterialPreviewSessionPort>>;
using WorkspaceReviews = std::optional<pr::ServiceRef<ports::WorkspaceReviewSessionPort>>;
using Scheduler = std::shared_ptr<pr::IScheduler>;

class Sidebar;
class GlassMap;
class UsageMeter;
class ComposerControls;
class ModelSettings;
class Transcript;
class SummaryDialog;
class Files;
class ComposerMenu;
class UserQuestionCard;
class PlanReviewCard;

class Workbench;

/** @brief 每次绑定 Session 创建一份，桌面重建只交接输入和待受理的草稿键。 */
struct ComposerDrafts {
    using Key = QPair<QString, QString>;
    struct Mention { int start; QString text; ports::DirectoryReference reference; };
    struct Draft { QString text; QVector<Mention> mentions; };
    QHash<Key, Draft> saved;
    std::optional<Key> submitting;
    std::optional<QString> historyId;
    QPointer<Workbench> mounted;
};

/** @brief 把会话端口快照呈现在桌面托管的抽屉中。 */
class Workbench final : public QWidget {
public:
    Workbench(Sessions sessions, Models models, Summaries summaries, Scheduler scheduler,
              std::shared_ptr<ComposerDrafts> drafts);
    ~Workbench() override;
    bool connected() const { return subscription_ && summarySubscription_; }
    Files* files() const { return files_.get(); }
    void bindDetails(Details source);
    void bindModelCatalog(ModelCatalog source);
    void bindWorkflows(Workflows source);
    void bindQuestionHistory(QuestionHistory source);
    void bindGoals(Goals source);
    void bindHistorySearch(HistorySearch source);
    void bindTitles(Titles source);
    void bindAutoCompaction(AutoCompaction source);
    void bindReminders(Reminders source);
    void bindSchedules(Schedules source);
    void bindReadArtifacts(ReadArtifacts source);
    void bindPlanReviews(PlanReviews source);
    void bindRetries(Retries source);
    void bindSearchSkills(SearchSkills source);
    void bindDirectoryReferences(DirectoryReferences source);
    void bindMaterialPreviews(MaterialPreviews source);
    void bindWorkspaceReviews(WorkspaceReviews source);

protected:
    bool eventFilter(QObject*, QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;

private:
    friend class Files;
    friend class ComposerControls;
    friend class ReminderController;
    void buildComposer();
    void showActions(QPushButton* add);
    static bool textSkill(const QString& preset);
    bool updateSkillScope(const QString& presetLabel);
    void installCompletions(QVBoxLayout* stack);
    void runCommand(const QString& action);
    bool runExactCommand(const QString& input);
    /** @brief 仅在视图可见时监听承载页颜色与顶层窗口偏好。 */
    void watchAppearance(bool visible);
    /** @brief 从承载页读取主题，窗口只提供透明度偏好。 */
    void applyTheme();
    void layoutContent();
    void setSidebar(bool open, bool animate = true);
    void openSettings();
    bool openSummary();
    void refreshModel(bool saved = false);
    bool routeCurrent(const ports::ModelRoute&) const;
    void command(ports::SessionCommand command);
    void render(const ports::SessionSnapshot& snapshot);
    void showError(const QString& reason);
    void send();
    ComposerDrafts::Key draftKey() const { return {workspace_, selected_}; }
    void saveDraft(const ComposerDrafts::Key& key);
    void clearHistoryDrafts();
    void submit(ports::SubmitIntent intent, QString generation = {});
    struct RetryPreview {
        ports::RetryOffer offer;
        QString prompt;
        bool matches(const RetryPreview& other) const;
    };
    QHash<QString, RetryPreview> currentRetries() const;
    void updateRetries();
    void retryTurn(const QString& run);
    void resetRetry();
    void attachFile(const ports::WorkspaceBrowserScope&, const QString&, const QByteArray&);
    void invalidateFile();
    void chooseImage();
    static std::optional<ports::SessionImage> validateImage(const QString& name, QByteArray bytes);
    void chooseDocument();
    static std::optional<ports::SessionDocument> readDocument(const QString& path, QString& error);
    void chooseExcerpt(const QString& run);
    bool validExcerpt() const;
    bool acceptsAttachment() const;
    void choosePreset(const QString& id);
    QString presetLabel() const;
    void updateQuestions();
    void answerQuestion(const QString& run, const QByteArray& digest, std::optional<ports::UserQuestionSubmission> answer);
    void checkStep(QString run, QString step, bool checked);
    ports::PlanReviewSnapshot currentPlanReview() const;
    const ports::PlanReviewSnapshot* displayedPlanReview() const;
    void updatePlanReview();
    void reviewPlan(const QByteArray& digest, ports::PlanReviewState state, ports::PlanReviewChoice choice);
    void clearAttachment();
    void updateAttachment();
    void approveScope(ports::SubmitIntent intent);
    bool preparingDirectSummary() const;
    void cancelDirectSummary();
    void stop();
    void decide(QString run, QString action, bool allow, bool retain);
    void updateReadArtifacts();
    void openReadArtifact(const QString& run);
    void invalidateReadArtifact();
    bool readDraftValid() const;
    bool mayRetain(const QString& run, const QString& action) const;
    bool canSearch() const;
    bool canCompleteDirectory() const;
    void installDirectoryTracking();
    void chooseDirectory(int start, const QString& directory, const QString& text);
    void highlightDirectories();
    void invalidateDirectories();
    QVector<ports::DirectoryReference> submittedDirectories() const;
    bool validateDirectories();
    void updateMaterials();
    void previewMaterial(ports::MaterialReference);
    void closeMaterialPreview();
    bool currentMaterial(const ports::MaterialReference&) const;
    void buildFileReview(QVBoxLayout* stack);
    void refreshFileReview();
    void revokeFileReview();
    bool validateFileReview();
    std::optional<ports::WorkspaceReviewGrant> fileReviewGrant() const;
    QVector<ports::WorkspaceReviewInfo> reviewRecords() const;
    void updateFileReviewCards();
    void openFileReview(const QString& run);
    void closeFileReview();
    QString searchToolGeneration() const;
    bool currentSearchSkill(const ports::SubmitIntent& intent, const QString& generation) const;
    static QString displayPreset(const ports::AgentPreset& preset);
    void prepareSearch();
    void selectDirectory(QString directory, QString skill = {}, QString generation = {});
    void openSearch(const QString& run);
    void displaySearch(const ports::WorkspaceSearchArtifact* artifact);
    void invalidateSearch();
    bool searchCurrent() const;
    void setAgent(bool enabled);
    void navigate();
    void openSubmissionApproval(QDialog* dialog);
    QString startPageActivity() const;
    void updateStartPageActivity();
    void updateActions();
    void addDetailActions(QMenu*);
    void updateResources();
    void openStatistics();
    void openHistoryImage(const QString& run);
    void buildResults();
    void updateResults();
    void closeResults();
    int layoutResults(int left, int right);
    void addResultActions(QMenu*);
    void openDeliverables();
    void openChildren(const QString& run = {});
    QVector<ports::SessionReport> currentChildren() const;
    void revealParent(const QString& run);
    void openResource(const QString& run, const QString& type);
    void launchWorkflow();
    void openWorkflow(const QString& run);
    void updateWorkflow();
    void controlWorkflow(const ports::WorkflowRunIdentity&, bool resume);
    bool canLaunchWorkflow() const;
    void addSessionSettings(QMenu*);
    void setAutoTitle(bool enabled);
    void addAutoCompaction(QMenu*);
    void invalidateAutoCompaction();
    ports::AutoCompactionState autoCompactionState(const ports::ModelRoute&) const;
    bool matchesAutoCompaction(const ports::AutoCompactionState&, const ports::ModelRoute&) const;
    void setAutoCompaction(ports::AutoCompactionState current, ports::ModelRoute route, bool enabled);
    bool canOpenGoal() const;
    void updateGoalButton();
    void openGoal();
    void sendGoal(ports::GoalCommand command);
    bool canOpenReminders() const;
    void openReminders();
    bool canOpenSchedules(bool forTemplate = false) const;
    void openSchedules(ports::WorkflowTemplateDefinition definition = {}, QVector<ports::WorkflowTextField> fields = {});

    Sessions sessions_;
    Models models_;
    ModelCatalog modelCatalog_;
    Summaries summaries_;
    Scheduler scheduler_;
    std::unique_ptr<ports::SessionSubscription> subscription_;
    std::unique_ptr<ports::SessionSubscription> summarySubscription_;
    std::unique_ptr<ports::SessionSubscription> detailsSubscription_, workflowsSubscription_;
    Details details_;
    Workflows workflows_;
    ports::SessionDetailsSnapshot detailState_;
    ports::WorkflowSessionSnapshot workflowState_;
    QPointer<QDialog> detailDialog_, workflowDialog_, workflowEditor_;
    QString historyImageRun_, historyImageName_, imageSourceRun_;
    QPointer<QDialog> childPage_, deliverablesDialog_;
    QPushButton *deliverables_ = nullptr, *childSessions_ = nullptr, *results_ = nullptr;
    bool offersDeliverables_ = false, offersChildren_ = false;
    QString workflowRun_;
    quint64 detailGeneration_ = 0, workflowGeneration_ = 0;
    bool workflowPending_ = false;
    Titles titles_;
    QPointer<QDialog> titleApproval_;
    quint64 titleGeneration_ = 0;
    bool titlePending_ = false;
    AutoCompaction autoCompaction_;
    QPointer<QDialog> compactionConsent_;
    quint64 compactionGeneration_ = 0, compactionSaving_ = 0;
    Goals goals_;
    std::unique_ptr<ports::SessionSubscription> goalSubscription_;
    ports::GoalSessionSnapshot goalState_;
    QPointer<QDialog> goalEditor_;
    QPushButton* goalButton_ = nullptr;
    quint64 goalGeneration_ = 0;
    bool goalPending_ = false;
    Reminders reminders_;
    QPointer<QDialog> reminderDialog_;
    Schedules schedules_;
    QPointer<QDialog> scheduleDialog_;
    struct ReadDraft {
        ports::ReadArtifactExcerpt selection;
        ports::ModelRoute route;
        QString name, text;
    };
    ReadArtifacts readArtifacts_;
    ports::ReadArtifactSnapshot readState_;
    QPointer<QDialog> readView_;
    QString readPreviewRun_;
    bool readPreviewArchived_ = false;
    std::optional<ReadDraft> readDraft_;
    PlanReviews reviews_;
    QPointer<PlanReviewCard> reviewCard_;
    bool reviewAvailable_ = false, reviewStopping_ = false;
    quint64 reviewGeneration_ = 0;
    QByteArray reviewPending_;
    Retries retries_;
    std::optional<RetryPreview> retryApproval_;
    quint64 retryGeneration_ = 0;
    bool retryPending_ = false;
    ports::SummarySnapshot summaryState_;
    struct DirectAdmission {
        QString session;
        std::optional<pr::Task<void>> task;
        bool stopping = false;
    };
    std::shared_ptr<DirectAdmission> directAdmission_;
    QVector<ports::SessionTurn> turns_;
    QPointer<SummaryDialog> summary_;
    std::unique_ptr<Files> files_;
    std::optional<ports::SessionFile> file_;
    std::optional<ports::SessionImage> image_;
    std::optional<ports::SessionSearch> search_;
    SearchSkills searchSkills_;
    QString searchToolGeneration_;
    std::optional<ports::SessionDocument> document_;
    std::optional<HistoryExcerpt> excerpt_;
    QVector<ports::AgentPreset> presets_;
    QString preset_;
    bool questionAvailable_ = false;
    QByteArray questionPending_;
    QString searchRun_, searchMetadata_;
    QPointer<QDialog> searchResults_;
    quint64 searchGeneration_ = 0;
    QPointer<QDialog> approval_;
    QByteArray historyApproval_;
    quint64 attachmentRevision_ = 0;
    ports::ModelRoute route_;
    std::optional<quint64> revision_;
    QString selected_, workspace_, activeRun_;
    using Mention = ComposerDrafts::Mention;
    std::shared_ptr<ComposerDrafts> drafts_;
    std::optional<ComposerDrafts::Key>& submitting_;
    QVector<Mention> mentions_;
    DirectoryReferences directoryReferences_;
    std::optional<pr::CancellationSource> pendingScope_;
    WorkspaceReviews workspaceReviews_;
    QCheckBox* reviewThisTurn_ = nullptr;
    QLabel* reviewNotice_ = nullptr;
    std::optional<ports::WorkspaceReviewGrant> reviewChoice_;
    std::optional<ports::WorkspaceReviewInfo> reviewedRun_;
    QPointer<QDialog> reviewDialog_;
    MaterialPreviews materialPreviews_;
    std::optional<ports::MaterialReference> materialSource_;
    QPointer<QDialog> materialDialog_;
    bool archived_ = false, stopping_ = false;
    bool agentAvailable_ = false, agent_ = false, searchAvailable_ = false;
    bool open_ = false;
    GlassMap* glass_ = nullptr;
    ComposerControls* controls_ = nullptr;
    UsageMeter* usage_ = nullptr;
    qreal progress_ = 0;
    std::optional<bool> dark_;
    QPointer<QWidget> appearanceHost_;
    QPointer<QWidget> themeSurface_;
    Sidebar* sidebar_ = nullptr;
    QPushButton* toggle_ = nullptr;
    QPushButton *mode_ = nullptr, *directory_ = nullptr, *scopeSearch_ = nullptr;
    QWidget* conversation_ = nullptr;
    QWidget* column_ = nullptr;
    Transcript* transcript_ = nullptr;
    QFrame* composer_ = nullptr;
    QPlainTextEdit* editor_ = nullptr;
    ComposerMenu* completions_ = nullptr;
    UserQuestionCard* questions_ = nullptr;
    std::unique_ptr<ports::SessionSubscription> questionHistorySubscription_;
    ports::QuestionHistorySnapshot questionHistory_;
    quint64 questionHistoryGeneration_ = 0;
    QLabel* error_ = nullptr;
    QLabel* skillScope_ = nullptr;
    QPushButton* skillChoices_ = nullptr;
    QPlainTextEdit* skillVersions_ = nullptr;
    QPushButton* attachment_ = nullptr;
    QPushButton *model_ = nullptr, *send_ = nullptr, *stop_ = nullptr;
    QPointer<ModelSettings> settings_;
    QVariantAnimation* slide_ = nullptr;
};
} // namespace loom::chat
