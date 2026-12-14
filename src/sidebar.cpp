#include "sidebar.hpp"
#include "presentation.hpp"

#include <QFileDialog>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
class SessionDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        if (option->rect.isValid() && index.data(Qt::UserRole).isValid()) {
            const int available = qMax(1, option->rect.width() - 42);
            option->text = option->fontMetrics.elidedText(option->text, Qt::ElideRight, available);
        }
    }
};

template<class T, class F>
bool sameRows(const QVector<T>& a, const QVector<T>& b, F equal)
{
    return a.size() == b.size() && std::equal(a.cbegin(), a.cend(), b.cbegin(), equal);
}
} // namespace

Sidebar::Sidebar(QWidget* parent, std::function<void(ports::SessionCommand)> dispatch, std::function<void()> settings)
    : QFrame(parent), dispatch_(std::move(dispatch)), settings_(std::move(settings))
{
    setObjectName("LoomAiSidebar");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 7, 8, 8);
    layout->setSpacing(5);
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    auto* controls = new QHBoxLayout;
    controls->setSpacing(1);
    auto* add = iconButton(this, "LoomAiNewConversation", tr("新建会话 (Ctrl+N)"), Glyph::New);
    auto* find = iconButton(this, "LoomAiSearch", tr("搜索会话 (Ctrl+K)"), Glyph::Search);
    menu_ = iconButton(this, "LoomAiSessionMenu", tr("会话设置"), Glyph::Settings);
    controls->addWidget(add);
    controls->addWidget(find);
    controls->addWidget(menu_);
    controls->addStretch();
    layout->addLayout(controls);
    connect(add, &QPushButton::clicked, this, &Sidebar::createSession);
    connect(find, &QPushButton::clicked, this, [this] {
        if (search_->isHidden()) focusSearch();
        else { search_->clear(); search_->hide(); }
    });
    connect(menu_, &QPushButton::clicked, this, &Sidebar::manage);

    search_ = new QLineEdit(this);
    search_->setObjectName("LoomAiSessionQuery");
    search_->setClearButtonEnabled(true);
    search_->setPlaceholderText(tr("搜索标题或消息"));
    search_->setAccessibleName(search_->placeholderText());
    search_->hide();
    layout->addWidget(search_);
    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(180);
    connect(search_, &QLineEdit::textChanged, this, [this] { debounce_->start(); });
    connect(debounce_, &QTimer::timeout, this, [this] { dispatch_({Action::Search, {}, query()}); });

    list_ = new QListWidget(this);
    list_->setObjectName("LoomAiSessions");
    list_->setAccessibleName(tr("会话列表"));
    list_->setFrameShape(QFrame::NoFrame);
    list_->setMinimumWidth(0);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setResizeMode(QListView::Adjust);
    list_->setItemDelegate(new SessionDelegate(list_));
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setTextElideMode(Qt::ElideRight);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(list_, 1);
    connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const auto id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty() && id != selected_) dispatch_({Action::Select, id, {}});
    });
    connect(list_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        const auto id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty() && id != selected_) dispatch_({Action::Select, id, {}});
    });
    connect(list_, &QListWidget::customContextMenuRequested, this, [this](QPoint pos) {
        const auto* item = list_->itemAt(pos);
        if (!item) return;
        const auto id = item->data(Qt::UserRole).toString();
        for (const auto& row : rows_)
            if (row.id == id) { contextMenu(row, list_->viewport()->mapToGlobal(pos)); return; }
    });
}

void Sidebar::createSession()
{
    archived_ = false;
    search_->clear();
    populate();
    dispatch_({Action::Select, {}, workspace_});
}

void Sidebar::createWorkspace()
{
    nameDialog(Action::CreateWorkspace, tr("新建工作区"), {}, {});
}

void Sidebar::focusSearch()
{
    search_->show();
    search_->setFocus(Qt::ShortcutFocusReason);
    search_->selectAll();
}

QString Sidebar::query() const { return search_->text().trimmed(); }

void Sidebar::render(const ports::SessionSnapshot& state)
{
    workspace_ = state.selectedWorkspaceId;
    if (selected_ == state.selectedId &&
        sameRows(rows_, state.sessions, [](const auto& a, const auto& b) {
            return a.id == b.id && a.title == b.title && a.workspaceId == b.workspaceId
                && a.archived == b.archived && a.pinned == b.pinned;
        }) && sameRows(workspaces_, state.workspaces, [](const auto& a, const auto& b) {
            return a.id == b.id && a.name == b.name;
        })) return;
    rows_ = state.sessions;
    workspaces_ = state.workspaces;
    selected_ = state.selectedId;
    populate();
}

