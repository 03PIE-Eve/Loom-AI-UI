#include "workbench.hpp"
#include <loom_ai/platform_tools.hpp>
#include "files.hpp"
#include "presentation.hpp"
#include "materials.hpp"
#include "local_markdown_browser.hpp"
#include "report.hpp"
#include "transcript.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
using ports::SessionReport;
using ports::SessionTurn;

QString resultType(const SessionTurn& turn)
{
    if (turn.runId.isEmpty() || turn.running || turn.cancelled || turn.question ||
        !turn.error.isEmpty() || turn.answer.trimmed().isEmpty()) return {};
    if (turn.presetId == "workflow-template") return QObject::tr("工作流报告");
    if (!turn.agent) return {};
    if (turn.presetId == ports::platformPreset) return QObject::tr("平台能力结果");
    if (turn.presetId == "plan") return QObject::tr("计划");
    if (turn.presetId == "plan-review" && std::any_of(turn.events.cbegin(), turn.events.cend(),
        [](const auto& e) { return e.kind == "plan_step" && !e.id.isEmpty(); })) return QObject::tr("计划");
    if (turn.presetId == "material-workflow") return QObject::tr("资料摘要");
    if (turn.presetId == "team-text") return QObject::tr("团队报告");
    return {};
}

QString stateLabel(QString state)
{
    if (state.startsWith("board-")) {
        state.remove(0, 6);
        if (state == "unavailable") return QObject::tr("暂时无法获取进度");
        if (state == "completed") return QObject::tr("已完成，等待团队结算");
    }
    if (state == "completed") return QObject::tr("已完成");
    if (state == "cancelled") return QObject::tr("已取消");
    if (state == "failed") return QObject::tr("失败");
    if (state == "interrupted") return QObject::tr("已中断");
    if (state == "running") return QObject::tr("运行中");
    if (state == "pending") return QObject::tr("等待中");
    return QObject::tr("暂无状态");
}

QString roleLabel(const QString& role)
{
    if (role == "reviewer") return QObject::tr("审核");
    if (role == "summarizer") return QObject::tr("总结");
    return QObject::tr("委派审核");
}

struct Delivery {
    QString run, type, prompt, text;
    int number;
    bool operator==(const Delivery& other) const
    {
        return run == other.run && type == other.type && prompt == other.prompt &&
               text == other.text && number == other.number;
    }
};

QVector<Delivery> deliveries(const QVector<SessionTurn>& turns)
{
    QVector<Delivery> rows;
    for (int i = 0; i < turns.size(); ++i) {
        const auto& turn = turns.at(i);
        const auto type = resultType(turn);
        if (!type.isEmpty()) rows.append({turn.runId, type, turn.prompt, turn.answer, i + 1});
    }
    return rows;
}

