#include "catalog_settings.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace loom::chat {
namespace {
constexpr int maxSettingsBytes = 8 * 1024 * 1024;
QString path(const QString& profile)
{
    return QDir(profile).filePath("loom-ai-ui.json");
}

QString key(const QString& history)
{
    return QString::fromLatin1(QCryptographicHash::hash(history.toUtf8(), QCryptographicHash::Sha256).toHex());
}

std::optional<QJsonObject> readProfiles(const QString& profile)
{
    if (!QDir::isAbsolutePath(profile)) return {};
    const QFileInfo info(path(profile));
    if (info.isSymLink()) return {};
    if (!info.exists()) return QJsonObject{};
    QFile file(info.absoluteFilePath());
    if (!info.isFile() || info.size() > maxSettingsBytes || !file.open(QIODevice::ReadOnly)) return {};
    const auto object = QJsonDocument::fromJson(file.read(maxSettingsBytes + 1)).object();
    if (object.value("version").toInt() != 1 || !object.value("histories").isObject()) return {};
    return object.value("histories").toObject();
}
} // namespace

CatalogSettings CatalogSettings::read(const QString& profile, const QString& history)
{
    CatalogSettings result;
    if (history.isEmpty()) return result;
    const auto profiles = readProfiles(profile);
    if (!profiles) return result;
    const auto settings = profiles->value(key(history)).toObject();
    result.indexedHistorySearch = settings.value("indexedHistorySearch").toBool();
    const auto mode = settings.value("layout").toString();
    if (mode == "flat") result.layout = Layout::Flat;
    else if (mode == "tree") result.layout = Layout::Tree;
    for (const auto& id : settings.value("collapsed").toArray())
        if (!id.toString().isEmpty()) result.collapsed.insert(id.toString());
    result.order = SessionCatalogOrder::fromSettings(QJsonDocument(settings.value("order").toObject())
                                                     .toJson(QJsonDocument::Compact));
    return result;
}

bool CatalogSettings::save(const QString& profile, const QString& history) const
{
    if (history.isEmpty()) return false;
    auto profiles = readProfiles(profile);
    if (!profiles) return false;
    const auto mode = layout == Layout::Flat ? "flat" : layout == Layout::Tree ? "tree" : "workspace";
    auto ids = collapsed.values();
    std::sort(ids.begin(), ids.end());
    profiles->insert(key(history), QJsonObject{{"layout", mode}, {"collapsed", QJsonArray::fromStringList(ids)},
                                               {"indexedHistorySearch", indexedHistorySearch},
                                               {"order", QJsonDocument::fromJson(order.settings()).object()}});
    const auto data = QJsonDocument(QJsonObject{{"version", 1}, {"histories", *profiles}}).toJson(QJsonDocument::Compact);
    if (data.size() > maxSettingsBytes || !QDir().mkpath(profile)) return false;
    QSaveFile file(path(profile));
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

bool CatalogSettings::remove(const QString& profile)
{
    if (!QDir::isAbsolutePath(profile)) return false;
    const QFileInfo info(path(profile));
    if (info.isSymLink()) return false;
    return !info.exists() || (info.isFile() && QFile::remove(info.absoluteFilePath()));
}
} // namespace loom::chat
