#pragma once
#include <QString>

namespace language {
QString preference();
QString effective(const QString &choice);
void apply(const QString &choice);
QString message(const QString &text);
} // namespace language