class Deliveries final : public QDialog {
public:
    Deliveries(Workbench* owner, Transcript* transcript, const QString& session)
        : QDialog(owner)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("LoomAiDeliverablesDialog");
        setWindowTitle(tr("会话交付物"));
        setWindowFlags(Qt::Widget);
        setAttribute(Qt::WA_StyledBackground);
        setProperty("workspaceSidePanel", true);
        auto* stack = new QVBoxLayout(this);
        stack->setContentsMargins(13, 13, 13, 13);
        stack->setSpacing(9);
        auto* heading = new QHBoxLayout;
        auto* title = new QLabel(tr("交付物"), this);
        title->setObjectName("LoomAiDeliverablesTitle");
        heading->addWidget(title, 1);
        auto* close = iconButton(this, "LoomAiDeliverablesClose", tr("关闭交付物"), Glyph::Close);
        heading->addWidget(close);
        stack->addLayout(heading);
        connect(close, &QPushButton::clicked, this, &QDialog::reject);
        auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        escape->setContext(Qt::WidgetWithChildrenShortcut);
        connect(escape, &QShortcut::activated, this, &QDialog::reject);
        query_ = new QLineEdit(this);
        query_->setObjectName("LoomAiDeliverableQuery");
        query_->setPlaceholderText(tr("搜索交付物类型、提问或报告内容"));
        query_->setClearButtonEnabled(true);
        stack->addWidget(query_);
        list_ = new QListWidget(this);
        list_->setObjectName("LoomAiDeliverableList");
        list_->setAccessibleName(tr("当前会话交付物"));
        list_->setSpacing(3);
        list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list_->setTextElideMode(Qt::ElideRight);
        stack->addWidget(list_, 1);
        empty_ = new QLabel(tr("没有匹配的交付物"), this);
        empty_->setWordWrap(true);
        empty_->setAlignment(Qt::AlignTop);
        stack->addWidget(empty_, 1);
        auto* buttons = new QDialogButtonBox(this);
        preview_ = buttons->addButton(tr("预览或导出…"), QDialogButtonBox::ActionRole);
        preview_->setObjectName("LoomAiPreviewDeliverable");
        reveal_ = buttons->addButton(tr("定位原轮次"), QDialogButtonBox::ActionRole);
        reveal_->setObjectName("LoomAiRevealDeliverable");
        stack->addWidget(buttons);
        connect(query_, &QLineEdit::textChanged, this, [this] { populate(); });
        connect(list_, &QListWidget::currentItemChanged, this, [this] { dismiss(); });
        const auto preview = [this, transcript, session] {
            if (!isVisible() || !list_->currentItem() || report_) return;
            report_ = transcript->previewReport(session, selected(), this);
        };
        connect(list_, &QListWidget::itemActivated, this, preview);
        connect(preview_, &QPushButton::clicked, this, preview);
        connect(reveal_, &QPushButton::clicked, this, [this, transcript, session] {
            if (!isVisible() || !list_->currentItem()) return;
            const auto run = selected();
            accept();
            transcript->revealMessage(session, run, true, {});
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(this, &QDialog::finished, this, [this] { dismiss(); });
        populate();
    }

    void refresh(QVector<Delivery> rows)
    {
        if (rows_ == rows) return;
        rows_ = std::move(rows);
        populate();
    }

private:
    QString selected() const
    {
        return list_->currentItem() ? list_->currentItem()->data(Qt::UserRole).toString() : QString{};
    }
    void dismiss()
    {
        if (report_) report_->reject();
        report_.clear();
    }
    void populate()
    {
        const auto previous = selected();
        const QSignalBlocker guard(list_);
        list_->clear();
        const auto term = query_->text().trimmed();
        for (const auto& row : rows_) {
            if (!term.isEmpty() && !row.type.contains(term, Qt::CaseInsensitive) &&
                !row.prompt.contains(term, Qt::CaseInsensitive) && !row.text.contains(term, Qt::CaseInsensitive)) continue;
            const auto title = tr("第 %1 轮 · %2").arg(row.number).arg(row.type);
            auto* item = new QListWidgetItem(title + '\n' + row.text.left(200).simplified(), list_);
            item->setData(Qt::UserRole, row.run);
            item->setData(Qt::UserRole + 1, row.type);
            item->setToolTip(row.prompt.left(300).toHtmlEscaped());
            if (row.run == previous) list_->setCurrentItem(item);
        }
        if (!list_->currentItem() && list_->count()) list_->setCurrentRow(0);
        if (previous != selected()) dismiss();
        list_->setVisible(list_->count() > 0);
        empty_->setText(rows_.isEmpty() ? tr("这段会话还没有交付物。") : tr("没有匹配的交付物。"));
        empty_->setVisible(!list_->count());
        preview_->setEnabled(list_->currentItem() != nullptr);
        reveal_->setEnabled(list_->currentItem() != nullptr);
    }
    QPointer<QDialog> report_;
    QLineEdit* query_;
    QListWidget* list_;
    QLabel* empty_;
    QPushButton *preview_, *reveal_;
    QVector<Delivery> rows_;
};

bool sameChild(const SessionReport& a, const SessionReport& b)
{
    return a.runId == b.runId && a.childId == b.childId && a.role == b.role;
}

bool sameReport(const SessionReport& a, const SessionReport& b)
{
    return sameChild(a, b) && a.prompt == b.prompt && a.report == b.report &&
           a.model == b.model && a.status == b.status && a.error == b.error;
}

// Embedded in the Start page. The parent transcript, editor and sidebar stay mounted.
class ChildPage final : public QDialog {
public:
    ChildPage(Workbench* owner, QVector<SessionReport> rows, int first, const QString& title)
        : QDialog(owner)
    {
        setWindowFlags(Qt::Widget);
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("LoomAiChildReports");
        setAccessibleName(tr("只读子会话"));
        auto* stack = new QVBoxLayout(this);
        stack->setContentsMargins(2, 3, 2, 7);
        back_ = new QPushButton(this);
        back_->setObjectName("LoomAiChildParent");
        back_->setProperty("inlineAction", true);
        back_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        back_->setFixedHeight(30);
        stack->addWidget(back_);
        roles_ = new QComboBox(this);
        roles_->setObjectName("LoomAiChildRoles");
        roles_->setAccessibleName(tr("切换同一父会话的子任务"));
        roles_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        stack->addWidget(roles_);
        source_ = new QLabel(this);
        source_->setObjectName("LoomAiChildStatus");
        source_->setTextFormat(Qt::PlainText);
        source_->setWordWrap(true);
        source_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        stack->addWidget(source_);
        prompt_ = new QPlainTextEdit(this);
        prompt_->setObjectName("LoomAiChildPrompt");
        prompt_->setAccessibleName(tr("原任务"));
        prompt_->setReadOnly(true);
        prompt_->setMaximumHeight(78);
        stack->addWidget(prompt_);
        body_ = new LocalMarkdownBrowser(this);
        body_->setObjectName("LoomAiChildReportText");
        body_->setAccessibleName(tr("只读子任务结果"));
        stack->addWidget(body_, 1);
        save_ = new QPushButton(tr("预览或导出报告…"), this);
        save_->setObjectName("LoomAiChildExport");
        save_->setProperty("inlineAction", true);
        save_->setFixedHeight(30);
        stack->addWidget(save_);
        connect(roles_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { display(); });
        connect(save_, &QPushButton::clicked, this, [this] {
            if (!isVisible() || preview_ || !save_->isEnabled()) return;
            preview_ = new Report(this, selected().report, {});
            preview_->open();
        });
        connect(back_, &QPushButton::clicked, this, &QDialog::accept);
        auto* close = new QShortcut(QKeySequence(Qt::Key_Escape), this);
        close->setContext(Qt::WidgetWithChildrenShortcut);
        connect(close, &QShortcut::activated, this, &QDialog::accept);
        connect(this, &QDialog::finished, this, [this] { dismiss(); });
        refresh(std::move(rows), title, first);
    }

