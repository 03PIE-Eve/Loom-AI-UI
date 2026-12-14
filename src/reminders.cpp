#include "workbench.hpp"
#include "presentation.hpp"
#include "reminder_dialog.hpp"
#include "user_question_card.hpp"

#include <QPlainTextEdit>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace loom::chat {
namespace {
using Action = ports::ReminderAction;
using Entry = ports::ReminderCalendarEntry;
using Kind = ports::ReminderProposalKind;
using Command = ports::ReminderCommand;
using Snapshot = ports::ReminderSnapshot;

bool active(const Entry& value)
{
    return !value.entry.cancelled && (value.entry.nextAtUtcMs || value.entry.pendingAtUtcMs);
}

bool sameEntry(const Entry& a, const Entry& b)
{
    const auto& first = a.entry.definition;
    const auto& other = b.entry.definition;
    if (first.scope != other.scope || first.conversationId != other.conversationId || first.id != other.id ||
        first.title != other.title || first.prompt != other.prompt || first.firstAtUtcMs != other.firstAtUtcMs ||
        first.intervalMs != other.intervalMs || a.entry.cancelled != b.entry.cancelled ||
        a.entry.nextAtUtcMs != b.entry.nextAtUtcMs || a.entry.pendingAtUtcMs != b.entry.pendingAtUtcMs ||
        a.entry.lastAcknowledgedAtUtcMs != b.entry.lastAcknowledgedAtUtcMs || bool(a.calendar) != bool(b.calendar))
        return false;
    return !a.calendar || (a.calendar->kind == b.calendar->kind && a.calendar->timeZone == b.calendar->timeZone &&
        a.calendar->hour == b.calendar->hour && a.calendar->minute == b.calendar->minute &&
        a.calendar->weekdays == b.calendar->weekdays && a.calendar->expression == b.calendar->expression);
}

bool sameMessage(const ports::ReminderMessage& a, const ports::ReminderMessage& b)
{
    return a.id == b.id && a.dueAtUtcMs == b.dueAtUtcMs && a.prompt == b.prompt && a.title == b.title;
}

bool sameSchedules(const Snapshot& a, const Snapshot& b)
{
    return a.historyId == b.historyId && a.sessionId == b.sessionId && a.available == b.available &&
           a.proposalAvailable == b.proposalAvailable &&
           std::equal(a.rows.cbegin(), a.rows.cend(), b.rows.cbegin(), b.rows.cend(), sameEntry);
}

QString timingLabel(const ports::ReminderTiming& timing)
{
    if (timing.calendar) {
        const auto calendar = calendarLabel(*timing.calendar);
        return calendar.summary + " · " + calendar.zone;
    }
    const auto first = QDateTime::fromMSecsSinceEpoch(timing.firstAtUtcMs, Qt::UTC).toString(Qt::ISODateWithMs);
    return first + (timing.intervalMs ? QObject::tr(" · 每 %1 分钟").arg(timing.intervalMs / 60000) : QObject::tr(" · 仅一次"));
}

QString reviewText(const Command& command)
{
    QStringList lines;
    if (command.expected) {
        const auto& before = command.expected->entry.definition;
        lines << QObject::tr("当前提醒") << before.title << before.prompt
              << timingLabel({before.firstAtUtcMs, before.intervalMs, command.expected->calendar});
    }
    if (command.action != Action::Cancel) {
        if (!lines.isEmpty()) lines << QString{};
        lines << QObject::tr("确认后生效") << command.edit.title << command.edit.prompt
              << (command.edit.timing ? timingLabel(*command.edit.timing) : QObject::tr("时间保持不变"));
    }
    return lines.join('\n');
}

std::optional<Snapshot> snapshot(const Reminders& service)
{
    if (!service) return {};
    Snapshot state;
    const auto read = service->withService([&](ports::ReminderSessionPort& port) { state = port.reminders(); });
    return read.hasValue() ? std::optional<Snapshot>(std::move(state)) : std::nullopt;
}
} // namespace

