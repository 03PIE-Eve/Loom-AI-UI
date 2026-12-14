#include "sidebar.hpp"
#include "transcript.hpp"
#include "files.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
class HistorySearchDialog final : public QDialog {
public:
    using Port = ports::HistorySearchSessionPort;
    HistorySearchDialog(Sidebar* owner, pr::ServiceRef<Port> service, Scheduler scheduler,
                        ports::HistoryQuery scope, const QString& label,
                        std::function<bool(bool)> saveMode, Sidebar::RevealHit reveal)
        : QDialog(owner), service_(std::move(service)), scheduler_(std::move(scheduler)),
          scope_(std::move(scope)), reveal_(std::move(reveal))
    {
        setObjectName("LoomAiHistorySearchDialog");
        setWindowTitle(tr("搜索会话内容"));
        setAttribute(Qt::WA_DeleteOnClose);
        setProperty("confirmation", true);
        resize(550, 420);
        auto* layout = new QVBoxLayout(this);
        auto* heading = new QLabel(this);
        heading->setObjectName("LoomAiHistorySearchScope");
        heading->setTextFormat(Qt::PlainText);
        heading->setWordWrap(true);
        heading->setText((scope_.archived ? tr("已归档") : tr("活跃会话")) + " · " + label);
        layout->addWidget(heading);
        query_ = new QLineEdit(this);
        query_->setObjectName("LoomAiHistoryQuery");
        query_->setPlaceholderText(tr("搜索提问和已完成的回答"));
        query_->setAccessibleName(query_->placeholderText());
        query_->setClearButtonEnabled(true);
        layout->addWidget(query_);
        indexed_ = new QCheckBox(tr("使用本地全文索引"), this);
        indexed_->setObjectName("LoomAiIndexedHistorySearch");
        indexed_->setChecked(scope_.indexed);
        indexed_->setToolTip(tr("索引仅保存在内存中。启用后按相关度排序，短词使用字面匹配。"));
        indexed_->setAccessibleDescription(indexed_->toolTip());
        layout->addWidget(indexed_);
        notice_ = new QLabel(this);
        notice_->setTextFormat(Qt::PlainText);
        notice_->setWordWrap(true);
        notice_->hide();
        layout->addWidget(notice_);
        list_ = new QListWidget(this);
        list_->setObjectName("LoomAiHistoryHits");
        list_->setAccessibleName(tr("会话内容搜索结果"));
        list_->setWordWrap(true);
        list_->setSpacing(4);
        list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        layout->addWidget(list_, 1);
        status_ = new QLabel(this);
        status_->setObjectName("LoomAiHistorySearchStatus");
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        layout->addWidget(status_);
        timer_.setSingleShot(true);
        timer_.setInterval(180);
        connect(&timer_, &QTimer::timeout, this, &HistorySearchDialog::request);
        connect(query_, &QLineEdit::textChanged, this, &HistorySearchDialog::queue);
        connect(indexed_, &QCheckBox::toggled, this, [this, saveMode](bool enabled) {
            scope_.indexed = enabled;
            queue();
            notice_->setText(tr("无法保存搜索偏好，本次设置仅在当前窗口内生效。"));
            notice_->setVisible(!saveMode(enabled));
            if (enabled) return;
            service_.invoke([](Port& service) { return service.releaseIndex(); })
                .thenOn(scheduler_, [view = QPointer<HistorySearchDialog>(this)](const pr::Result<void>& result) {
                    if (!view || !view->isVisible() || view->scope_.indexed || result.hasValue()) return;
                    view->notice_->setText(tr("释放本地索引失败。"));
                    view->notice_->show();
                });
        });
        connect(list_, &QListWidget::itemActivated, this, &HistorySearchDialog::select);
        connect(list_, &QListWidget::itemClicked, this, &HistorySearchDialog::select);
        connect(query_, &QLineEdit::returnPressed, this, [this] { select(list_->currentItem()); });
        auto* down = new QShortcut(QKeySequence(Qt::Key_Down), query_);
        down->setContext(Qt::WidgetShortcut);
        connect(down, &QShortcut::activated, this, [this] {
            if (list_->count()) list_->setFocus(Qt::ShortcutFocusReason);
        });
        connect(this, &QDialog::finished, this, [this] {
            timer_.stop();
            stop_.requestCancel();
        });
        query_->setText(scope_.text);
        query_->selectAll();
        query_->setFocus();
    }

    ~HistorySearchDialog() override { stop_.requestCancel(); }

    bool matches(const QString& history, const std::optional<QString>& workspace, bool archived) const
    {
        return scope_.historyId == history && scope_.workspaceId == workspace && scope_.archived == archived;
    }

private:
    void queue()
    {
        stop_.requestCancel();
        timer_.stop();
        list_->clear();
        results_ = {};
        status_->clear();
        scope_.text = query_->text().simplified();
        if (scope_.text.isEmpty()) return;
        if (scope_.text.size() > 128) {
            status_->setText(tr("搜索词过长，请缩短后再试。"));
            return;
        }
        status_->setText(tr("正在搜索…"));
        timer_.start();
    }

    void request()
    {
        stop_ = pr::CancellationSource{};
        const auto token = stop_.token();
        auto output = std::make_shared<ports::HistoryResults>();
        service_.invoke([query = scope_, token, output](Port& service) { return service.search(query, token, output); })
            .thenOn(scheduler_, [view = QPointer<HistorySearchDialog>(this), token, output](const pr::Result<void>& result) {
                if (!view || token.isCancellationRequested()) return;
                if (!result.hasValue()) {
                    view->status_->setText(QString::fromStdString(result.error().message));
                    return;
                }
                view->showResults(*output);
            });
    }

