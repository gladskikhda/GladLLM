#include "gladllm/HostInfo.h"

#ifdef GLADLLM_HAVE_GUI
#include <QDesktopServices>
#endif
#include <QMutex>
#include <QMutexLocker>

namespace gladllm {

namespace {

struct HostState {
    QMutex mutex;
    QString applicationName;
    QString managedAlias;
    UrlOpener urlOpener;
};

HostState &hostState()
{
    static HostState state;
    return state;
}

}  // namespace

void setApplicationName(const QString &name)
{
    HostState &state = hostState();
    const QMutexLocker locker(&state.mutex);
    state.applicationName = name;
}

QString applicationName()
{
    HostState &state = hostState();
    const QMutexLocker locker(&state.mutex);
    return state.applicationName;
}

void setManagedAlias(const QString &alias)
{
    HostState &state = hostState();
    const QMutexLocker locker(&state.mutex);
    state.managedAlias = alias;
}

QString managedAlias()
{
    HostState &state = hostState();
    const QMutexLocker locker(&state.mutex);
    return state.managedAlias.isEmpty() ? QStringLiteral("local") : state.managedAlias;
}

void setUrlOpener(UrlOpener opener)
{
    HostState &state = hostState();
    const QMutexLocker locker(&state.mutex);
    state.urlOpener = std::move(opener);
}

bool openUrl(const QUrl &url)
{
    UrlOpener opener;
    {
        HostState &state = hostState();
        const QMutexLocker locker(&state.mutex);
        opener = state.urlOpener;
    }
    if (opener)
        return opener(url);
#ifdef GLADLLM_HAVE_GUI
    return QDesktopServices::openUrl(url);
#else
    Q_UNUSED(url);
    return false;
#endif
}

}  // namespace gladllm
