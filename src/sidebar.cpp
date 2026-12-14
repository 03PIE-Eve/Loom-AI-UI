#include "sidebar.hpp"
#include "presentation.hpp"
#include "session_catalog_projection.hpp"

#include <QFileDialog>
#include <QDropEvent>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QScrollBar>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace loom::chat {
namespace {
constexpr int workspaceHeader = Qt::UserRole + 1;
constexpr int depthRole = Qt::UserRole + 2;
constexpr int groupRole = Qt::UserRole + 3;
constexpr int collapsedRole = Qt::UserRole + 4;

class CatalogList final : public QListWidget {
public:
    using QListWidget::QListWidget;
    std::function<void(const QString&, const QString&, bool)> reorder;
protected:
    void dropEvent(QDropEvent* event) override
    {
        event->ignore();
        if (event->source() != this || dragDropMode() != InternalMove || !reorder) return;
        const auto* from = currentItem();
        const auto* target = itemAt(event->pos());
        if (!from || !target || target == from || !from->data(Qt::UserRole).isValid() ||
            !target->data(Qt::UserRole).isValid() || from->data(groupRole) != target->data(groupRole)) return;
        const auto sourceId = from->data(Qt::UserRole).toString(), targetId = target->data(Qt::UserRole).toString();
        // A rejected Qt move keeps the original items intact until the next catalog projection.
        reorder(sourceId, targetId, event->pos().y() < visualItemRect(target).center().y());
    }
};

class SessionDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
protected:
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);
        if (!index.data(workspaceHeader).isValid()) return;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(option.palette.color(QPalette::Text), 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const auto indent = qMin(5, index.data(depthRole).toInt()) * option.fontMetrics.horizontalAdvance(QChar(0x2002));
        painter->translate(option.rect.left() + 12 + indent, option.rect.center().y());
        if (index.data(collapsedRole).toBool()) painter->rotate(-90);
        painter->drawPolyline(QPolygonF({QPointF(-3, -1), QPointF(0, 2), QPointF(3, -1)}));
        painter->restore();
    }

    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        if (index.data(workspaceHeader).isValid()) option->text.prepend(QString(3, QChar(0x2002)));
        option->text.prepend(QString(qMin(5, index.data(depthRole).toInt()), QChar(0x2002)));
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

Sidebar::Sidebar(QWidget* parent, std::function<void(ports::SessionCommand)> dispatch,
                 std::function<void(QMenu*)> settings, const QString& profile)
    : QFrame(parent), dispatch_(std::move(dispatch)), settings_(std::move(settings)),
      profile_(profile.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) : profile)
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

    historyButton_ = new QPushButton(tr("搜索会话内容"), this);
    historyButton_->setObjectName("LoomAiHistorySearch");
    historyButton_->setProperty("inlineAction", true);
    historyButton_->setCursor(Qt::PointingHandCursor);
    historyButton_->setMinimumHeight(26);
    historyButton_->hide();
    layout->addWidget(historyButton_);
    connect(historyButton_, &QPushButton::clicked, this, &Sidebar::openHistorySearch);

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
    connect(search_, &QLineEdit::textChanged, this, [this] { debounce_->start(); populate(); });
    connect(debounce_, &QTimer::timeout, this, [this] { dispatch_({Action::Search, {}, query()}); });

    auto* catalog = new CatalogList(this);
    list_ = catalog;
    catalog->reorder = [this](QString source, QString target, bool before) {
        QTimer::singleShot(0, this, [this, source, target, before] { sortSessions(source, target, before); });
    };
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
    connect(list_, &QListWidget::itemClicked, this, &Sidebar::activate);
    connect(list_, &QListWidget::itemActivated, this, &Sidebar::activate);
    connect(list_, &QListWidget::customContextMenuRequested, this, [this](QPoint pos) {
        const auto* item = list_->itemAt(pos);
        if (!item) return;
        const auto id = item->data(Qt::UserRole).toString();
        for (const auto& row : rows_)
            if (row.id == id) { contextMenu(row, list_->viewport()->mapToGlobal(pos)); return; }
    });
}

void Sidebar::activate(QListWidgetItem* item)
{
    const auto id = item->data(Qt::UserRole).toString();
    if (!id.isEmpty() && id != selected_) dispatch_({Action::Select, id, {}});
    const auto key = item->data(workspaceHeader).toString();
    if (!key.isEmpty() && query().isEmpty()) {
        auto& collapsed = catalogSettings_.collapsed;
        if (!collapsed.remove(key)) collapsed.insert(key);
        saveCatalog();
        QTimer::singleShot(0, this, &Sidebar::populate);
    }
}

