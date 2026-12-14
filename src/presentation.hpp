#pragma once
#include <QPushButton>

namespace loom::chat {
enum class Glyph { Expand, Collapse, Send, Stop, Add, New, Search, Settings, More, Copy, Branch };
QPushButton* iconButton(QWidget* parent, const char* id, const QString& label, Glyph glyph);
void setGlyph(QPushButton* button, Glyph glyph, const QString& label);
QString sheet(bool dark);
bool reduceMotion(const QWidget* widget);
void revealComposer(QWidget* widget);
} // namespace loom::chat