void Sidebar::populate()
{
    const auto previous = list_->verticalScrollBar()->value();
    list_->clear();
    auto heading = [this](const QString& title) {
        auto* item = new QListWidgetItem(title, list_);
        item->setSizeHint(QSize(1, list_->fontMetrics().height() + 10));
        item->setFlags(Qt::NoItemFlags);
        auto font = list_->font();
        font.setPointSizeF(qMax(8.0, font.pointSizeF() - 1.0));
        item->setFont(font);
    };
    auto group = [&](const QString& title, auto matches) {
        bool shown = false;
        for (const auto& row : rows_) {
            if (!matches(row)) continue;
            if (!shown) { heading(title); shown = true; }
            auto* item = new QListWidgetItem(row.title.simplified(), list_);
            // Keep the row menu in the viewport when a long title is elided.
            item->setSizeHint(QSize(1, qMax(28, list_->fontMetrics().height() + 12)));
            item->setData(Qt::UserRole, row.id);
            item->setToolTip(row.title.toHtmlEscaped());
            if (row.id == selected_) list_->setCurrentItem(item);
            auto* more = iconButton(list_, "LoomAiRowMenu", tr("管理会话 %1").arg(row.title), Glyph::More);
            more->setFixedSize(24, 24);
            auto* container = new QWidget;
            auto* line = new QHBoxLayout(container);
            line->setContentsMargins(0, 0, 0, 0);
            line->addStretch();
            line->addWidget(more);
            list_->setItemWidget(item, container);
            connect(more, &QPushButton::clicked, this, [this, row, more] {
                contextMenu(row, more->mapToGlobal(more->rect().bottomLeft()));
            });
        }
    };
    if (archived_) {
        group(tr("已归档"), [](const auto& row) { return row.archived; });
    } else {
        group(tr("置顶"), [](const auto& row) { return !row.archived && row.pinned; });
        for (const auto& space : workspaces_) {
            group(space.name, [&](const auto& row) {
                return !row.archived && !row.pinned && row.workspaceId == space.id;
            });
        }
        group(tr("最近会话"), [](const auto& row) {
            return !row.archived && !row.pinned && row.workspaceId.isEmpty();
        });
    }
    if (!list_->count()) heading(!query().isEmpty() ? tr("没有匹配的会话") :
                               archived_ ? tr("暂无已归档会话") : tr("暂无会话"));
    list_->verticalScrollBar()->setValue(previous);
}

void Sidebar::nameDialog(Action action, const QString& caption, const QString& id, const QString& current)
{
    auto* dialog = new QInputDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(caption);
    dialog->setLabelText(tr("名称"));
    dialog->setTextValue(current);
    connect(dialog, &QInputDialog::textValueSelected, this, [this, action, id](const QString& value) {
        if (!value.trimmed().isEmpty()) dispatch_({action, id, value.trimmed()});
    });
    dialog->open();
}

void Sidebar::contextMenu(const ports::SessionRow& row, QPoint global)
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("重命名"), this, [this, row] {
        nameDialog(Action::Rename, tr("重命名会话"), row.id, row.title);
    });
    if (!row.archived) {
        menu->addAction(row.pinned ? tr("取消置顶") : tr("置顶"), this, [this, row] {
            dispatch_({row.pinned ? Action::Unpin : Action::Pin, row.id, {}});
        });
        auto* move = menu->addMenu(tr("移至工作区"));
        move->addAction(tr("未分组"), this, [this, row] { dispatch_({Action::Move, row.id, {}}); });
        for (const auto& space : workspaces_)
            move->addAction(space.name, this, [this, row, space] { dispatch_({Action::Move, row.id, space.id}); });
    }
    menu->addAction(row.archived ? tr("恢复会话") : tr("归档"), this, [this, row] {
        dispatch_({row.archived ? Action::Restore : Action::Archive, row.id, {}});
    });
    menu->popup(global);
}

void Sidebar::manage()
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(archived_ ? tr("返回活跃会话") : tr("查看已归档"), this, [this] {
        archived_ = !archived_;
        populate();
    });
    auto* groups = menu->addMenu(tr("工作区"));
    groups->addAction(tr("新建工作区"), this, &Sidebar::createWorkspace);
    groups->addAction(tr("新建未分组会话"), this, [this] { dispatch_({Action::Select, {}, {}}); });
    for (const auto& space : workspaces_) {
        auto* sub = groups->addMenu(space.name);
        sub->addAction(tr("新建会话"), this, [this, space] { dispatch_({Action::Select, {}, space.id}); });
        sub->addAction(tr("重命名"), this, [this, space] {
            nameDialog(Action::RenameWorkspace, tr("重命名工作区"), space.id, space.name);
        });
        sub->addAction(tr("移除分组"), this, [this, space] {
            auto* confirm = confirmation(this, tr("移除工作区"),
                tr("「%1」中的会话将移到「未分组」。继续移除吗？").arg(space.name), tr("移除分组"));
            connect(confirm, &QDialog::accepted, this, [this, space] {
                dispatch_({Action::RemoveWorkspace, space.id, {}});
            });
            confirm->open();
        });
    }
    menu->addSeparator();
    menu->addAction(tr("切换任务历史…"), this, &Sidebar::chooseDirectory);
    menu->addAction(tr("模型设置…"), this, settings_);
    menu->popup(menu_->mapToGlobal(menu_->rect().bottomLeft()));
}

void Sidebar::chooseDirectory()
{
    auto* dialog = new QFileDialog(this, tr("切换任务历史"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::Directory);
    dialog->setOption(QFileDialog::ShowDirsOnly);
    connect(dialog, &QFileDialog::fileSelected, this, [this](const QString& path) {
        dispatch_({Action::OpenHistory, {}, path});
    });
    dialog->open();
}
} // namespace loom::chat
