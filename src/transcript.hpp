#pragma once
#include <loom_ai/session.hpp>
#include <QScrollArea>
#include <QHash>
#include <QPointer>
#include <QSet>

class QVBoxLayout;

namespace loom::chat {
// Goal rounds and regular Agent turns both receive live actions from Session.
inline bool hasLiveApproval(const loom_ai::ports::SessionTurn& turn)
{
    return turn.running && !turn.cancelled && turn.error.isEmpty() && !turn.runId.isEmpty() &&
           !turn.pendingActionId.isEmpty() && !turn.pendingActionSummary.trimmed().isEmpty();
}

class Transcript final : public QScrollArea {
public:
    using Decision = std::function<void(QString, QString, bool)>;
    using ToolDecision = std::function<void(QString, QString, bool, bool)>;
    Transcript(QWidget* owner, std::function<void(QString, QString)> branch, ToolDecision decide,
               std::function<void(QString)> showResults, Decision step, std::function<void(QString, QString)> openResource);
    void display(const QString& id, const QVector<loom_ai::ports::SessionTurn>& turns, bool archived);
    void findNext(const QString& query);
    bool revealMessage(const QString& session, const QString& run, bool answer, const QString& query,
                       bool simplifyWhitespace = true);
    void navigate(const QString& query);
    void retryDecision(const QString& runId, const QString& actionId);
    void updateResources(const QHash<QString, QString>& types);
    void updateRetries(const QSet<QString>& runs);
    void updateReadArtifacts(const QHash<QString, QString>& pending, const QStringList& artifacts);
    QVBoxLayout* planArea(const QString& run) const;
private:
    class Turn;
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
