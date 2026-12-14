#pragma once
#include <loom_ai/session.hpp>
#include <QScrollArea>
#include <QHash>

class QVBoxLayout;

namespace loom::chat {
class Transcript final : public QScrollArea {
public:
    explicit Transcript(QWidget* owner, std::function<void(QString, QString)> branch);
    void display(const QString& id, const QVector<loom_ai::ports::SessionTurn>& turns);
    void findNext(const QString& query);
private:
    class Turn;
    void restore(int position);
    QString session_;
    QHash<QString, int> positions_;
    bool following_ = true;
    QVector<Turn*> rows_;
    QVBoxLayout* layout_;
    std::function<void(QString, QString)> branch_;
    int selection_ = -1;
    quint64 scrollRevision_ = 0;
    QString query_;
};
} // namespace loom::chat
