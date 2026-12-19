#include "workbench.hpp"
#include "composer_menu.hpp"
#include "files.hpp"
#include "sidebar.hpp"

#include <QMenu>
#include <QPlainTextEdit>
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <loom_ai/skill_routing.hpp>
#include <QSet>
#include <algorithm>

namespace loom::chat {
namespace {
const QSet<QString> builtins{"new", "sessions", "find", "model", "agent", "direct", "search", "files", "image", "attach",
                             "compact", "workflow", "goal", "reminder", "schedule"};

QString commandName(const QString& id)
{
    if (id == "user-question") return "ask";
    if (!ports::isSkillPreset(id)) return id;
    if (ports::isWorkspaceSearchSkillPreset(id)) return ports::skillRouteName(id);
    const auto skill = ports::skillCommandName(id);
    return builtins.contains(skill.toLower()) || skill == "ask" || skill.toLower() == "plan-review" ? QString{} : skill;
}
} // namespace

/** @brief 将可用的检索和资料入口放在首层，次级命令仍由原来的宿主动作处理。 */
void Workbench::showActions(QPushButton* add)
{
    auto* menu = new QMenu(this);
    menu->setObjectName("LoomAiActions");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setMinimumWidth(218);
    menu->setSeparatorsCollapsible(true);
    auto* presets = new QMenu(tr("Agent 预设"), menu);
    presets->setObjectName("LoomAiPresets");
    if (agentAvailable_ && !presets_.isEmpty()) {
        presets->addAction(tr("默认 Agent"), this, [this] { choosePreset({}); });
        for (const auto& item : presets_) {
            if (item.id == "plan-review" && !reviewAvailable_) continue;
            const bool skill = ports::isWorkspaceSearchSkillPreset(item.id);
            if (skill && searchToolGeneration().isEmpty()) continue;
            auto* group = skill ? menu : presets;
            auto* action = group->addAction(displayPreset(item).replace("&", "&&"), this, [this, id = item.id] {
                choosePreset(id);
            });
            if (skill) {
                action->setObjectName("LoomAiWorkspaceSearchSkill");
                action->setToolTip(item.id);
            }
            action->setData(item.id);
            action->setEnabled((item.id == "material-workflow" || textSkill(item.id) || (!file_ && !document_)) &&
                               !image_ && !readDraft_ && (skill || !search_) && !submitting_ && !archived_);
            action->setCheckable(true);
            action->setChecked(preset_ == item.id);
        }
    }
    if (canSearch()) {
        auto* action = menu->addAction(tr("查找工作区内容"), this, &Workbench::prepareSearch);
        action->setObjectName("LoomAiSearchWorkspace");
    }
    if (files_->available()) {
        auto* browse = menu->addAction(tr("浏览工作区文件…"), this, [this] { files_->showPanel(); });
        browse->setObjectName("LoomAiBrowseFiles");
    }
    if (acceptsAttachment()) {
        menu->addAction(tr("添加文档…"), this, &Workbench::chooseDocument)->setObjectName("LoomAiAddDocument");
        for (auto it = turns_.crbegin(); it != turns_.crend(); ++it) {
            if (it->answer.isEmpty() || it->running || it->cancelled || !it->error.isEmpty() || it->question) continue;
            menu->addAction(tr("引用最近回答…"), this, [this, run = it->runId] {
                chooseExcerpt(run);
            })->setObjectName("LoomAiAddExcerpt");
            break;
        }
    }
    if (route_.imageInputEnabled && !agent_) {
        auto* attach = menu->addAction(tr("添加图片…"), this, &Workbench::chooseImage);
        attach->setObjectName("LoomAiAddImage");
        attach->setEnabled(!archived_ && !submitting_);
    }
    const bool empty = menu->isEmpty();
    if (!empty) menu->addSeparator();
    if (!presets->isEmpty()) menu->addMenu(presets);
    auto* more = new QMenu(tr("更多命令…"), menu);
    auto* sessions = empty ? menu : more;
    sessions->addAction(tr("新建会话"), sidebar_, &Sidebar::createSession);
    sessions->addAction(tr("搜索会话"), this, [this] { setSidebar(true, false); sidebar_->focusSearch(); });
    menu->addMenu(more);
    more->setObjectName("LoomAiMoreCommands");
    more->setMinimumWidth(172);
    addDetailActions(more);
    more->addSeparator();
    if (canOpenGoal()) {
        more->addAction(tr("会话目标…"), this, &Workbench::openGoal)->setObjectName("LoomAiOpenGoal");
    }
    if (canOpenReminders()) {
        more->addAction(tr("会话提醒…"), this, &Workbench::openReminders)->setObjectName("LoomAiReminders");
    }
    if (canOpenSchedules()) {
        more->addAction(tr("定时工作流…"), this, [this] { openSchedules(); })->setObjectName("LoomAiSchedules");
    }
    if (canLaunchWorkflow()) {
        more->addAction(tr("运行工作流…"), this, &Workbench::launchWorkflow)->setObjectName("LoomAiStartWorkflow");
    }
    if (summaryState_.available || !summaryState_.activeText.isEmpty()) {
        auto* summary = more->addAction(tr("会话摘要…"), this, [this] { openSummary(); });
        summary->setEnabled(!selected_.isEmpty() && activeRun_.isEmpty() && !archived_ && !submitting_);
    }
    more->addSeparator();
    more->addAction(tr("模型设置…"), this, &Workbench::openSettings);
    menu->popup(add->mapToGlobal(QPoint(0, -menu->sizeHint().height() - 4)));
}

void Workbench::installCompletions(QVBoxLayout* stack)
{
    auto choices = [this](QChar trigger) {
        QVector<ComposerMenu::Choice> options;
        if (submitting_ || archived_) return options;
        if (trigger == '/') {
            options = {{"new", tr("/new　新建会话")}, {"sessions", tr("/sessions　搜索已有会话")},
                       {"model", tr("/model　模型设置…")}};
            if (!turns_.isEmpty()) options.append({"find", tr("/find　目录与查找")});
            if (canLaunchWorkflow()) options.append({"workflow", tr("/workflow　运行工作流…")});
            if (canOpenGoal()) options.append({"goal", tr("/goal　会话目标…")});
            if (canOpenReminders()) options.append({"reminder", tr("/reminder　会话提醒…")});
            if (canOpenSchedules()) options.append({"schedule", tr("/schedule　定时工作流…")});
            if ((summaryState_.available || !summaryState_.activeText.isEmpty()) &&
                !selected_.isEmpty() && activeRun_.isEmpty()) options.append({"compact", tr("/compact　会话摘要…")});
            if (agent_) options.append({"direct", tr("/direct　直接问答")});
            else if (agentAvailable_ && !image_ && !readDraft_) options.append({"agent", tr("/agent　切换到 Agent")});
            if (canSearch()) options.append({"search", tr("/search　查找工作区内容")});
            if (files_->available()) options.append({"files", tr("/files　浏览工作区文件")});
            if (route_.imageInputEnabled && !agent_) options.append({"image", tr("/image　添加本地图片…")});
            if (acceptsAttachment()) options.append({"attach", tr("/attach　添加本地文档…")});
            if (agentAvailable_ && !image_ && !readDraft_) {
                for (const auto& preset : presets_) {
                    if (preset.id == "plan-review" && !reviewAvailable_) continue;
                    const bool skill = ports::isWorkspaceSearchSkillPreset(preset.id);
                    if (skill ? searchToolGeneration().isEmpty() : search_.has_value()) continue;
                    if ((file_ || document_) && preset.id != "material-workflow" && !textSkill(preset.id)) continue;
                    const auto command = commandName(preset.id);
                    if (command.isEmpty()) continue;
                    const auto label = skill ? preset.label : displayPreset(preset);
                    options.append({"preset:" + preset.id, "/" + command + "　" + label});
                }
            }
        } else {
            if (acceptsAttachment()) {
                options.append({"attach", tr("本地文档…")});
                for (auto it = turns_.crbegin(); it != turns_.crend(); ++it) {
                    if (it->answer.isEmpty() || it->running || it->cancelled || !it->error.isEmpty() || it->question) continue;
                    options.append({"excerpt:" + it->runId, tr("引用回答 · %1").arg(it->answer.left(120).simplified().left(64))});
                }
            }
            if (route_.imageInputEnabled && !agent_) options.append({"image", tr("本地图片…")});
            if (files_->available()) options.append({"files", tr("浏览工作区文件…")});
        }
        return options;
    };
    completions_ = new ComposerMenu(editor_, choices, [this](const QString& action) { runCommand(action); },
        [this](quint64 epoch, const QString& directory) { files_->requestDirectories(epoch, directory); },
        [this] { files_->cancelDirectories(); },
        [this](int start, const QString& directory, const QString& mention) {
            chooseDirectory(start, directory, mention);
        });
    stack->addWidget(completions_);
}

bool Workbench::runExactCommand(const QString& input)
{
    if (!input.startsWith('/') || input.size() < 2) return false;
    const auto name = input.mid(1).toLower();
    if (name == "compact") {
        if (openSummary()) editor_->clear();
        return true;
    }
    if (name == "workflow") {
        if (canLaunchWorkflow()) { editor_->clear(); launchWorkflow(); }
        else showError(tr("当前无法运行工作流。"));
        return true;
    }
    if (name == "goal") {
        if (canOpenGoal()) { editor_->clear(); openGoal(); }
        else showError(tr("当前无法设置会话目标。"));
        return true;
    }
    if (name == "reminder") {
        if (canOpenReminders()) { editor_->clear(); openReminders(); }
        else showError(tr("请在已保存的会话中使用提醒。"));
        return true;
    }
    if (name == "schedule") {
        if (canOpenSchedules()) { editor_->clear(); openSchedules(); }
        else showError(tr("请在已保存的会话中使用定时工作流。"));
        return true;
    }
    if (builtins.contains(name)) {
        editor_->clear();
        runCommand(name);
        return true;
    }
    QString selected;
    for (const auto& preset : presets_) {
        if (preset.id == "plan-review" && !reviewAvailable_) continue;
        if (ports::isWorkspaceSearchSkillPreset(preset.id)) {
            if (input.mid(1) != commandName(preset.id) && name != ports::workspaceSearchSkillId) continue;
            if (searchToolGeneration().isEmpty()) continue;
        } else if (name != commandName(preset.id).toLower() &&
                   !(ports::isSkillPreset(preset.id) && input.mid(1) == ports::skillRouteName(preset.id))) continue;
        if (!selected.isEmpty()) { showError(tr("有多项同名预设，请从候选中选择。")); return true; }
        selected = preset.id;
    }
    if (!selected.isEmpty()) {
        editor_->clear();
        choosePreset(selected);
        return true;
    }
    const auto skill = QString::fromLatin1(ports::workspaceSearchSkillId);
    if (name == skill || name.startsWith(skill + "@")) {
        showError(tr("请在已设置根目录的工作区选择可用的检索技能版本。"));
        return true;
    }
    if (name == "plan" || name == "plan-review" || name == "ask" || name == "skill-routing" || name == "analysis" ||
        name == "team-text" || name == "delegated-review" || name == "material-workflow") {
        showError(tr("当前未提供该 Agent 预设。"));
        return true;
    }
    return false;
}

void Workbench::runCommand(const QString& action)
{
    if (submitting_ || approval_ || archived_) return;
    if (action == "new") sidebar_->createSession();
    else if (action == "sessions") { setSidebar(true, false); sidebar_->focusSearch(); }
    else if (action == "model") openSettings();
    else if (action == "workflow" && canLaunchWorkflow()) launchWorkflow();
    else if (action == "goal" && canOpenGoal()) openGoal();
    else if (action == "reminder" && canOpenReminders()) openReminders();
    else if (action == "schedule" && canOpenSchedules()) openSchedules();
    else if (action == "attach" && acceptsAttachment()) chooseDocument();
    else if (action.startsWith("excerpt:") && acceptsAttachment()) chooseExcerpt(action.mid(8));
    else if (action.startsWith("preset:")) choosePreset(action.mid(7));
    else if (action == "find") navigate();
    else if (action == "compact") openSummary();
    else if (action == "direct") setAgent(false);
    else if (action == "agent" && agentAvailable_ && !image_ && !readDraft_) setAgent(true);
    else if (action == "search" && canSearch()) prepareSearch();
    else if (action == "files" && files_->available()) files_->showPanel();
    else if (action == "image" && route_.imageInputEnabled && !agent_) chooseImage();
    else showError(tr("当前会话无法执行该操作。"));
}

QString Workbench::presetLabel() const
{
    if (preset_ == "plan-review" && !reviewAvailable_) return {};
    if (ports::isWorkspaceSearchSkillPreset(preset_) && (!searchSkills_ || !search_ || searchToolGeneration_.isEmpty())) return {};
    for (const auto& entry : presets_) if (entry.id == preset_) return displayPreset(entry);
    return {};
}

bool Workbench::textSkill(const QString& preset)
{
    return preset == "skill-routing" ||
        (ports::isSkillPreset(preset) && !ports::isWorkspaceSearchSkillPreset(preset));
}

bool Workbench::updateSkillScope(const QString& presetLabel)
{
    const bool active = agent_ && textSkill(preset_);
    skillScope_->setVisible(active);
    const bool routing = active && preset_ == "skill-routing";
    QStringList versions;
    if (routing && agentAvailable_ && !presetLabel.isEmpty()) {
        for (const auto& item : presets_) {
            if (!ports::isSkillPreset(item.id) || ports::isWorkspaceSearchSkillPreset(item.id)) continue;
            const auto name = ports::skillRouteName(item.id);
            if (versions.contains(name) || versions.size() >= ports::maxSkillRouteChoices) {
                versions.clear();
                break;
            }
            versions.append(name);
        }
    }
    const auto list = versions.join('\n');
    if (skillVersions_->toPlainText() != list) skillVersions_->setPlainText(list);
    if (versions.isEmpty()) skillChoices_->setChecked(false);
    skillChoices_->setVisible(!versions.isEmpty());
    if (!active) return true;
    const bool valid = agentAvailable_ && !presetLabel.isEmpty() && (!routing || !versions.isEmpty());
    QString message;
    if (!valid) message = tr("技能已不可用，请重新选择技能或切换为直接问答。");
    else if (routing) message = tr("仅发送本轮输入的文字。模型可直接回答，或从 %1 项技能中选择一项。").arg(versions.size());
    else message = tr("仅发送本轮输入的文字 · %1").arg(presetLabel);
    if (valid) message += file_ || document_ ? tr("  资料保留在草稿，不附加资料和历史。") : tr("  不附加历史。");
    skillScope_->setText(message);
    skillScope_->setToolTip(routing ? list : preset_);
    return valid;
}

void Workbench::choosePreset(const QString& id)
{
    if (submitting_ || archived_ || !agentAvailable_ || approval_ || image_ || readDraft_) return;
    if (!id.isEmpty()) {
        const bool skill = ports::isWorkspaceSearchSkillPreset(id);
        if ((search_ && !skill) || ((file_ || document_) && id != "material-workflow" && !textSkill(id))) {
            showError(tr("该预设不支持当前资料，请先移除本轮资料。"));
            return;
        }
        if ((id == "plan-review" && !reviewAvailable_) ||
            std::none_of(presets_.cbegin(), presets_.cend(), [&](const auto& entry) { return entry.id == id; })) {
            showError(tr("该预设已变化，请重新选择。"));
            return;
        }
        if (skill) {
            const auto generation = searchToolGeneration();
            if (generation.isEmpty()) {
                showError(tr("工作区检索技能不可用，请检查工作区和检索工具。"));
                return;
            }
            selectDirectory(search_ ? search_->relativeDirectory : files_->directory(), id, generation);
            return;
        }
    }
    setAgent(true);
    preset_ = id;
    updateActions();
    layoutContent();
    editor_->setFocus();
}
} // namespace loom::chat