// The controller and its timer only live while the dialog is open. The
// session schedules deliveries. A reminder can only be copied to the draft.
class ReminderController final : public QObject {
public:
    ReminderController(Workbench* owner, ReminderDialog* dialog, Snapshot initial)
        : QObject(dialog), owner_(owner), dialog_(dialog), state_(std::move(initial)), route_(owner->route_)
    {
        connect(dialog, &QDialog::finished, this, [this] { closed_ = true; suggestion_.requestCancel(); });
        connect(dialog, &ReminderDialog::createRequested, this,
                [this](QString id, QString title, QString prompt, qint64 at, qint64 interval) {
            create(id, title, prompt, {at, interval, {}});
        });
        connect(dialog, &ReminderDialog::calendarRequested, this,
                [this](QString id, QString title, QString prompt, ports::ReminderCalendarRule rule) {
            create(id, title, prompt, {0, 0, rule});
        });
        connect(dialog, &ReminderDialog::editRequested, this, [this](Entry expected, ports::ReminderEdit edit) {
            change({Action::Edit, state_.historyId, state_.sessionId, expected.entry.definition.id, edit, expected});
        });
        connect(dialog, &ReminderDialog::cancelRequested, this, [this](const QString& id) {
            for (const auto& row : std::as_const(state_.rows)) {
                if (row.entry.definition.id != id || !active(row)) continue;
                const Command cmd{Action::Cancel, state_.historyId, state_.sessionId, id, {}, row};
                auto* review = confirmation(dialog_, tr("取消此提醒？"), reviewText(cmd), tr("确认取消提醒"));
                review->setObjectName("LoomAiReminderCancelConfirm");
                connect(review, &QDialog::accepted, this, [this, cmd] { change(cmd); });
                review->open();
                return;
            }
        });
        connect(dialog, &ReminderDialog::draftRequested, this, [this](const QString& id, qint64 at) {
            if (!current() || owner_->submitting_ || owner_->questions_->ownsComposer()) return;
            const auto live = snapshot(owner_->reminders_);
            for (const auto& row : std::as_const(state_.inbox)) {
                if (row.id != id || row.dueAtUtcMs != at || !live || live->historyId != state_.historyId ||
                    live->sessionId != state_.sessionId || !std::any_of(live->inbox.cbegin(), live->inbox.cend(),
                    [&](const auto& item) { return sameMessage(item, row); })) continue;
                auto* editor = owner_->editor_;
                editor->moveCursor(QTextCursor::End);
                editor->insertPlainText((editor->toPlainText().isEmpty() ? QString{} : QString("\n")) + row.prompt);
                dialog_->accept();
                editor->setFocus();
                return;
            }
            dialog_->status(tr("提醒已变化，请重新选择。"));
        });
        connect(dialog, &ReminderDialog::proposalRequested, this, &ReminderController::suggest);
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, &ReminderController::refresh);
        timer->start(1000);
        display();
    }

    ~ReminderController() override { suggestion_.requestCancel(); }

