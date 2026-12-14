#include "files.hpp"
#include "presentation.hpp"
#include "sidebar.hpp"

#include <QEvent>
#include <QMenu>
#include <QThread>

namespace loom::chat {
Files::Files(Workbench* owner) : owner_(owner)
{
    toggle_ = iconButton(owner_, "LoomAiFiles", tr("工作区文件"), Glyph::Folder);
    toggle_->setCheckable(true);
    toggle_->hide();
    connect(toggle_, &QPushButton::clicked, this, &Files::toggle);
}

Files::~Files() { detach(); }

void Files::mount(ports::WorkspaceBrowserPort& source, pr::CancellationToken lifetime)
{
    detach();
    if (lifetime.isCancellationRequested()) return;
    const auto current = [weak = QPointer<Files>(this), lifetime](quint64 revision) -> Files* {
        if (!weak || weak->thread() != QThread::currentThread() || lifetime.isCancellationRequested() ||
            !weak->available() || !weak->scope_.available || weak->scope_.revision != revision ||
            !weak->panel_->widget().isVisible()) return nullptr;
        return weak.data();
    };
    auto candidate = source.create({
        [current](quint64 revision, QString path) {
            if (auto* view = current(revision))
                view->owner_->command({ports::SessionAction::SetWorkspaceRoot, view->scope_.workspaceId, path});
        },
        {},
        [current](quint64 revision, QString path, QByteArray digest) {
            if (auto* view = current(revision); view && !view->scope_.root.identity.isEmpty() &&
                digest.size() == 64 && !path.isEmpty()) {
                view->owner_->attachFile(view->scope_, path, digest);
            }
        }
    });
    if (!candidate || lifetime.isCancellationRequested()) return;
    auto& widget = candidate->widget();
    if (widget.parent() || widget.thread() != thread() || widget.testAttribute(Qt::WA_DeleteOnClose)) return;
    widget.hide();
    widget.setParent(owner_);
    widget.setAutoFillBackground(true);
    widget.installEventFilter(this);
    lifetime_ = lifetime;
    panel_ = std::move(candidate);
    panel_->setScope(scope_);
    toggle_->show();
    owner_->layoutContent();
}

void Files::detach()
{
    ++scope_.revision;
    if (!panel_) return;
    auto& widget = panel_->widget();
    widget.removeEventFilter(this);
    widget.hide();
    widget.setParent(nullptr);
    panel_.reset();
    toggle_->hide();
    toggle_->setChecked(false);
    owner_->invalidateFile();
    owner_->layoutContent();
}

void Files::render(const ports::SessionSnapshot& state)
{
    spaces_ = state.workspaces;
    ports::WorkspaceBrowserScope next;
    for (const auto& space : spaces_) {
        if (space.id.isEmpty() || space.id != state.selectedWorkspaceId) continue;
        next.workspaceId = space.id;
        next.root = {space.rootPath, space.rootIdentity};
        next.available = true; // An identified workspace can choose a root for the first time.
        break;
    }
    if (sessionId_ == state.selectedId && scope_.workspaceId == next.workspaceId &&
        scope_.root.path == next.root.path && scope_.root.identity == next.root.identity) return;
    sessionId_ = state.selectedId;
    next.revision = scope_.revision + 1;
    scope_ = next;
    owner_->invalidateFile();
    if (!available()) return;
    if (!scope_.available) hidePanel();
    panel_->setScope(scope_);
}

void Files::toggle()
{
    toggle_->setChecked(open());
    if (!available()) return;
    if (open()) { hidePanel(); return; }
    if (!scope_.available) {
        auto* menu = new QMenu(owner_);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->addAction(tr("新建工作区…"), owner_->sidebar_, &Sidebar::createWorkspace);
        for (const auto& space : spaces_) {
            menu->addAction(tr("在「%1」中新建会话").arg(space.name), this, [this, id = space.id] {
                owner_->command({ports::SessionAction::Select, {}, id});
            });
        }
        menu->popup(toggle_->mapToGlobal(toggle_->rect().bottomLeft()));
        return;
    }
    if (owner_->width() < 920) owner_->setSidebar(false, false);
    panel_->widget().show();
    panel_->widget().raise();
}

void Files::hidePanel()
{
    if (open()) panel_->widget().hide();
}

bool Files::eventFilter(QObject* object, QEvent* event)
{
    if (panel_ && object == &panel_->widget()) {
        if (event->type() == QEvent::HideToParent || event->type() == QEvent::ShowToParent) {
            toggle_->setChecked(open());
            owner_->layoutContent();
        }
        if (event->type() == QEvent::Hide && available()) {
            ++scope_.revision;
            panel_->setScope(scope_);
        }
    }
    return QObject::eventFilter(object, event);
}

int Files::arrange(int width, int height)
{
    toggle_->move(width - toggle_->width() - 11, 10);
    if (!open()) return 0;
    const int span = width < 655 ? width - 18 : qBound(310, width * 40 / 100, 405);
    panel_->widget().setGeometry(width - span - 9, 44, span, qMax(1, height - 53));
    return span + 9;
}

void FilesConnection::bind(Files* view)
{
    if (view_) view_->detach();
    view_ = view;
    mount();
}

void FilesConnection::attach(Browser source, pr::CancellationToken lifetime)
{
    detach();
    source_ = std::move(source);
    lifetime_ = lifetime;
    mount();
}

void FilesConnection::detach()
{
    if (view_) view_->detach();
    source_.reset();
}

void FilesConnection::mount()
{
    if (!view_ || !source_ || lifetime_.isCancellationRequested()) return;
    const auto mounted = source_->withService([this](ports::WorkspaceBrowserPort& port) { view_->mount(port, lifetime_); });
    if (!mounted.hasValue() && view_) view_->detach();
}
} // namespace loom::chat