    QString run() const { return selected().runId; }
    void refresh(QVector<SessionReport> rows, const QString& title, int first = -1)
    {
        title_ = title.isEmpty() ? tr("父会话") : title;
        updateParent();
        bool redraw = first >= 0;
        if (first < 0) {
            if (std::equal(rows_.cbegin(), rows_.cend(), rows.cbegin(), rows.cend(), sameReport)) return;
            const auto old = selected();
            const auto pos = std::find_if(rows.cbegin(), rows.cend(), [&](const auto& row) { return sameChild(row, old); });
            if (pos == rows.cend()) { reject(); return; }
            first = int(pos - rows.cbegin());
            redraw = !sameReport(old, *pos);
        }
        rows_ = std::move(rows);
        const QSignalBlocker guard(roles_);
        roles_->clear();
        const bool multiple = std::any_of(rows_.cbegin(), rows_.cend(), [&](const auto& row) {
            return row.runId != rows_.first().runId;
        });
        for (const auto& row : rows_) {
            auto title = roleLabel(row.role) + " · " + stateLabel(row.status);
            if (multiple) title += " · " + row.prompt.left(48).simplified();
            roles_->addItem(title, row.runId);
            roles_->setItemData(roles_->count() - 1, row.childId, Qt::UserRole + 1);
            roles_->setItemData(roles_->count() - 1, row.role, Qt::UserRole + 2);
        }
        roles_->setCurrentIndex(first);
        if (redraw) display();
    }
protected:
    void keyPressEvent(QKeyEvent* event) override
    {
        // Embedded dialogs may receive Escape directly after a popup closes.
        if (event->key() == Qt::Key_Escape) { accept(); return; }
        QDialog::keyPressEvent(event);
    }
    void resizeEvent(QResizeEvent* event) override
    {
        QDialog::resizeEvent(event);
        updateParent();
    }
private:
    void updateParent()
    {
        const auto title = tr("返回 · %1").arg(title_);
        back_->setText("← " + back_->fontMetrics().elidedText(title, Qt::ElideRight, qMax(40, width() - 52)).replace("&", "&&"));
        back_->setAccessibleName(title);
        back_->setToolTip(title.toHtmlEscaped());
    }
    const SessionReport& selected() const { return rows_.at(roles_->currentIndex()); }
    void dismiss()
    {
        if (preview_) preview_->reject();
        preview_.clear();
    }
    void display()
    {
        dismiss();
        const auto& row = selected();
        setProperty("runId", row.runId);
        setProperty("childId", row.childId);
        const auto status = stateLabel(row.status);
        source_->setText(tr("%1 · %2 · 模型 %3").arg(roleLabel(row.role), status, row.model.isEmpty() ? tr("未记录") : row.model));
        prompt_->setPlainText(row.prompt);
        const bool ready = row.status == "completed" && !row.report.trimmed().isEmpty();
        if (ready) body_->showMarkdown(row.report);
        else body_->setPlainText(!row.status.startsWith("board-") && !row.error.isEmpty() ? row.error : status);
        save_->setEnabled(ready);
    }
    QString title_;
    QVector<SessionReport> rows_;
    QPushButton *back_, *save_;
    QComboBox* roles_;
    QLabel* source_;
    QPlainTextEdit* prompt_;
    LocalMarkdownBrowser* body_;
    QPointer<Report> preview_;
};

QString parentTitle(const ports::SessionDetailsSnapshot& details)
{
    for (const auto& item : details.catalog) if (item.id == details.sessionId) return item.title;
    return {};
}
}

