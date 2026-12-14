#include "transcript.hpp"
#include "presentation.hpp"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <QtMath>

namespace loom::chat {
namespace {
// Returning a valid empty image prevents Qt from loading remote or local image URLs as a fallback.
class LocalDocument final : public QTextDocument {
public:
    using QTextDocument::QTextDocument;
protected:
    QVariant loadResource(int type, const QUrl&) override
    {
        if (type != QTextDocument::ImageResource) return {};
        QImage empty(1, 1, QImage::Format_ARGB32_Premultiplied);
        empty.fill(Qt::transparent);
        return empty;
    }
};

class Text final : public QTextBrowser {
public:
    Text(QWidget* parent, const char* id) : QTextBrowser(parent)
    {
        setObjectName(id);
        setDocument(new LocalDocument(this));
        setFrameShape(QFrame::NoFrame);
        setOpenLinks(false);
        setOpenExternalLinks(false);
        setAcceptRichText(false);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        document()->setDocumentMargin(0);
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                this, [this](QSizeF size) { setFixedHeight(qMax(fontMetrics().height(), qCeil(size.height()) + 2)); });
    }
    void answer(const QString& text, bool completed)
    {
        if (completed)
            document()->setMarkdown(text, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub)
                                       | QTextDocument::MarkdownNoHTML);
        else setPlainText(text);
    }
    bool highlight(const QString& query)
    {
        const auto cursor = document()->find(query);
        if (cursor.isNull()) return false;
        setTextCursor(cursor);
        return true;
    }
};

QLabel* caption(QWidget* owner, const QString& text)
{
    auto* title = new QLabel(text, owner);
    title->setObjectName("LoomAiCaption");
    title->setTextFormat(Qt::PlainText);
    return title;
}
} // namespace

class Transcript::Turn final : public QFrame {
public:
    Turn(Transcript* log, const loom_ai::ports::SessionTurn& turn)
        : QFrame(log->widget()), run(turn.runId)
    {
        setObjectName("LoomAiMessage");
        auto* stack = new QVBoxLayout(this);
        stack->setContentsMargins(14, 9, 14, 12);
        stack->setSpacing(6);
        prompt = new Text(this, "LoomAiPrompt");
        prompt->setPlainText(turn.prompt);
        stack->addWidget(caption(this, tr("你")));
        stack->addWidget(prompt);
        auto* header = new QHBoxLayout;
        header->setSpacing(3);
        header->addWidget(caption(this, tr("助手")));
        header->addStretch();
        branch = iconButton(this, "LoomAiBranch", tr("从此处创建分支"), Glyph::Branch);
        copy = iconButton(this, "LoomAiCopy", tr("复制回答"), Glyph::Copy);
        branch->setFixedSize(24, 24);
        copy->setFixedSize(24, 24);
        header->addWidget(branch);
        header->addWidget(copy);
        stack->addLayout(header);
        reply = new Text(this, "LoomAiReply");
        stack->addWidget(reply);
        status = caption(this, {});
        status->setWordWrap(true);
        stack->addWidget(status);
        connect(branch, &QPushButton::clicked, log, [log, id = log->session_, runId = run] {
            log->branch_(id, runId);
        });
        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(raw); });
        refresh(turn);
    }

    void refresh(const loom_ai::ports::SessionTurn& turn)
    {
        const bool final = !turn.running && !turn.cancelled && turn.error.isEmpty();
        if (turn.answer != raw || final != complete) {
            complete = final;
            raw = turn.answer;
            reply->answer(raw, final);
        }
        reply->setVisible(!raw.isEmpty());
        branch->setVisible(final && !raw.isEmpty());
        copy->setVisible(!raw.isEmpty());
        const auto message = turn.cancelled ? tr("已停止") : turn.running ?
            (raw.isEmpty() ? tr("正在等待回复…") : tr("正在生成…")) : turn.error;
        status->setText(message);
        status->setVisible(!message.isEmpty());
    }

    QString run, raw;
    bool complete = false;
    Text *prompt, *reply;
    QLabel* status;
    QPushButton *branch, *copy;
};

Transcript::Transcript(QWidget* owner, std::function<void(QString, QString)> branch)
    : QScrollArea(owner), branch_(std::move(branch))
{
    setObjectName("LoomAiTranscript");
    setAccessibleName(tr("对话记录"));
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* log = new QWidget;
    log->setObjectName("LoomAiLog");
    layout_ = new QVBoxLayout(log);
    layout_->setContentsMargins(0, 4, 6, 4);
    layout_->setSpacing(12);
    layout_->addStretch();
    setWidget(log);
    viewport()->setAutoFillBackground(false);
    log->setAutoFillBackground(false);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int position) {
        following_ = position + 16 >= verticalScrollBar()->maximum();
    });
    connect(verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] {
        if (following_) restore(-1);
    });
}

void Transcript::restore(int position)
{
    const auto revision = ++scrollRevision_;
    QTimer::singleShot(0, this, [this, revision, position] {
        if (revision != scrollRevision_) return;
        auto* bar = verticalScrollBar();
        bar->setValue(position < 0 ? bar->maximum() : position);
        following_ = bar->value() + 16 >= bar->maximum();
    });
}

void Transcript::display(const QString& id, const QVector<loom_ai::ports::SessionTurn>& turns)
{
    const bool changed = session_ != id;
    if (changed) {
        positions_[session_] = following_ ? -1 : verticalScrollBar()->value();
        session_ = id;
        selection_ = -1;
    }
    int keep = 0;
    while (!changed && keep < turns.size() && keep < rows_.size() && rows_[keep]->run == turns[keep].runId) {
        rows_[keep]->refresh(turns[keep]);
        ++keep;
    }
    while (rows_.size() > keep) delete rows_.takeLast();
    for (int i = keep; i < turns.size(); ++i) {
        auto* row = new Turn(this, turns[i]);
        rows_.append(row);
        layout_->insertWidget(i, row);
    }
    if (changed) restore(positions_.value(id, -1));
    else if (following_) restore(-1);
}

void Transcript::findNext(const QString& query)
{
    if (query.isEmpty()) return;
    if (query_ != query) { query_ = query; selection_ = -1; }
    const int count = rows_.size() * 2;
    for (int i = 0; i < count; ++i) {
        selection_ = (selection_ + 1) % count;
        auto* row = rows_[selection_ / 2];
        auto* text = selection_ % 2 == 0 ? row->prompt : row->reply;
        if (text->highlight(query)) {
            ++scrollRevision_;
            ensureWidgetVisible(text, 0, 8);
            text->setFocus(Qt::ShortcutFocusReason);
            return;
        }
    }
}
} // namespace loom::chat