void Sidebar::resetCatalog()
{
    filter_.reset();
    archived_ = false;
    search_->clear();
    populate();
}

bool Sidebar::saveCatalog()
{
    if (history_.isEmpty()) return false;
    if (catalogSettings_.save(profile_, history_)) return true;
    qWarning("Loom AI UI: could not save catalog settings");
    return false;
}

void Sidebar::setCatalog(const QString& historyId, const QVector<ports::SessionRow>& catalog)
{
    const bool changed = history_ != historyId;
    if (!changed && sameRows(catalog_, catalog, [](const auto& a, const auto& b) {
        return a.id == b.id && a.workspaceId == b.workspaceId && a.pinned == b.pinned &&
               a.archived == b.archived && a.sourceConversationId == b.sourceConversationId;
    })) return;
    QSet<QString> pinned;
    if (changed) {
        history_ = historyId;
        catalogSettings_ = CatalogSettings::read(profile_, history_);
    } else {
        for (const auto& row : catalog_) if (row.pinned) pinned.insert(row.id);
    }
    catalog_ = catalog;
    auto& order = catalogSettings_.order;
    bool dirty = order.reconcile(catalog_);
    if (!changed && order.manual()) {
        for (const auto& row : catalog_)
            if (row.pinned && !pinned.contains(row.id)) dirty |= order.promotePinned(row.id);
    }
    if (dirty) saveCatalog();
    populate();
}

void Sidebar::setManual(bool manual)
{
    catalogSettings_.order = SessionCatalogOrder();
    if (manual) catalogSettings_.order.startManual(history_.isEmpty() ? rows_ : catalog_);
    saveCatalog();
    populate();
}

void Sidebar::sortSessions(const QString& source, const QString& target, bool before)
{
    if (!catalogSettings_.order.manual() || !query().isEmpty()) return;
    QVector<ports::SessionRow> visible;
    for (const auto& row : rows_)
        if (row.archived == archived_ && (!filter_ || row.workspaceId == *filter_)) visible.append(row);
    if (!catalogSettings_.order.move(visible, catalogSettings_.layout == Layout::Flat, source, target, before)) return;
    saveCatalog();
    populate();
}

void Sidebar::createSession()
{
    archived_ = false;
    search_->clear();
    populate();
    dispatch_({Action::Select, {}, filter_.value_or(workspace_)});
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
                && a.archived == b.archived && a.pinned == b.pinned && a.sourceConversationId == b.sourceConversationId;
        }) && sameRows(workspaces_, state.workspaces, [](const auto& a, const auto& b) {
            return a.id == b.id && a.name == b.name && a.rootPath == b.rootPath;
        })) return;
    rows_ = state.sessions;
    workspaces_ = state.workspaces;
    selected_ = state.selectedId;
    if (filter_ && !filter_->isEmpty() && std::none_of(workspaces_.cbegin(), workspaces_.cend(),
        [this](const auto& space) { return space.id == *filter_; })) filter_.reset();
    if (history_.isEmpty() && query().isEmpty()) catalogSettings_.order.reconcile(rows_);
    populate();
}

