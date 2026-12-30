
#include "gladllm/ServerLaunchConfig.h"

#include "gladllm/KnownModels.h"
#include "gladllm/LaunchProfileStore.h"
#include "gladllm/RuntimeSettings.h"
#include "gladllm/ServerCapabilities.h"

#include <algorithm>
#include <cmath>

namespace gladllm {

ServerLaunchConfig ServerLaunchConfig::fromSettings(const RuntimeSettings &settings, const LaunchProfileStore &launchProfiles, const QString &task)
{
    ServerLaunchConfig cfg;
    cfg.modelPath = settings.modelPathForTask(task);
    cfg.mmprojPath = settings.projectorPathForTask(task);
    cfg.draftPath = settings.draftPathForTask(task);
    const QString modelId = settings.modelIdForTask(task);
    if (const ModelTaskBinding *binding = launchProfiles.models().binding(modelId, task))
        cfg.modelAlias = binding->alias;
    cfg.host = settings.launchHost();
    cfg.port = settings.launchPort();
    cfg.parameters = launchProfiles.activeProfile(modelId, task).parameters;
    return cfg;
}

bool ServerLaunchConfig::operator==(const ServerLaunchConfig &other) const
{
    return program == other.program && modelPath == other.modelPath && mmprojPath == other.mmprojPath && draftPath == other.draftPath && modelAlias == other.modelAlias && host == other.host &&
           port == other.port && parameters == other.parameters;
}

namespace {

QString displayEscape(const QString &token)
{
    if (token.isEmpty())
        return QStringLiteral("\"\"");
    bool needsQuotes = false;
    for (const QChar ch : token) {
        if (ch.isSpace() || ch == u'\"' || ch == u'\\' || ch == u'\'')
            needsQuotes = true;
    }
    if (!needsQuotes)
        return token;

    QString out = QStringLiteral("\"");
    for (const QChar ch : token) {
        if (ch == u'\"' || ch == u'\\')
            out.append(u'\\');
        out.append(ch);
    }
    out.append(u'\"');
    return out;
}

void appendPair(QStringList &args, const QString &flag, const QString &value)
{
    args.append(flag);
    args.append(value);
}

QString formatNumber(double value)
{
    if (std::isfinite(value) && std::trunc(value) == value && std::abs(value) < 9e15)
        return QString::number(static_cast<qint64>(value));
    return QString::number(value);
}

}  // namespace

QStringList ServerLaunchConfig::toArguments(const ServerCapabilities &caps) const
{
    QStringList args;

    if (!modelPath.isEmpty())
        appendPair(args, QStringLiteral("--model"), modelPath);

    if (!mmprojPath.isEmpty())
        appendPair(args, QStringLiteral("--mmproj"), mmprojPath);

    if (!draftPath.isEmpty())
        appendPair(args, QStringLiteral("--model-draft"), draftPath);

    if (caps.supportsAlias && !modelAlias.isEmpty())
        appendPair(args, QStringLiteral("--alias"), modelAlias);

    if (!host.isEmpty())
        appendPair(args, QStringLiteral("--host"), host);

    if (port > 0)
        appendPair(args, QStringLiteral("--port"), QString::number(port));

    const bool capsKnown = caps.ok || !caps.build.isEmpty();
    QList<LaunchParameter> rows = parameters;
    std::stable_sort(rows.begin(), rows.end(), [](const LaunchParameter &a, const LaunchParameter &b) { return a.order < b.order; });
    for (const LaunchParameter &p : rows) {
        if (LaunchProfile::reservedArgNames().contains(p.name))
            continue;  // owned by the fields above; never duplicated
        QString bare = p.name;
        while (bare.startsWith(u'-'))
            bare.remove(0, 1);
        const QString flag = p.name.startsWith(u'-') ? p.name : QStringLiteral("--") + p.name;
        if (capsKnown) {
            if (bare == QLatin1String("jinja") && !caps.supportsJinja)
                continue;
            if ((bare == QLatin1String("cache-type-k") || bare == QLatin1String("ctk")) && !caps.supportsCacheTypeK)
                continue;
            if ((bare == QLatin1String("cache-type-v") || bare == QLatin1String("ctv")) && !caps.supportsCacheTypeV)
                continue;
            if (bare == QLatin1String("flash-attn") || bare == QLatin1String("fa")) {
                if (!caps.supportsFlashAttn)
                    continue;
                if (!caps.supportsFlashAttnValue) {
                    if (p.kind == LaunchValueKind::Text) {
                        const QString val = p.value.toString().trimmed().toLower();
                        if (val == QLatin1String("off") || val == QLatin1String("0") || val == QLatin1String("false"))
                            continue;
                    }
                    args.append(flag);
                    continue;
                }
            }
        }
        args.append(flag);
        if (p.kind == LaunchValueKind::Number)
            args.append(formatNumber(p.value.toDouble()));
        else if (p.kind == LaunchValueKind::Text)
            args.append(p.value.toString());
    }

    return args;
}

QString ServerLaunchConfig::toDisplayCommand(const ServerCapabilities &caps) const
{
    QStringList tokens;
    if (!program.isEmpty())
        tokens.append(displayEscape(program));
    for (const QString &arg : toArguments(caps))
        tokens.append(displayEscape(arg));
    return tokens.join(QStringLiteral(" "));
}

}  // namespace gladllm
