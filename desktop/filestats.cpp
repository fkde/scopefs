#include "filestats.h"
#include "language.h"

FileStats::FileStats() {
  setObjectName("fileStats");
  setTextFormat(Qt::RichText);
  setWordWrap(false);
  setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  delay.setSingleShot(true);
  connect(&delay, &QTimer::timeout, this, &FileStats::nextPage);
}

void FileStats::setProject(const QString &key, int rev, const Obj &profile,
                           bool active) {
  const bool changed = key != project || rev != revision;
  if (!changed && shared == active)
    return;
  project = key;
  revision = rev;
  draft = profile;
  shared = active;
  if (changed)
    recount();
  else
    display();
}

void FileStats::recount() {
  // The socket and any already queued replies belong to this scan alone.
  // Replacing its client cancels both when the selection or rules change.
  delay.stop();
  scan.reset();
  pages.clear();
  total = visible = 0;
  partial = unavailable = false;
  if (!project.isEmpty()) {
    scan = std::make_unique<Client>();
    pages.append(Page{"/"});
    delay.start(150);
  }
  display();
}

void FileStats::nextPage() {
  // Use the daemon's confined tree and effective rights. Read one page at
  // a time, depth first, without expanding rows or reading file contents.
  const auto page = pages.last();
  scan->call("tree.list", {{"draft", draft}, {"path", page.path},
                           {"preview", false}, {"offset", page.offset},
                           {"limit", 200}},
             [this, page](QJsonValue reply, Obj error) {
    pages.removeLast();
    if (!error.isEmpty() || !reply["entries"].isArray()) {
      partial = true;
      unavailable = (page.path == "/" && !page.offset) ||
                    error["code"] == "OFFLINE";
      if (unavailable)
        pages.clear();
    } else {
      const auto offset = reply["next"].toInt(-1);
      if (offset > page.offset)
        pages.append(Page{page.path, offset, page.listed});
      else if (offset >= 0)
        partial = true;
      if (reply["skipped"].toInt())
        partial = true;
      const auto parent = reply["rights"].toArray();
      // The agent must be able to list each directory along the path.
      // For a file, visibility alone is enough, even without read access.
      if (parent.size() < 2)
        partial = true;
      const bool listed = page.listed && parent.size() >= 2 &&
                          parent.at(0)["allowed"].toBool() &&
                          parent.at(1)["allowed"].toBool();
      for (QJsonValue entry : reply["entries"].toArray()) {
        const auto rights = entry["rights"].toArray();
        if (rights.isEmpty() || !entry["dir"].isBool()) {
          partial = true;
          continue;
        }
        const bool shown = listed && rights.first()["allowed"].toBool();
        if (entry["dir"].toBool()) {
          const auto prefix = page.path == "/" ? page.path : page.path + '/';
          pages.append(Page{prefix + entry["name"].toString(), 0, shown});
        } else {
          ++total;
          visible += shown;
        }
      }
    }
    if (!pages.isEmpty())
      return nextPage();
    display();
  });
}

void FileStats::resizeEvent(QResizeEvent *event) {
  QLabel::resizeEvent(event);
  display();
}

void FileStats::display() {
  if (project.isEmpty()) {
    clear();
    setAccessibleName({});
    setToolTip({});
    return;
  }
  if (unavailable || delay.isActive() || !pages.isEmpty()) {
    const auto status = unavailable ? tr("Dateizahl nicht verfügbar")
                                    : tr("Dateien werden gezählt …");
    setText(status);
    setAccessibleName(status);
    setToolTip(tr("Mit F5 aktualisieren"));
    return;
  }
  const QLocale locale(language::effective(language::preference()));
  const auto first = tr("Dateien gesamt");
  const auto second = shared ? tr("Freigegeben") : tr("In der Agentenansicht");
  const auto all = locale.toString(total);
  const auto count = locale.toString(visible);
  const auto warning = partial ? "  ·  " + tr("Unvollständig") : QString();
  const auto summary = first + " " + all + ", " + second + " " + count + warning;
  setAccessibleName(summary);
  auto text = QStringLiteral("%1 &nbsp;<b>%2</b> &nbsp; · &nbsp; %3 &nbsp;<b>%4</b>%5")
                  .arg(first, all, second, count, warning);
  // Keep the incomplete-count warning visible in the compact window.
  if (fontMetrics().horizontalAdvance(summary) + 32 > contentsRect().width()) {
    const auto ratio = QStringLiteral("<b>%1</b> / %2%3").arg(count, all, warning);
    const auto label = shared ? second : tr("Sichtbar");
    text = label + " " + ratio;
    if (fontMetrics().horizontalAdvance(label + " " + count + " / " + all + warning) + 8 >
        contentsRect().width())
      text = ratio;
  }
  setText(text);
  QStringList details{summary, tr("Die Gesamtzahl umfasst auch ausgeschlossene Dateien. "
                         "In der Agentenansicht zählen alle sichtbaren Dateien, "
                         "auch solche ohne Leserecht.")};
  if (partial)
    details << tr("Einige Einträge konnten nicht gezählt werden.");
  setToolTip(QStringLiteral("<qt>%1<br><br><b>%2</b></qt>")
                 .arg(details.join('\n').toHtmlEscaped().replace("\n", "<br>"),
                      tr("Mit F5 aktualisieren").toHtmlEscaped()));
}
