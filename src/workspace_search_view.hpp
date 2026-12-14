#pragma once

#include <loom_ai/workspace_query_tool.hpp>
#include <loom_ai/workspace_search_artifact.hpp>
#include <loom_ai/workspace_browser.hpp>
#include <functional>
#include <optional>

class QDialog;
class QWidget;

namespace loom::chat {

using WorkspaceSearchHit = loom_ai::ports::WorkspaceBrowserTarget;

struct WorkspaceSearchRecord {
    QString workspaceId, directory, query, include;
    QByteArray scopeSha256;
    std::optional<loom_ai::ports::WorkspaceQueryKind> kind;
    QVector<WorkspaceSearchHit> hits;
    bool truncated = false;
    int skippedFiles = 0;
    bool fullResult = false;
};

std::optional<WorkspaceSearchRecord> decodeWorkspaceSearchRecord(const QString& metadata);
void applyWorkspaceSearchArtifact(WorkspaceSearchRecord&, const loom_ai::ports::WorkspaceSearchArtifact&);
QDialog* showWorkspaceSearchRecord(QWidget* parent, WorkspaceSearchRecord record,
                               std::function<void(const WorkspaceSearchRecord&, const WorkspaceSearchHit&)> open);

}
