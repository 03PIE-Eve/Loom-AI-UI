#pragma once
#include <loom_ai/session.hpp>
#include <QScrollArea>
#include <QHash>
#include <QPointer>

class QVBoxLayout;

namespace loom::chat {
class Transcript final : public QScrollArea {
public:
    using Decision = std::function<void(QString, QString, bool)>;
    Transcript(QWidget* owner, std::function<void(QString, QString)> branch, Decision decide,
               std::function<void(QString)> showResults, Decision step);
    void display(const QString& id, const QVector<loom_ai::ports::SessionTurn>& turns);
    void findNext(const QString& query);
    void navigate(const QString& query);
    void retryDecision(const QString& runId, const QString& actionId);
private:
    class Turn;
    void restore(int position);
    QString session_;
    QHash<QString, int> positions_;
    bool following_ = true;
    QVector<Turn*> rows_;
    QVBoxLayout* layout_;
    std::function<void(QString, QString)> branch_;
    Decision decision_;
    std::function<void(QString)> showResults_;
    Decision step_;
    int selection_ = -1;
    quint64 scrollRevision_ = 0;
    QString query_;
    QPointer<QDialog> directory_;
};
} // namespace loom::chat
