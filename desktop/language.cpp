#include "language.h"
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>
#include <QTranslator>

namespace language {
QString preference() {
  const auto saved = QSettings("ScopeFS", "Desktop").value("view/language");
  return saved == "en" || saved == "de" ? saved.toString() : "system";
}

QString effective(const QString &choice) {
  if (choice == "de" || choice == "en")
    return choice;
  for (const auto &tag : QLocale::system().uiLanguages()) {
    const auto code = tag.section('-', 0, 0).toLower();
    if (code == "de" || code == "en")
      return code;
  }
  return "de";
}

static QString current;

void apply(const QString &choice) {
  const auto code = effective(choice);
  if (current == code)
    return;
  static auto *app = new QTranslator(qApp);
  static auto *qt = new QTranslator(qApp);
  qApp->removeTranslator(app);
  qApp->removeTranslator(qt);
  current = code;
  if (code == "de" &&
      qt->load("qtbase_de", QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
    qApp->installTranslator(qt);
  if (app->load(":/i18n/scopefs_" + code + ".qm"))
    qApp->installTranslator(app);
  else
    qWarning("ScopeFS translation catalog could not be loaded");
}

// Only translate service diagnostics, never paths, credentials or IPC keys.
QString message(const QString &text) {
  if (current != "en" || text.isEmpty())
    return text;
  static const auto messages = [] {
    QFile file(":/i18n/messages.en.json");
    if (!file.open(QIODevice::ReadOnly))
      return QJsonObject{};
    return QJsonDocument::fromJson(file.readAll()).object();
  }();
  if (messages.contains(text))
    return messages.value(text).toString();
  // Match complete diagnostic templates. Insert paths and OS errors verbatim,
  // even when a path contains '%' or a placeholder of its own.
  for (auto it = messages.begin(); it != messages.end(); ++it) {
    if (!it.key().contains("{}"))
      continue;
    const auto src = it.key().split("{}");
    const auto dst = it.value().toString().split("{}");
    if (src.size() != dst.size() || !text.startsWith(src.first()) ||
        !text.endsWith(src.last()) ||
        text.size() < src.first().size() + src.last().size())
      continue;
    const auto inside = text.mid(src.first().size(), text.size() -
                                src.first().size() - src.last().size());
    if (src.size() == 2)
      return dst.first() + inside + dst.last();
    const auto at = inside.indexOf(src[1]);
    if (src.size() == 3 && at >= 0)
      return dst.first() + inside.left(at) + dst[1] +
             inside.mid(at + src[1].size()) + dst.last();
  }
  return text;
}
} // namespace language
