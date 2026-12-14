#pragma once

#include <loom_ai/user_question.hpp>
#include <QFrame>
#include <QHash>
#include <optional>

class QComboBox;
class QLabel;
class QPushButton;
class QVBoxLayout;

namespace loom::chat {

struct UserQuestionView {
    loom_ai::ports::UserQuestionBatch batch;
    QByteArray digest;
    std::optional<loom_ai::ports::UserQuestionSubmission> submission;
    bool canAnswer = false;
    bool canCancel = false;
    QString status;
};

class UserQuestionCard final : public QFrame {
public:
    explicit UserQuestionCard(QWidget* parent);

    void setQuestions(std::optional<UserQuestionView> current, QVector<UserQuestionView> earlier);
    const UserQuestionView* currentQuestion() const { return current_ ? &*current_ : nullptr; }
    bool ownsComposer() const;
    void clearDrafts();

    std::function<void(const QString&, const loom_ai::ports::UserQuestionSubmission&)> submitted;
    std::function<void(const QString&, const QByteArray&)> cancelled;

private:
    struct Draft {
        QVector<loom_ai::ports::UserQuestionAnswer> answers;
        int page = 0;
    };

    const UserQuestionView* selectedView() const;
    void showPage();
    void movePage(int delta);
    void submitAnswers();

    std::optional<UserQuestionView> current_;
    QVector<UserQuestionView> earlier_;
    QHash<QByteArray, Draft> drafts_;
    QComboBox* batches_ = nullptr;
    QVBoxLayout* body_ = nullptr;
    QWidget* form_ = nullptr;
    QLabel* feedback_ = nullptr;
};

} // namespace loom::ai::ui
