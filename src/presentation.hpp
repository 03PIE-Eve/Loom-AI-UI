#pragma once
#include <QPushButton>
#include <QDialog>

namespace loom::chat {
enum class Glyph { Expand, Collapse, Send, Stop, Add, New, Search, Settings, More, Copy, Branch, Folder, Export };
QPushButton* iconButton(QWidget* parent, const char* id, const QString& label, Glyph glyph);
void setGlyph(QPushButton* button, Glyph glyph, const QString& label);
QString sheet(bool dark);
bool reduceMotion(const QWidget* widget);
void revealComposer(QWidget* widget);
inline constexpr int CurrentOnly = 2;
QDialog* confirmation(QWidget* owner, const QString& title, const QString& body, const QString& action,
                      const QPixmap& thumbnail = {}, bool offerCurrentOnly = false, const QString& previewText = {});
} // namespace loom::chat
