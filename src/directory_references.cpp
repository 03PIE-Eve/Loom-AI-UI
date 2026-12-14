#include "files.hpp"
#include "composer_menu.hpp"
#include "workspace_directory_reference.hpp"
#include <QDialog>
#include <QPlainTextEdit>
#include <QSet>
#include <algorithm>

namespace loom::chat {
namespace {
bool acceptsReferences(const QString& preset)
{
    return preset != "plan-review" && preset != "user-question" && preset != "team-text" &&
           preset != "material-workflow" && !ports::isWorkspaceSearchSkillPreset(preset);
}
}

void Workbench::bindDirectoryReferences(DirectoryReferences source)
{
    invalidateDirectories();
    directoryReferences_ = std::move(source);
    updateActions();
}

bool Workbench::canCompleteDirectory() const
{
    if (!files_->hasDirectories() || submitting_ || archived_ || approval_) return false;
    if (search_) return canSearch();
    const auto& scope = files_->scope();
    return directoryReferences_ && !readDraft_ && acceptsReferences(preset_) &&
           files_->available() && scope.available && !workspace_.isEmpty() && scope.workspaceId == workspace_ &&
           !scope.root.identity.isEmpty() && !scope.root.path.isEmpty();
}

void Workbench::invalidateDirectories()
{
    if (!mentions_.isEmpty() && pendingScope_) pendingScope_->requestCancel();
    if (!mentions_.isEmpty() && approval_) approval_->reject();
}

void Workbench::installDirectoryTracking()
{
    connect(editor_->document(), &QTextDocument::contentsChange, this, [this](int start, int removed, int added) {
        if (mentions_.isEmpty() || (!removed && !added)) return;
        // Editing a mention retires its binding. Typing identical text does not create a new one.
        const auto stale = std::remove_if(mentions_.begin(), mentions_.end(), [&](const Mention& item) {
            return start + removed > item.start && start < item.start + item.text.size();
        });
        if (stale != mentions_.end()) {
            invalidateDirectories();
            mentions_.erase(stale, mentions_.end());
        }
        for (auto& item : mentions_)
            if (start + removed <= item.start) item.start += added - removed;
    });
    connect(editor_, &QPlainTextEdit::textChanged, this, &Workbench::highlightDirectories);
}

void Workbench::chooseDirectory(int start, const QString& directory, const QString& text)
{
    if (!canCompleteDirectory() || start < 0 || text.isEmpty() ||
        (text != directoryReferenceText(directory) && text != directoryReferenceText(directory, false, true)) ||
        editor_->toPlainText().mid(start, text.size()) != text) return;
    if (search_) {
        // Only the explicitly selected search mode consumes the token as a tool scope.
        auto cursor = editor_->textCursor();
        cursor.setPosition(start);
        cursor.setPosition(start + text.size(), QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        editor_->setTextCursor(cursor);
        if (ports::isWorkspaceSearchSkillPreset(preset_))
            selectDirectory(directory, preset_, searchToolGeneration_);
        else selectDirectory(directory);
        return;
    }
    mentions_.append({start, text, {workspace_, files_->scope().root.identity, directory}});
    highlightDirectories();
}

void Workbench::highlightDirectories()
{
    if (mentions_.isEmpty()) {
        if (!editor_->extraSelections().isEmpty()) editor_->setExtraSelections({});
        return;
    }
    const auto draft = editor_->toPlainText();
    QList<QTextEdit::ExtraSelection> marks;
    for (auto it = mentions_.begin(); it != mentions_.end();) {
        const int start = it->start, end = start + it->text.size();
        if (start < 0 || end > draft.size() || (start && !draft.at(start - 1).isSpace()) ||
            (end != draft.size() && !draft.at(end).isSpace()) || draft.mid(start, it->text.size()) != it->text) {
            invalidateDirectories();
            it = mentions_.erase(it);
            continue;
        }
        QTextEdit::ExtraSelection mark;
        mark.cursor = QTextCursor(editor_->document());
        mark.cursor.setPosition(start);
        mark.cursor.setPosition(end, QTextCursor::KeepAnchor);
        mark.format.setFontUnderline(true);
        mark.format.setBackground(editor_->palette().alternateBase());
        marks.append(mark);
        ++it;
    }
    editor_->setExtraSelections(marks);
}

bool Workbench::validateDirectories()
{
    if (mentions_.isEmpty()) return true;
    if (!search_ && canCompleteDirectory() && std::all_of(mentions_.cbegin(), mentions_.cend(), [this](const Mention& item) {
        return item.reference.workspaceId == workspace_ && item.reference.rootIdentity == files_->scope().root.identity;
    })) return true;
    showError(tr("目录引用已失效或当前模式不支持。草稿已保留，请重新选择目录或移除引用。"));
    return false;
}

QVector<ports::DirectoryReference> Workbench::submittedDirectories() const
{
    QVector<ports::DirectoryReference> result;
    QSet<QString> seen;
    for (const auto& item : mentions_) {
        if (seen.contains(item.reference.relativeDirectory)) continue;
        seen.insert(item.reference.relativeDirectory);
        result.append(item.reference);
    }
    return result;
}
} // namespace loom::chat
