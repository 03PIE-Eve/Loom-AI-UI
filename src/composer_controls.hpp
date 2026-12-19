/** @file composer_controls.hpp
 * @brief 组织输入区两组控件和互斥浮层，不持有会话或凭据副本。
 */
#pragma once
#include "workbench.hpp"

class QBoxLayout;
class QListWidget;
class QSlider;

namespace loom::chat {
/** @brief 模型列表只在用户展开时读取。浮层关闭、切换服务或换页都会撤销读取。 */
class ComposerControls final : public QObject {
public:
    ComposerControls(Workbench& view, QPushButton* add, QVBoxLayout* stack);
    ~ComposerControls() override;
    void arrange(int span);
    void position();
    void dismiss();
    void updateMode(const QString& label);
    void resetChoices();
private:
    void buildModel();
    void buildPolicy();
    void chooseModel(const QString& name);
    void listModels();
    void showNotice(const QString& text);
    void setStrength(int index);
    void toggle(QFrame* panel, QPushButton* anchor);
    bool eventFilter(QObject*, QEvent*) override;
    Workbench& view_;
    QPushButton *add_, *policy_, *mic_, *models_;
    QBoxLayout* actions_;
    QFrame *policyPanel_, *modelPanel_, *voicePanel_;
    QFrame* active_ = nullptr;
    QPushButton* anchor_ = nullptr;
    QSlider* strength_;
    QLabel *title_, *notice_;
    QListWidget* choices_;
    pr::CancellationSource cancel_;
    bool saving_ = false;
};
}
