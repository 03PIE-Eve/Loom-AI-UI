#include "files.hpp"
#include "workspace_search_view.hpp"

#include <loom_ai/workspace_read_tool.hpp>
#include <loom_ai/skill_routing.hpp>
#include <QDialog>
#include <QPlainTextEdit>
#include <algorithm>

namespace loom::chat {
void Workbench::bindSearchSkills(SearchSkills source)
{
    searchSkills_ = std::move(source);
    if (!ports::isWorkspaceSearchSkillPreset(preset_)) return;
    // A new service can advertise the same generation. An old approval never crosses that boundary.
    searchToolGeneration_.clear();
    if (approval_) approval_->reject();
    showError(tr("检索技能服务已变化，请重新选择技能版本。"));
    updateActions();
}

QString Workbench::searchToolGeneration() const
{
    QString value;
    if (!canSearch() || !searchSkills_ || !searchSkills_->withService([&](ports::WorkspaceSearchSkillSessionPort& service) {
        value = service.generation();
    }).hasValue()) return {};
    return value;
}

bool Workbench::currentSearchSkill(const ports::SubmitIntent& intent, const QString& generation) const
{
    const auto& root = files_->scope();
    return !generation.isEmpty() && generation == searchToolGeneration_ && generation == searchToolGeneration() &&
           intent.presetId == preset_ && !presetLabel().isEmpty() && intent.agent && intent.currentOnly &&
           intent.historyApproval.isEmpty() && !intent.file && !intent.document && !intent.image && !readDraft_ &&
           intent.search && search_ && intent.search->workspaceId == root.workspaceId &&
           intent.search->rootIdentity == root.root.identity && intent.search->relativeDirectory == search_->relativeDirectory;
}

QString Workbench::displayPreset(const ports::AgentPreset& preset)
{
    if (!ports::isWorkspaceSearchSkillPreset(preset.id)) return preset.label;
    return tr("%1 · %2").arg(preset.label, ports::skillRouteName(preset.id));
}

bool Workbench::canSearch() const
{
    const auto& scope = files_->scope();
    return !submitting_ && !archived_ && agentAvailable_ && searchAvailable_ && files_->available() &&
           scope.available && scope.workspaceId == workspace_ && !scope.root.path.isEmpty() && !scope.root.identity.isEmpty();
}

void Workbench::prepareSearch()
{
    selectDirectory(files_->directory());
}

void Workbench::selectDirectory(QString directory, QString skill, QString generation)
{
    if (!canSearch() || approval_) return;
    if (!mentions_.isEmpty()) {
        showError(tr("草稿含目录文字引用。要改为检索，请先移除引用，再选择检索范围。"));
        return;
    }
    if (!skill.isEmpty() && (generation.isEmpty() || generation != searchToolGeneration())) {
        showError(tr("检索工具已变化，请重新选择技能版本。"));
        return;
    }
    if (!directory.isEmpty() && !ports::validWorkspaceReadPath(directory)) {
        showError(tr("当前目录不可用于检索，请重新选择。"));
        return;
    }
    // Copy the selected directory before closing a narrow panel clears its selection.
    const auto& scope = files_->scope();
    clearAttachment();
    search_ = ports::SessionSearch{scope.workspaceId, scope.root.identity, directory};
    if (width() < 655) files_->hidePanel();
    setAgent(true);
    preset_ = std::move(skill);
    searchToolGeneration_ = std::move(generation);
    updateAttachment();
    updateActions();
    layoutContent();
    editor_->setFocus();
}

bool Workbench::searchCurrent() const
{
    return std::any_of(turns_.cbegin(), turns_.cend(), [this](const auto& turn) {
        return turn.runId == searchRun_ && !turn.running && turn.searchMetadata == searchMetadata_;
    });
}

void Workbench::invalidateSearch()
{
    ++searchGeneration_;
    searchRun_.clear();
    searchMetadata_.clear();
    if (searchResults_) searchResults_->reject();
}

void Workbench::openSearch(const QString& run)
{
    if (selected_.isEmpty()) return;
    invalidateSearch();
    for (const auto& turn : turns_) {
        if (turn.runId != run || turn.running || turn.searchMetadata.isEmpty()) continue;
        searchRun_ = run;
        searchMetadata_ = turn.searchMetadata;
        if (!turn.hasSearchArtifact) { displaySearch(nullptr); return; }
        auto artifact = std::make_shared<ports::WorkspaceSearchArtifact>();
        sessions_.invoke([session = selected_, run, artifact](ports::SessionPort& service) {
            return service.openSearchArtifact(session, run, artifact);
        }).thenOn(scheduler_, [view = QPointer<Workbench>(this), generation = searchGeneration_, artifact]
                              (const pr::Result<void>& result) {
            if (!view || view->searchGeneration_ != generation || !view->searchCurrent()) return;
            view->displaySearch(result.hasValue() ? artifact.get() : nullptr);
        });
        return;
    }
}

void Workbench::displaySearch(const ports::WorkspaceSearchArtifact* artifact)
{
    auto record = decodeWorkspaceSearchRecord(searchMetadata_);
    if (!record) { showError(tr("无法解析此轮检索结果。")); return; }
    if (artifact) applyWorkspaceSearchArtifact(*record, *artifact);
    // Archived metadata may still be viewed after a workspace moves. Opening
    // a live hit also requires today's root and the exact original scope digest.
    searchResults_ = showWorkspaceSearchRecord(this, std::move(*record),
        [this, generation = searchGeneration_](const WorkspaceSearchRecord& original, const WorkspaceSearchHit& hit) {
            if (generation != searchGeneration_ || !searchCurrent()) return;
            const auto& scope = files_->scope();
            if (!files_->available() || !scope.available || scope.root.identity.isEmpty() ||
                scope.workspaceId != original.workspaceId || workspace_ != original.workspaceId ||
                ports::workspaceSearchScopeDigest({scope.workspaceId, scope.root, original.directory}) != original.scopeSha256) {
                showError(tr("原工作区目录已变化或 Files 不可用，无法打开此匹配项。"));
                return;
            }
            files_->reveal(hit, original.query);
        });
}
} // namespace loom::chat
