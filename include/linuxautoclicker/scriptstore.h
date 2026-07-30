#pragma once

#include "linuxautoclicker/script.h"

#include <QList>
#include <QString>

namespace lac {

struct StoredScript {
    QString path;
    MacroDocument document;
};

class ScriptStore final {
public:
    explicit ScriptStore(QString rootDirectory = {});

    [[nodiscard]] QString rootDirectory() const;
    [[nodiscard]] QList<StoredScript> loadAll(QStringList *errors = nullptr) const;
    [[nodiscard]] ParseResult loadFile(const QString &path) const;
    [[nodiscard]] bool save(const MacroDocument &document, QString *error = nullptr) const;
    [[nodiscard]] bool remove(const QUuid &uuid, QString *error = nullptr) const;
    [[nodiscard]] ParseResult importFile(const QString &path,
                                         QString *savedPath = nullptr) const;
    [[nodiscard]] bool exportFile(const MacroDocument &document,
                                  const QString &path,
                                  QString *error = nullptr) const;
    [[nodiscard]] QString pathFor(const QUuid &uuid) const;

private:
    QString root_;
};

} // namespace lac