void Workbench::buildResults()
{
    const auto button = [this](const char* name, const QString& text) {
        auto* action = new QPushButton(text, this);
        action->setObjectName(name);
        action->setProperty("inlineAction", true);
        action->setFixedSize(action->fontMetrics().horizontalAdvance(text) + 20, 28);
        action->setCursor(Qt::PointingHandCursor);
        action->hide();
        return action;
    };
    deliverables_ = iconButton(this, "LoomAiDeliverables", tr("交付物"), Glyph::Report);
    deliverables_->setFixedSize(32, 32);
    deliverables_->setCheckable(true);
    childSessions_ = button("LoomAiChildSessions", tr("子会话"));
    results_ = button("LoomAiConversationResults", tr("结果"));
    connect(deliverables_, &QPushButton::clicked, this, &Workbench::openDeliverables);
    connect(childSessions_, &QPushButton::clicked, this, [this] { openChildren(); });
    connect(results_, &QPushButton::clicked, this, [this] {
        auto* menu = new QMenu(this);
        menu->setObjectName("LoomAiConversationResultsMenu");
        menu->setAttribute(Qt::WA_DeleteOnClose);
        addResultActions(menu);
        menu->popup(results_->mapToGlobal(QPoint(0, results_->height())));
    });
}

int Workbench::layoutResults(int left, int right)
{
    if (!results_) return right;
    deliverables_->move(width() - (width() <= 580 ? 7 : 11) - 32, 7);
    deliverables_->setVisible(!childPage_);
    results_->hide();
    childSessions_->hide();
    if (!childPage_ && offersChildren_) {
        auto* button = width() < 400 || right - left < childSessions_->width() + 4 ? results_ : childSessions_;
        if (right - left >= button->width() + 4) {
            right -= button->width() + 4;
            button->move(right, 9);
            button->show();
        }
    }
    return right;
}

void Workbench::addResultActions(QMenu* menu)
{
    if (offersDeliverables_)
        menu->addAction(tr("会话交付物…"), this, &Workbench::openDeliverables)->setObjectName("LoomAiOpenDeliverables");
    if (offersChildren_)
        menu->addAction(tr("只读子会话…"), this, [this] { openChildren(); })->setObjectName("LoomAiOpenChildSessions");
}

