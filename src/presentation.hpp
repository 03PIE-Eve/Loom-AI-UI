/** @file presentation.hpp
 * @brief 定义会话视图共用的原生展示控件。
 */
#pragma once
#include <QPushButton>
#include <QDialog>

class QLabel;

namespace loom::chat {
/** @brief 显示可选择的纯文本。窄窗内完整折行文件名、模型名与服务地址。 */
QLabel* wrappingLabel(QWidget* owner, const char* name);
enum class Glyph { Expand, Collapse, Send, Stop, Add, New, Search, Settings, More, Copy, Branch, Folder, Export, Report, Mic, Reset, Close };
QPushButton* iconButton(QWidget* parent, const char* id, const QString& label, Glyph glyph);
void setGlyph(QPushButton* button, Glyph glyph, const QString& label);
QString sheet(bool dark, bool solid);
/** @brief 自绘子控件按工作台主题取色，避免局部样式表还原系统浅色调色板。 */
bool darkSurface(const QWidget* widget);
bool reduceMotion(const QWidget* widget);
void revealComposer(QWidget* widget);
void revealPanel(QWidget* panel);
inline constexpr int CurrentOnly = 2;
QDialog* confirmation(QWidget* owner, const QString& title, const QString& body, const QString& action,
                      const QPixmap& thumbnail = {}, bool offerCurrentOnly = false, const QString& previewText = {});
} // namespace loom::chat
