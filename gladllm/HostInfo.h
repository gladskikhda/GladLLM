#pragma once

#include <functional>

#include <QString>
#include <QUrl>

namespace gladllm {

using UrlOpener = std::function<bool(const QUrl &)>;

void setApplicationName(const QString &name);
QString applicationName();

void setManagedAlias(const QString &alias);
QString managedAlias();

void setUrlOpener(UrlOpener opener);
bool openUrl(const QUrl &url);

}  // namespace gladllm