QVector<SessionReport> Workbench::currentChildren() const
{
    if (!details_ || selected_.isEmpty() || detailState_.sessionId != selected_) return {};
    for (const auto& item : detailState_.catalog) {
        if (item.id == selected_ && (item.archived != archived_ || item.workspaceId != workspace_)) return {};
    }
    QHash<QString, QVector<SessionReport>> groups;
    for (const auto& row : detailState_.reports) {
        if (row.runId.isEmpty() || row.childId.isEmpty() ||
            (row.role != "reviewer" && row.role != "summarizer" && row.role != "delegated-review")) continue;
        groups[row.runId].append(row);
    }
    QVector<SessionReport> result;
    for (const auto& turn : turns_) {
        const auto group = groups.constFind(turn.runId);
        if (group != groups.cend()) result += group.value();
    }
    return result;
}

void Workbench::updateResults()
{
    const auto children = currentChildren();
    offersChildren_ = !children.isEmpty();
    const int count = selected_.isEmpty() ? 0 : int(std::count_if(turns_.cbegin(), turns_.cend(),
        [](const auto& turn) { return !resultType(turn).isEmpty(); }));
    offersDeliverables_ = count > 0;
    deliverables_->setProperty("count", count);
    deliverables_->setAccessibleName(count ? tr("交付物（%1 项）").arg(count) : tr("交付物"));
    deliverables_->setToolTip(deliverables_->accessibleName());
    deliverables_->update();
    if (childPage_)
        static_cast<ChildPage*>(childPage_.data())->refresh(children, parentTitle(detailState_));
    if (deliverablesDialog_)
        static_cast<Deliveries*>(deliverablesDialog_.data())->refresh(deliveries(turns_));
    updateGoalButton();
}

void Workbench::closeResults()
{
    if (childPage_) childPage_->reject();
    if (deliverablesDialog_) deliverablesDialog_->reject();
    transcript_->closeReports();
}

void Workbench::openDeliverables()
{
    if (deliverablesDialog_) { deliverablesDialog_->reject(); return; }
    if (childPage_ || !isVisible()) return;
    files_->hidePanel();
    if (width() < 920) setSidebar(false, false);
    deliverables_->setChecked(true);
    auto* dialog = new Deliveries(this, transcript_, selected_);
    deliverablesDialog_ = dialog;
    dialog->refresh(deliveries(turns_));
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (deliverablesDialog_ != dialog) return;
        deliverablesDialog_.clear();
        deliverables_->setChecked(false);
        layoutContent();
        deliverables_->setFocus(Qt::ShortcutFocusReason);
    });
    glass_->watch(dialog, GlassMap::Surface::Floating);
    layoutContent();
    dialog->show();
    dialog->raise();
    dialog->findChild<QLineEdit*>("LoomAiDeliverableQuery")->setFocus(Qt::ShortcutFocusReason);
    revealPanel(dialog);
}

void Workbench::revealParent(const QString& run)
{
    if (!transcript_->revealMessage(selected_, run, true, {}))
        transcript_->revealMessage(selected_, run, false, {});
}

void Workbench::openChildren(const QString& run)
{
    if (!isVisible() || childPage_ || detailDialog_ || deliverablesDialog_ || !offersChildren_) return;
    const auto rows = currentChildren();
    const auto index = std::find_if(rows.cbegin(), rows.cend(), [&](const auto& row) {
        return run.isEmpty() || row.runId == run;
    });
    if (index == rows.cend()) return;
    files_->hidePanel();
    transcript_->closeReports();
    auto* page = new ChildPage(this, rows, int(index - rows.cbegin()), parentTitle(detailState_));
    childPage_ = page;
    connect(page, &QDialog::finished, this, [this, page, session = selected_](int result) {
        if (childPage_ != page) return;
        childPage_.clear();
        setFocusProxy(editor_);
        layoutContent();
        if (result == QDialog::Accepted && session == selected_) revealParent(page->run());
    });
    layoutContent();
    page->raise();
    auto* roles = page->findChild<QComboBox*>("LoomAiChildRoles");
    setFocusProxy(roles);
    roles->setFocus(Qt::ShortcutFocusReason);
}
} // namespace loom::chat