void Sidebar::populate()
{
    refreshHistorySearch();
    const auto previous = list_->verticalScrollBar()->value();
    list_->clear();
    const auto ordered = catalogSettings_.order.visibleOrder(rows_, catalogSettings_.layout == Layout::Flat);
    list_->setDragDropMode(catalogSettings_.order.manual() && query().isEmpty()
                           ? QAbstractItemView::InternalMove : QAbstractItemView::NoDragDrop);
    auto heading = [this](const QString& title, const QString& key = {}, int depth = 0) {
        auto* item = new QListWidgetItem(title, list_);
        item->setSizeHint(QSize(1, list_->fontMetrics().height() + 10));
        item->setFlags(key.isEmpty() ? Qt::NoItemFlags : Qt::ItemIsEnabled);
        if (!key.isEmpty()) {
            item->setData(workspaceHeader, key);
            item->setData(depthRole, depth);
            item->setData(collapsedRole, catalogSettings_.collapsed.contains(key) && query().isEmpty());
        }
        auto font = list_->font();
        font.setPointSizeF(qMax(8.0, font.pointSizeF() - 1.0));
        item->setFont(font);
    };
    auto group = [&](const QString& title, const QString& key, int depth, auto matches) {
        bool shown = false;
        for (const auto& row : ordered) {
            if (!matches(row) || (filter_ && row.workspaceId != *filter_)) continue;
            if (!shown && !title.isEmpty()) { heading(title); shown = true; }
            auto* item = new QListWidgetItem(row.title.simplified(), list_);
            // Keep the row menu in the viewport when a long title is elided.
            item->setSizeHint(QSize(1, qMax(28, list_->fontMetrics().height() + 12)));
            item->setData(Qt::UserRole, row.id);
            item->setData(depthRole, depth);
            item->setData(groupRole, key);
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
        group(tr("已归档"), "archive", 0, [](const auto& row) { return row.archived; });
    } else {
        group(tr("置顶"), "pinned", 0, [](const auto& row) { return !row.archived && row.pinned; });
        if (catalogSettings_.layout != Layout::Flat) {
            QVector<CatalogWorkspace> roots;
            for (const auto& space : workspaces_) roots.append({space.id, space.rootPath});
            const auto parents = catalogSettings_.layout == Layout::Tree && !filter_ ? workspaceCatalogParents(roots) : QHash<QString, QString>();
            QSet<QString> visible;
            for (const auto& row : ordered) {
                if (row.archived || row.pinned || (filter_ && row.workspaceId != *filter_)) continue;
                for (auto id = row.workspaceId; !id.isEmpty() && !visible.contains(id); id = parents.value(id)) visible.insert(id);
            }
            std::function<void(QString, int)> appendChildren = [&](QString parent, int depth) {
                for (const auto& space : workspaces_) {
                    if (!visible.contains(space.id) || parents.value(space.id) != parent) continue;
                    heading(space.name, space.id, depth);
                    if (catalogSettings_.collapsed.contains(space.id) && query().isEmpty()) continue;
                    group({}, "workspace:" + space.id, depth, [&](const auto& row) {
                        return !row.archived && !row.pinned && row.workspaceId == space.id;
                    });
                    appendChildren(space.id, depth + 1);
                }
            };
            appendChildren({}, 0);
        }
        group(tr("最近会话"), "recent", 0, [this](const auto& row) {
            return !row.archived && !row.pinned && (catalogSettings_.layout == Layout::Flat || row.workspaceId.isEmpty());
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
    if (!row.sourceConversationId.isEmpty()) {
        menu->addAction(tr("打开来源会话"), this, [this, id = row.sourceConversationId] {
            dispatch_({Action::Select, id, {}});
        })->setObjectName("LoomAiSourceSession");
    }
    if (catalogSettings_.order.manual() && query().isEmpty()) {
        for (int i = 0; i < list_->count(); ++i) {
            auto* item = list_->item(i);
            if (item->data(Qt::UserRole).toString() != row.id) continue;
            for (int step : {-1, 1}) {
                const auto* other = list_->item(i + step);
                if (!other || item->data(groupRole) != other->data(groupRole)) continue;
                auto* action = menu->addAction(step < 0 ? tr("上移") : tr("下移"), this,
                    [this, source = row.id, target = other->data(Qt::UserRole).toString(), step] {
                        sortSessions(source, target, step < 0);
                    });
                action->setObjectName(step < 0 ? "LoomAiMoveUp" : "LoomAiMoveDown");
            }
            break;
        }
    }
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
    auto* layout = menu->addMenu(tr("列表视图"));
    auto mode = [this, layout](const QString& label, Layout value, const char* name) {
        auto* action = layout->addAction(label, this, [this, value] { catalogSettings_.layout = value; saveCatalog(); populate(); });
        action->setObjectName(name);
        action->setCheckable(true);
        action->setChecked(catalogSettings_.layout == value);
    };
    mode(tr("平铺"), Layout::Flat, "LoomAiFlat");
    mode(tr("按工作区"), Layout::Workspace, "LoomAiGrouped");
    mode(tr("按工作区树"), Layout::Tree, "LoomAiTree");
    layout->addSeparator();
    auto* manual = layout->addAction(tr("手动排序"), this, [this] { setManual(!catalogSettings_.order.manual()); });
    manual->setObjectName("LoomAiManualOrder");
    manual->setCheckable(true);
    manual->setChecked(catalogSettings_.order.manual());
    manual->setEnabled(query().isEmpty());
    auto* scope = menu->addMenu(tr("筛选工作区"));
    auto filter = [this, scope](const QString& label, std::optional<QString> id) {
        auto* action = scope->addAction(label, this, [this, id] { filter_ = id; populate(); });
        action->setCheckable(true);
        action->setChecked(id == filter_);
    };
    filter(tr("全部工作区"), std::nullopt);
    filter(tr("未分组"), QString());
    for (const auto& space : workspaces_) filter(space.name, space.id);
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
    settings_(menu);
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
