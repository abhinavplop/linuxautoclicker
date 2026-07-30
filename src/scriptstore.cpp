#include "linuxautoclicker/scriptstore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

namespace lac {

ScriptStore::ScriptStore(QString rootDirectory)
{
    if (rootDirectory.isEmpty()) {
        rootDirectory =
            QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + QStringLiteral("/scripts");
    }
    root_ = QDir::cleanPath(rootDirectory);
}

QString ScriptStore::rootDirectory() const
{
    return root_;
}

QList<StoredScript> ScriptStore::loadAll(QStringList *errors) const
{
    QList<StoredScript> scripts;
    QDir directory(root_);
    if (!directory.exists()) {
        return scripts;
    }
    const auto entries = directory.entryInfoList(
        {QStringLiteral("*.lac.json")}, QDir::Files | QDir::Readable, QDir::Name);
    for (const auto &entry : entries) {
        auto parsed = loadFile(entry.absoluteFilePath());
        if (parsed.document) {
            scripts.append({entry.absoluteFilePath(), *parsed.document});
        } else if (errors) {
            errors->append(QStringLiteral("%1: %2")
                               .arg(entry.fileName(),
                                    parsed.validation.errors.join(QStringLiteral("; "))));
        }
    }
    return scripts;
}

ParseResult ScriptStore::loadFile(const QString &path) const
{
    ParseResult result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.validation.errors.append(file.errorString());
        return result;
    }
    constexpr qint64 maximumScriptBytes = 16 * 1024 * 1024;
    if (file.size() > maximumScriptBytes) {
        result.validation.errors.append(
            QStringLiteral("Script exceeds the 16 MiB import limit"));
        return result;
    }
    QJsonParseError error;
    const auto json = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !json.isObject()) {
        result.validation.errors.append(
            QStringLiteral("Invalid JSON: %1").arg(error.errorString()));
        return result;
    }
    return scriptFromJson(json.object());
}

bool ScriptStore::save(const MacroDocument &document, QString *error) const
{
    return exportFile(document, pathFor(document.uuid), error);
}

bool ScriptStore::remove(const QUuid &uuid, QString *error) const
{
    const QString path = pathFor(uuid);
    if (!QFileInfo::exists(path)) {
        return true;
    }
    if (!QFile::remove(path)) {
        if (error) {
            *error = QStringLiteral("Could not remove %1").arg(path);
        }
        return false;
    }
    return true;
}

ParseResult ScriptStore::importFile(const QString &path, QString *savedPath) const
{
    auto result = loadFile(path);
    if (!result.document) {
        QFile raw(path);
        if (raw.open(QIODevice::ReadOnly)) {
            result = importWdotoolTrace(raw.readAll(), QFileInfo(path).completeBaseName());
        }
    }
    if (!result.document) {
        return result;
    }
    result.document->uuid = QUuid::createUuid();
    result.document->createdAt = QDateTime::currentDateTimeUtc();
    result.document->updatedAt = result.document->createdAt;
    QString error;
    if (!save(*result.document, &error)) {
        result.validation.errors.append(error);
        result.document.reset();
    } else if (savedPath) {
        *savedPath = pathFor(result.document->uuid);
    }
    return result;
}

bool ScriptStore::exportFile(const MacroDocument &document,
                             const QString &path,
                             QString *error) const
{
    const auto validation = validateScript(document);
    if (!validation.ok()) {
        if (error) {
            *error = validation.errors.join(QStringLiteral("; "));
        }
        return false;
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        if (error) {
            *error = QStringLiteral("Could not create script directory");
        }
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    const QByteArray bytes =
        QJsonDocument(scriptToJson(document)).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    return true;
}

QString ScriptStore::pathFor(const QUuid &uuid) const
{
    return root_ + QLatin1Char('/')
        + uuid.toString(QUuid::WithoutBraces) + QStringLiteral(".lac.json");
}

} // namespace lac