    void showResults(const ports::HistoryResults& results)
    {
        if (results.hits.size() > 100 || (!results.hits.isEmpty() && results.resultId.isEmpty()) ||
            std::any_of(results.hits.cbegin(), results.hits.cend(), [](const auto& hit) {
                return hit.sessionId.isEmpty() || hit.runId.isEmpty();
            })) {
            status_->setText(tr("搜索结果无效，请重新搜索。"));
            return;
        }
        results_ = results;
        for (const auto& hit : results_.hits) {
            const auto text = tr("%1 · %2\n%3").arg(hit.title, hit.answer ? tr("回答") : tr("提问"), hit.snippet);
            auto* item = new QListWidgetItem(text, list_);
            item->setData(Qt::UserRole, hit.sessionId);
            item->setData(Qt::UserRole + 1, hit.runId);
            item->setData(Qt::UserRole + 2, hit.answer);
        }
        if (list_->count()) list_->setCurrentRow(0);
        const auto order = !scope_.indexed ? tr("按最近消息排序") : results_.ranked ? tr("按相关度排序") : tr("字面匹配");
        status_->setText((list_->count() ? tr("%1 条结果").arg(list_->count()) : tr("没有匹配的消息")) + " · " + order);
    }

    void select(QListWidgetItem* item)
    {
        if (!item || !list_->isEnabled() || stop_.token().isCancellationRequested()) return;
        const int index = list_->row(item);
        if (index < 0 || index >= results_.hits.size()) return;
        // The server verifies the original result set and its scope. Keep its
        // cancellation token alive until selection and snapshot publication finish.
        list_->setEnabled(false);
        indexed_->setEnabled(false);
        query_->setEnabled(false);
        status_->setText(tr("正在定位消息…"));
        service_.invoke([id = scope_.historyId, result = results_.resultId, index](Port& service) {
            return service.openHit(id, result, index);
        }).thenOn(scheduler_, [view = QPointer<HistorySearchDialog>(this), token = stop_.token(), index]
                               (const pr::Result<void>& result) {
            if (!view || token.isCancellationRequested()) return;
            if (!result.hasValue()) {
                view->list_->setEnabled(true);
                view->indexed_->setEnabled(true);
                view->query_->setEnabled(true);
                view->list_->clear();
                view->results_ = {};
                view->status_->setText(QString::fromStdString(result.error().message));
                view->query_->selectAll();
                view->query_->setFocus();
                return;
            }
            const auto hit = view->results_.hits[index];
            const auto query = view->scope_.text;
            view->accept();
            if (view) view->reveal_(hit, query);
        });
    }

    pr::ServiceRef<Port> service_;
    Scheduler scheduler_;
    ports::HistoryQuery scope_;
    Sidebar::RevealHit reveal_;
    ports::HistoryResults results_;
    pr::CancellationSource stop_;
    QTimer timer_;
    QLineEdit* query_;
    QCheckBox* indexed_;
    QListWidget* list_;
    QLabel *notice_, *status_;
};

void Sidebar::bindHistorySearch(HistorySearch source, Scheduler scheduler, RevealHit reveal)
{
    if (historyDialog_) historyDialog_->reject();
    historySearch_ = std::move(source);
    scheduler_ = std::move(scheduler);
    reveal_ = std::move(reveal);
    refreshHistorySearch();
}

void Sidebar::refreshHistorySearch()
{
    if (historyDialog_ && !historyDialog_->matches(history_, filter_, archived_)) historyDialog_->reject();
    historyButton_->setVisible(historySearch_ && !history_.isEmpty());
}

void Sidebar::openHistorySearch()
{
    if (!historySearch_ || history_.isEmpty()) return;
    if (historyDialog_) { historyDialog_->raise(); return; }
    auto label = !filter_ ? tr("全部工作区") : tr("未分组");
    if (filter_ && !filter_->isEmpty()) {
        for (const auto& space : workspaces_) if (space.id == *filter_) label = space.name;
    }
    const ports::HistoryQuery scope{history_, query(), filter_, archived_, catalogSettings_.indexedHistorySearch};
    historyDialog_ = new HistorySearchDialog(this, *historySearch_, scheduler_, scope, label, [this](bool indexed) {
        catalogSettings_.indexedHistorySearch = indexed;
        return saveCatalog();
    }, [this](const ports::HistoryHit& hit, const QString& query) {
        // Session cleared the quick filter while opening this hit. Do not issue a second selection.
        debounce_->stop();
        const QSignalBlocker blocker(search_);
        search_->clear();
        populate();
        reveal_(hit, query);
    });
    connect(historyDialog_, &QDialog::finished, this, [this] { historyDialog_.clear(); });
    historyDialog_->open();
}

void Workbench::bindHistorySearch(HistorySearch source)
{
    sidebar_->bindHistorySearch(std::move(source), scheduler_, [this](const ports::HistoryHit& hit, const QString& query) {
        files_->hidePanel();
        if (!transcript_->revealMessage(hit.sessionId, hit.runId, hit.answer, query))
            showError(tr("这条消息已变化，请重新搜索。"));
    });
}
} // namespace loom::chat