private:
    bool current() const
    {
        return !closed_ && dialog_->isVisible() && owner_->reminderDialog_ == dialog_ && owner_->reminders_ &&
               state_.sessionId == owner_->selected_ && !owner_->archived_;
    }

    bool routeCurrent() const
    {
        ports::ModelRoute live;
        const auto result = owner_->models_.withService([&](ports::ModelSettingsPort& service) { live = service.current(); });
        return result.hasValue() && route_.revision == live.revision && route_.model == live.model && route_.endpoint == live.endpoint;
    }

    void refresh()
    {
        if (!current()) return;
        auto next = snapshot(owner_->reminders_);
        if (!next || next->sessionId != state_.sessionId || next->historyId != state_.historyId) {
            dialog_->reject();
            return;
        }
        if (sameSchedules(*next, state_) && next->error == state_.error &&
            std::equal(next->inbox.cbegin(), next->inbox.cend(), state_.inbox.cbegin(), state_.inbox.cend(), sameMessage))
            return;
        state_ = std::move(*next);
        display();
    }

    void display()
    {
        QVector<ports::ReminderEntry> entries;
        QHash<QString, CalendarLabel> rules;
        QHash<QString, Entry> editable;
        QStringList references;
        for (const auto& row : std::as_const(state_.rows)) {
            const auto& definition = row.entry.definition;
            entries.append(row.entry);
            if (row.calendar) rules.insert(definition.id, calendarLabel(*row.calendar));
            if (!active(row)) continue;
            editable.insert(definition.id, row);
            references.append(QString("R%1 · %2").arg(references.size() + 1).arg(definition.title));
        }
        dialog_->display(state_.available, state_.available, entries, rules, state_.inbox, editable);
        dialog_->setProposalDestination(route_.model, route_.endpoint, references.join('\n'));
        dialog_->setProposalAvailable(state_.proposalAvailable);
        if (!state_.error.isEmpty()) dialog_->status(state_.error);
    }

    void create(const QString& id, const QString& title, const QString& prompt, const ports::ReminderTiming& timing)
    {
        change({Action::Create, state_.historyId, state_.sessionId, id, {title, prompt, timing}, {}});
    }

    void change(const Command& command, bool suggested = false)
    {
        if (!current() || changing_ || !state_.available) return;
        const auto live = snapshot(owner_->reminders_);
        if (!live || !live->available || live->sessionId != command.sessionId || live->historyId != command.historyId ||
            (command.expected && !std::any_of(live->rows.cbegin(), live->rows.cend(), [&](const auto& item) {
                return active(item) && sameEntry(item, *command.expected);
            }))) {
            dialog_->editFailed(tr("日程已变化，请检查后重试。"));
            refresh();
            return;
        }
        changing_ = true;
        dialog_->setEnabled(false);
        owner_->reminders_->invoke([command](ports::ReminderSessionPort& port) { return port.changeReminder(command); })
            .thenOn(owner_->scheduler_, [view = QPointer<ReminderController>(this), action = command.action, suggested]
                     (const pr::Result<void>& result) {
                if (!view || !view->current()) return;
                view->changing_ = false;
                auto* dialog = view->dialog_;
                dialog->setEnabled(true);
                if (!result.hasValue()) dialog->editFailed(QString::fromStdString(result.error().message));
                else if (suggested) dialog->status(tr("已应用确认的提醒变更。"));
                else if (action == Action::Create) dialog->created();
                else if (action == Action::Edit) dialog->edited();
                else dialog->status(tr("提醒已取消"));
                view->refresh();
            });
    }

    bool suggestionCurrent(const Snapshot& approved) const
    {
        if (!current() || !approved.available || !approved.proposalAvailable || !routeCurrent()) return false;
        const auto live = snapshot(owner_->reminders_);
        return live && sameSchedules(approved, *live);
    }

    void suggest(const QString& input, const QDateTime& exact)
    {
        if (changing_ || suggesting_ || !current()) return;
        if (!suggestionCurrent(state_)) { dialog_->status(tr("模型或提醒已变化，请重新打开提醒。")); return; }
        suggesting_ = true;
        dialog_->setProposalPending(true);
        dialog_->status(tr("正在生成建议…"));
        suggestion_ = pr::CancellationSource();
        auto out = std::make_shared<ports::ReminderSuggestion>();
        const auto token = suggestion_.token();
        const auto at = exact.isValid() ? std::optional<qint64>(exact.toMSecsSinceEpoch()) : std::nullopt;
        owner_->reminders_->invoke([approved = state_, input, at, route = route_, token, out](ports::ReminderSessionPort& port) {
            return port.suggestReminder(approved, input, at, route, token, out);
        }).thenOn(owner_->scheduler_, [view = QPointer<ReminderController>(this), approved = state_, token, out]
                                          (const pr::Result<void>& result) {
            if (!view || token.isCancellationRequested() || !view->current()) return;
            view->suggesting_ = false;
            view->dialog_->setProposalPending(false);
            // Session suppresses further proposals while a suggestion is in flight.
            // The poll may have seen that state; refresh before opening the review.
            view->refresh();
            if (!view->current()) return;
            if (!result.hasValue()) view->dialog_->status(QString::fromStdString(result.error().message));
            else if (!view->suggestionCurrent(approved)) view->dialog_->status(tr("模型或日程已变化，建议已失效。"));
            else view->review(approved, *out);
        });
    }

    void review(const Snapshot& approved, const ports::ReminderSuggestion& suggestion)
    {
        const auto& proposal = suggestion.proposal;
        if (proposal.kind == Kind::List || proposal.kind == Kind::Clarify) {
            dialog_->status(proposal.message.isEmpty() ? tr("请查看会话日程。") : proposal.message);
            return;
        }
        const bool creating = proposal.kind == Kind::Create;
        if (creating == bool(suggestion.expected) || (creating && !proposal.edit.timing)) {
            dialog_->status(tr("建议缺少有效的提醒信息。"));
            return;
        }
        const auto action = creating ? Action::Create : proposal.kind == Kind::Update ? Action::Edit : Action::Cancel;
        const auto id = creating ? QUuid::createUuid().toString(QUuid::WithoutBraces) : suggestion.expected->entry.definition.id;
        Command command{action, approved.historyId, approved.sessionId, id, proposal.edit, suggestion.expected};
        if (action == Action::Edit) {
            const auto& original = suggestion.expected->entry.definition;
            if (command.edit.title.isEmpty()) command.edit.title = original.title;
            if (command.edit.prompt.isEmpty()) command.edit.prompt = original.prompt;
        }
        const auto title = creating ? tr("创建提醒") : action == Action::Edit ? tr("修改提醒") : tr("取消提醒");
        dialog_->status({});
        dialog_->reviewProposal(title, reviewText(command), [this, command, approved](bool accepted) {
            if (!accepted || !current()) return;
            if (!suggestionCurrent(approved)) { dialog_->status(tr("模型或日程已变化，建议已失效。")); return; }
            change(command, true);
        });
    }

    Workbench* owner_;
    ReminderDialog* dialog_;
    Snapshot state_;
    ports::ModelRoute route_;
    pr::CancellationSource suggestion_;
    bool changing_ = false, suggesting_ = false, closed_ = false;
};

void Workbench::bindReminders(Reminders source)
{
    if (reminderDialog_) reminderDialog_->reject();
    reminders_ = std::move(source);
}

bool Workbench::canOpenReminders() const
{
    return reminders_ && !selected_.isEmpty() && !archived_ && !submitting_ && !approval_;
}

void Workbench::openReminders()
{
    if (!canOpenReminders()) return;
    if (reminderDialog_) { reminderDialog_->raise(); return; }
    auto initial = snapshot(reminders_);
    if (!initial || initial->sessionId != selected_ || initial->historyId.isEmpty()) {
        showError(tr("当前会话无法打开提醒。"));
        return;
    }
    refreshModel();
    auto* dialog = new ReminderDialog(this);
    reminderDialog_ = dialog;
    new ReminderController(this, dialog, std::move(*initial));
    dialog->open();
}
} // namespace loom::chat
