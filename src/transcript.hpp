#pragma once
#include <loom_ai/material_preview_session.hpp>
#include <QScrollArea>
#include <QHash>
#include <QPointer>
#include <QSet>

class QVBoxLayout;

namespace loom::chat {
inline bool sameMaterial(const loom_ai::ports::MaterialReference& a, const loom_ai::ports::MaterialReference& b)
{
    return a.historyId == b.historyId && a.sessionId == b.sessionId && a.runId == b.runId &&
           a.materialId == b.materialId && a.name == b.name && a.sha256 == b.sha256 && a.cited == b.cited;
}

// Goal rounds and regular Agent turns both receive live actions from Session.
inline bool hasLiveApproval(const loom_ai::ports::SessionTurn& turn)
{
    return turn.running && !turn.cancelled && turn.error.isEmpty() && !turn.runId.isEmpty() &&
           !turn.pendingActionId.isEmpty() && !turn.pendingActionSummary.trimmed().isEmpty();
}

class GlassMap;

class Transcript final : public QScrollArea {
public:
    using Decision = std::function<void(QString, QString, bool)>;
    using ToolDecision = std::function<void(QString, QString, bool, bool)>;
    Transcript(QWidget* owner, GlassMap& glass, std::function<void(QString, QString)> branch, ToolDecision decide,
               std::function<void(QString)> showResults, Decision step, std::function<void(QString, QString)> openResource);
    void display(const QString& id, const QVector<loom_ai::ports::SessionTurn>& turns, bool archived);
    void findNext(const QString& query);
    bool revealMessage(const QString& session, const QString& run, bool answer, const QString& query,
                       bool simplifyWhitespace = true);
    void navigate(const QString& query);
    QDialog* previewReport(const QString& session, const QString& run, QWidget* owner);
    void closeReports();
    void retryDecision(const QString& runId, const QString& actionId);
    void updateResources(const QHash<QString, QString>& types);
    void updateWorkspaceReviews(const QHash<QString, QString>& info);
    using Material = loom_ai::ports::MaterialReference;
    void updateMaterials(const QVector<Material>& items, std::function<void(Material)> preview);
    void updateRetries(const QSet<QString>& runs);
    void updateReadArtifacts(const QHash<QString, QString>& pending, const QStringList& artifacts);
    QVBoxLayout* planArea(const QString& run) const;
private:
    class Turn;
    GlassMap& glass_;
    void restore(int position);
    QString session_;
    QHash<QString, int> positions_;
    bool following_ = true;
    QVector<Turn*> rows_;
    QVBoxLayout* layout_;
    std::function<void(QString, QString)> branch_;
    ToolDecision decision_;
    std::function<void(QString)> showResults_;
    Decision step_;
    std::function<void(QString, QString)> resource_;
    int selection_ = -1;
    quint64 scrollRevision_ = 0;
    QString query_;
    QPointer<QDialog> directory_;
};
} // namespace loom::chat
