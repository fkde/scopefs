#pragma once
#include "model.h"
#include <QHostAddress>

// A per-project SMB port can be ready before the shared server exists.
// Only the exact set of published sessions makes the GUI connection usable.
class SharedServer {
  Obj pending;
  qint64 since = 0;

public:
  enum State { Idle, Starting, Ready, Failed };
  State state = Idle;
  enum Problem { None, LocalPort, NetworkPort, Forwarding };
  Problem problem = None;
  QString networkHost;
  bool localOnly = false;

  static bool privateIp(const QString &host) {
    const QHostAddress ip(host);
    return ip.protocol() == QAbstractSocket::IPv4Protocol &&
           ip.toString() == host &&
           (ip.isInSubnet(QHostAddress("10.0.0.0"), 8) ||
            ip.isInSubnet(QHostAddress("172.16.0.0"), 12) ||
            ip.isInSubnet(QHostAddress("192.168.0.0"), 16));
  }

  static QString address(const QString &base, const QString &host = {}) {
    QUrl url(base);
    if (!url.isValid() || url.scheme() != "smb" || url.host().isEmpty() ||
        url.path().size() < 2)
      return {};
    url.setUserInfo({});
    if (!host.isEmpty()) {
      if (url.port(445) != 445)
        return {};
      url.setHost(host);
    }
    if (url.port() == 445)
      url.setPort(-1);
    return url.toString(QUrl::FullyEncoded);
  }

  // Expose one confirmed endpoint for the current batch. A forwarded demo
  // must never offer the guest address or loopback to its external client.
  void network(const Obj &ids, const Obj &status, const Obj &choice,
               bool forwarded, const QString &externalIp) {
    problem = None;
    networkHost.clear();
    localOnly = false;
    if (ids.isEmpty())
      return;
    const auto phase = status["state"].toString();
    if (state == Ready && !forwarded &&
        ((phase == "local" && choice.isEmpty()) ||
         phase == "unavailable" || phase == "error")) {
      localOnly = true;
      return;
    }
    if (status["sessions"].toObject() != ids ||
        status["port"].toInt(445) != 445)
      return;
    const bool blocked = phase == "port_unavailable";
    if (blocked && status["address"] == "127.0.0.1") {
      problem = LocalPort;
      return;
    }
    if (!forwarded) {
      for (auto key : {"address", "interface", "prefix", "sessions"})
        if (status[key] != choice[key])
          return;
    }
    if (blocked) {
      problem = forwarded ? Forwarding : NetworkPort;
      localOnly = !forwarded && state == Ready;
      return;
    }
    if (phase != "active" || state != Ready)
      return;
    const auto ip = forwarded ? externalIp : status["address"].toString();
    if (privateIp(ip))
      networkHost = ip;
    else if (forwarded)
      problem = Forwarding;
  }

  QString clientAddress(const QString &base) const {
    if (state != Ready || QUrl(base).port(445) != 445)
      return {};
    if (localOnly)
      return address(base, "127.0.0.1");
    return networkHost.isEmpty() ? QString() : address(base, networkHost);
  }

  void update(const Obj &ids, const Obj &info, qint64 now) {
    auto projects = info["projects"].toObject();
    auto links = info["links"].toObject();
    bool ready = !ids.isEmpty() && info["sessions"].toObject() == ids &&
                 !address(info["url"].toString()).isEmpty() &&
                 projects.keys() == ids.keys() && links.keys() == ids.keys();
    for (auto i = ids.begin(); ready && i != ids.end(); ++i)
      ready = !projects.value(i.key()).toString().isEmpty() &&
              !address(links.value(i.key()).toString()).isEmpty();
    if (ids.isEmpty() || ready) {
      pending = {};
      state = ready ? Ready : Idle;
      return;
    }
    if (pending != ids) {
      since = now;
      pending = ids;
    }
    state = now - since >= 15000 ? Failed : Starting;
  }
};
