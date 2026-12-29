// Test guest only. Validate project logins against the current session snapshot.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QSet>
#include <QUrl>

#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

namespace {
void require(bool ok) {
  if (!ok) {
    std::fputs("Bitte die Projektfreigaben der Demo prüfen.\n", stderr);
    std::exit(1);
  }
}

QByteArray readFile(const QString &path) {
  QFile f(path);
  require(f.open(QIODevice::ReadOnly));
  auto bytes = f.read(1024 * 1024);
  require(f.atEnd() && f.error() == QFile::NoError);
  return bytes;
}

void createFile(const QString &path, const QByteArray &contents) {
  QFile f(path);
  require(f.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  require(f.write(contents) == contents.size() && f.flush());
}

QString runtime() {
  auto path = qEnvironmentVariable("XDG_RUNTIME_DIR");
  require(QDir::isAbsolutePath(path));
  return path + "/scopefs/";
}

QJsonValue call(const QString &method, QJsonObject params = {}) {
  QLocalSocket s;
  s.connectToServer(runtime() + "control.sock");
  require(s.waitForConnected(10000));
  auto request = QJsonDocument(QJsonObject{{"v", 1}, {"id", "demo"},
                                           {"method", method}, {"params", params}})
                     .toJson(QJsonDocument::Compact) + '\n';
  require(s.write(request) == request.size());
  while (s.bytesToWrite())
    require(s.waitForBytesWritten(10000));
  while (!s.canReadLine()) {
    require(s.bytesAvailable() < 1024 * 1024);
    require(s.waitForReadyRead(45000));
  }
  auto response = QJsonDocument::fromJson(s.readLine(1024 * 1024)).object();
  require(response.value("id") == "demo" && response.value("v") == 1 &&
          !response.contains("error") && response.contains("result"));
  return response.value("result");
}

QJsonArray projects() {
  require(QFileInfo(runtime() + "orb-network").isFile());
  const auto endpoint = runtime() + "platform.json";
  const auto server = QJsonDocument::fromJson(readFile(endpoint)).object();
  const auto users = server.value("projects").toObject();
  const auto owner = server.value("owner").toString();
  require(!users.isEmpty() && !owner.isEmpty());
  QJsonArray rows;
  QSet<QString> seen;
  int offset = 0;
  for (;;) {
    const auto sessions = call("session.list", {{"offset", offset}});
    require(sessions.isArray());
    const auto page = sessions.toArray();
    for (const auto &row : page) {
      auto s = row.toObject();
      const auto key = s.value("profile_id").toString();
      if (!users.contains(key))
        continue;
      const auto user = users.value(key).toString();
      require(!key.isEmpty() && !user.isEmpty() && owner != user && !seen.contains(key));
      require(s.value("status") == "active" && !s.value("session_id").toString().isEmpty() &&
              server.value("sessions").toObject().value(key) == s.value("session_id"));
      auto access = call("share.credentials", {{"profile_id", key}}).toObject();
      require(access.value("user") == user && access.value("locked").toBool());
      auto link = server.value("links").toObject().value(key).toString();
      require(link.startsWith("smb://127.0.0.1/"));
      rows.append(QJsonArray{user, link, access.value("password"), s.value("mode")});
      seen.insert(key);
    }
    offset += page.size();
    if (page.size() < 200)
      break;
  }
  require(seen.size() == users.size() &&
          QJsonDocument::fromJson(readFile(endpoint)).object() == server);
  return rows;
}

void setupVolumes() {
  require(QDir::setCurrent(QDir::homePath() + "/scopefs"));
  const auto sessions = call("session.list");
  require(sessions.isArray() && sessions.toArray().isEmpty());
  auto first = call("profile.get", {{"name", "PHP Coding"}}).toObject();
  auto profile = first.value("profile").toObject();
  auto base = profile.value("source").toString();
  require(base == QDir::homePath() + "/Projekte/Demo" && !QFileInfo(base).isSymLink());
  require(readFile(base + "/src/Allowed.php") == "<?php echo \"Hallo\";\n");
  const auto folder = QDir::homePath() + "/Projekte/Example";
  require(QDir().mkdir(folder));
  require(QProcess::execute("scripts/fixture", {folder}) == 0);
  require(QDir().mkdir(folder + "/.gitea"));
  createFile(folder + "/.gitea/deploy.yaml", "demo: true\n");
  createFile(folder + "/.gitea/README.md", "# Automatisierung\n");
  createFile(folder + "/debug.log", "Synthetic log\n");
  auto spec = QJsonDocument::fromJson(readFile("tests/demo-profile.json")).object();
  auto exclusions = spec.value("exclude").toArray();
  auto rules = spec.value("rules").toArray();
  require(!rules.isEmpty() && !exclusions.isEmpty());
  exclusions.append(".gitea/deploy.yaml");
  exclusions.append("*.log");
  rules.append(QJsonObject{{"path", "/.gitea"}, {"scope", "subtree"},
                           {"visible", "allow"}, {"read", "allow"}});
  spec["rules"] = rules;
  spec["exclude"] = exclusions;
  spec["name"] = "Example";
  spec["mode"] = "read_only";
  spec["source"] = folder;
  auto second = call("profile.save", {{"profile", spec}}).toObject();
  if (profile.value("mode") != "read_only") {
    profile["mode"] = "read_only";
    first = call("profile.save", {{"profile_id", first.value("id")},
                                   {"expected_revision", first.value("revision")},
                                   {"profile", profile}}).toObject();
  }
  for (const auto &item : {second, first}) {
    auto details = call("session.mount", {{"profile_id", item.value("id")},
                                           {"expected_revision", item.value("revision")},
                                           {"samba", true}}).toObject();
    auto url = details.value("samba").toObject().value("url").toString();
    require(!url.isEmpty());
    std::printf("%s %s\n", qPrintable(item.value("profile").toObject().value("name").toString()),
                qPrintable(url));
  }
}
} // namespace

int main(int argc, char **argv) {
  umask(0077);
  QCoreApplication app(argc, argv);
  require(getuid() != 0 && geteuid() == getuid() && QDir::homePath() == "/home/demo" &&
          QHostInfo::localHostName() == "scopefs-demo");
  const auto args = app.arguments().mid(1);
  if (args == QStringList{"volumes"}) {
    setupVolumes();
  } else if (args == QStringList{"projects"}) {
    require(!isatty(STDOUT_FILENO));
    auto data = QJsonDocument(projects()).toJson(QJsonDocument::Compact);
    require(std::fwrite(data.data(), 1, data.size(), stdout) == size_t(data.size()));
  } else if (args.size() == 2 && args[0] == "check" &&
             (args[1] == "Example" || args[1] == "PHP%20Coding")) {
    require(!isatty(STDOUT_FILENO));
    const auto key = call("profile.get", {{"name", QUrl::fromPercentEncoding(args[1].toUtf8())}})
                         .toObject().value("id").toString();
    const auto link = "smb://127.0.0.1/" + args[1];
    const auto server = QJsonDocument::fromJson(readFile(runtime() + "platform.json")).object();
    require(!key.isEmpty() && server.value("links").toObject().value(key) == link);
    const auto rows = projects();
    for (const auto &row : rows) {
      auto fields = row.toArray();
      if (fields[1] == link && server.value("projects").toObject().value(key) == fields[0]) {
        const auto password = fields[2].toString().toUtf8();
        require(!password.isEmpty() && !password.contains('\r') && !password.contains('\n'));
        std::printf("%s %s\n", qPrintable(fields[0].toString()), password.constData());
        return 0;
      }
    }
    return 1;
  } else {
    return 2;
  }
}
