#include <csignal>
#include <limits>
#include <sys/prctl.h>
#include <unistd.h>

#include <QCoreApplication>
#include <QFileInfo>
#include <QProcess>

#include "gladllm/ProcessGuard.h"

namespace gladllm {

void ProcessGuard::install(QProcess &proc)
{
    const pid_t parentPid = ::getpid();
    proc.setChildProcessModifier([parentPid]() {
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (::getppid() != parentPid)
            ::_exit(1);
    });
}

void ProcessGuard::attachParent(QProcess &)
{
    // The PDEATHSIG modifier already armed the child pre-exec.
}

qint64 ProcessGuard::currentPid()
{
    return QCoreApplication::applicationPid();
}

bool ProcessGuard::isProcessAlive(qint64 pid)
{
    if (pid <= 0 || pid > static_cast<qint64>((std::numeric_limits<pid_t>::max)()))
        return false;
    // Signal 0 performs the permission/existence check without delivering.
    return ::kill(static_cast<pid_t>(pid), 0) == 0;
}

QString ProcessGuard::processImagePath(qint64 pid)
{
    if (pid <= 0 || pid > static_cast<qint64>((std::numeric_limits<pid_t>::max)()))
        return {};
    const QString link = QStringLiteral("/proc/%1/exe").arg(pid);
    const QFileInfo info(link);
    // /proc/<pid>/exe is a symlink to the binary; the link target is the image.
    return info.symLinkTarget();
}

bool ProcessGuard::terminateProcess(qint64 pid)
{
    if (pid <= 0 || pid > static_cast<qint64>((std::numeric_limits<pid_t>::max)()))
        return false;
    return ::kill(static_cast<pid_t>(pid), SIGTERM) == 0;
}

}  // namespace gladllm