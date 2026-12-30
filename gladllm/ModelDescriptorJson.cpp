#include "gladllm/ModelDescriptorJson.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

#include "gladllm/LaunchProfile.h"

namespace gladllm {

namespace {

QString trDesc(const char *text)
{
    return QCoreApplication::translate("gladllm::ModelDescriptorJson", text);
}

void setErr(QString *error, const QString &message)
{
    if (error)
        *error = message;
}

}  // namespace

ModelModule parseModelModule(const QJsonObject &object, QString *error)
{
    ModelModule module;
    if (object.isEmpty())
        return module;
    module.id = object.value(QStringLiteral("id")).toString();
    module.file = object.value(QStringLiteral("file")).toString();
    module.sha256 = object.value(QStringLiteral("sha256")).toString().toLower();
    module.repo = object.value(QStringLiteral("repo")).toString();
    module.revision = object.value(QStringLiteral("revision")).toString();
    module.sizeBytes = static_cast<qint64>(object.value(QStringLiteral("sizeBytes")).toDouble(0));
    if (module.sizeBytes < 0) {
        setErr(error, trDesc("Model module %1 has negative sizeBytes").arg(module.id));
        return module;
    }
    if (module.file.isEmpty())
        setErr(error, trDesc("Model module %1 has no file name").arg(module.id));
    return module;
}

ModelFiles parseModelFiles(const QJsonObject &root, const QString &profileId, QString *error)
{
    ModelFiles files;
    const QJsonObject object = root.value(QStringLiteral("files")).toObject();
    if (object.isEmpty())
        return files;

    files.repo = object.value(QStringLiteral("repo")).toString();
    files.revision = object.value(QStringLiteral("revision")).toString();
    if (files.repo.isEmpty()) {
        setErr(error, trDesc("Model profile %1 has files without a repo").arg(profileId));
        return files;
    }

    const QJsonArray quantsArray = object.value(QStringLiteral("quants")).toArray();
    for (const QJsonValue &value : quantsArray) {
        const QJsonObject entry = value.toObject();
        ModelQuantization quant;
        quant.id = entry.value(QStringLiteral("id")).toString();
        quant.file = entry.value(QStringLiteral("file")).toString();
        quant.sha256 = entry.value(QStringLiteral("sha256")).toString().toLower();
        quant.sizeBytes = static_cast<qint64>(entry.value(QStringLiteral("sizeBytes")).toDouble(0));
        if (quant.id.isEmpty() || quant.file.isEmpty() || quant.sizeBytes < 0) {
            setErr(error, trDesc("Model profile %1 has an invalid quantization entry").arg(profileId));
            return files;
        }
        files.quants.append(quant);
    }
    if (files.quants.isEmpty()) {
        setErr(error, trDesc("Model profile %1 has no quantizations").arg(profileId));
        return files;
    }

    QString moduleErr;
    files.projector = parseModelModule(object.value(QStringLiteral("mmproj")).toObject(), &moduleErr);
    if (!moduleErr.isEmpty()) {
        setErr(error, moduleErr);
        return files;
    }
    files.draft = parseModelModule(object.value(QStringLiteral("mtp")).toObject(), &moduleErr);
    if (!moduleErr.isEmpty())
        setErr(error, moduleErr);
    return files;
}

ModelMemoryCard parseModelMemoryCard(const QJsonObject &root)
{
    ModelMemoryCard memory;
    const QJsonObject object = root.value(QStringLiteral("memory")).toObject();
    if (object.isEmpty())
        return memory;
    memory.nLayer = object.value(QStringLiteral("nLayer")).toInt(0);
    memory.nKvLayers = object.value(QStringLiteral("nKvLayers")).toInt(0);
    memory.nHead = object.value(QStringLiteral("nHead")).toInt(0);
    memory.nKvHead = object.value(QStringLiteral("nKvHead")).toInt(0);
    memory.headDim = object.value(QStringLiteral("headDim")).toInt(0);
    memory.nEmbd = object.value(QStringLiteral("nEmbd")).toInt(0);
    memory.nFf = object.value(QStringLiteral("nFf")).toInt(0);
    memory.nMoeLayers = object.value(QStringLiteral("nMoeLayers")).toInt(0);
    memory.nExpertUsed = object.value(QStringLiteral("nExpertUsed")).toInt(0);
    memory.nExpertFf = object.value(QStringLiteral("nExpertFf")).toInt(0);
    memory.visionTokens = object.value(QStringLiteral("visionTokens")).toInt(0);
    memory.visionBytesPerToken = static_cast<qint64>(object.value(QStringLiteral("visionBytesPerToken")).toDouble(0));
    memory.visionBufferBytes = static_cast<qint64>(object.value(QStringLiteral("visionBufferBytes")).toDouble(0));
    memory.draftBytes = static_cast<qint64>(object.value(QStringLiteral("draftBytes")).toDouble(0));
    memory.draftKvBytesPerToken = static_cast<qint64>(object.value(QStringLiteral("draftKvBytesPerToken")).toDouble(0));
    memory.draftContextBytes = static_cast<qint64>(object.value(QStringLiteral("draftContextBytes")).toDouble(0));
    memory.workingSetBytesPerToken = static_cast<qint64>(object.value(QStringLiteral("workingSetBytesPerToken")).toDouble(0));
    memory.workingSetContextBytes = static_cast<qint64>(object.value(QStringLiteral("workingSetContextBytes")).toDouble(0));
    memory.kvBytesPerToken = static_cast<qint64>(object.value(QStringLiteral("kvBytesPerToken")).toDouble(0));
    memory.kvBytesFixed = static_cast<qint64>(object.value(QStringLiteral("kvBytesFixed")).toDouble(0));
    memory.cpuOffload = object.value(QStringLiteral("cpuOffload")).toBool(false);
    memory.ramHeadroomBytes = static_cast<qint64>(object.value(QStringLiteral("ramHeadroomBytes")).toDouble(0));
    memory.valid = memory.nLayer > 0 && memory.nKvHead > 0 && memory.headDim > 0;
    return memory;
}

ModelDescriptor parseModelDescriptor(const QJsonObject &root, QString *error)
{
    ModelDescriptor descriptor;
    descriptor.id = root.value(QStringLiteral("id")).toString();
    if (descriptor.id.isEmpty()) {
        setErr(error, trDesc("Model profile has an empty id"));
        return descriptor;
    }
    descriptor.title = root.value(QStringLiteral("title")).toString();
    if (descriptor.title.isEmpty())
        descriptor.title = descriptor.id;
    descriptor.minBuild = root.value(QStringLiteral("minBuild")).toString();
    descriptor.license = root.value(QStringLiteral("license")).toString();
    descriptor.runtimeNote = root.value(QStringLiteral("runtimeNote")).toString();
    descriptor.provenance = root.value(QStringLiteral("provenance")).toString();
    descriptor.externalOnly = root.value(QStringLiteral("externalOnly")).toBool(false);
    const bool globalDefault = root.value(QStringLiteral("default")).toBool(false);

    QString filesErr;
    descriptor.files = parseModelFiles(root, descriptor.id, &filesErr);
    if (!filesErr.isEmpty()) {
        setErr(error, filesErr);
        return descriptor;
    }
    descriptor.memory = parseModelMemoryCard(root);

    static const QSet<QString> kKnownTaskKeys = {
        QStringLiteral("alias"),
        QStringLiteral("launch"),
        QStringLiteral("default"),
        QStringLiteral("defaultRank"),
        QStringLiteral("fullVisionBudget"),
        QStringLiteral("visionTokens"),
        QStringLiteral("wholePage"),
    };

    const QJsonObject roles = root.value(QStringLiteral("roles")).toObject();
    for (auto it = roles.constBegin(); it != roles.constEnd(); ++it) {
        const QJsonObject roleObj = it.value().toObject();
        ModelTaskBinding binding;
        binding.alias = roleObj.value(QStringLiteral("alias")).toString();
        binding.isDefault = roleObj.value(QStringLiteral("default")).toBool(false) || globalDefault;
        binding.defaultRank = roleObj.value(QStringLiteral("defaultRank")).toInt(0);
        binding.fullVisionBudget = roleObj.value(QStringLiteral("fullVisionBudget")).toBool(roleObj.value(QStringLiteral("wholePage")).toBool(false));
        binding.visionTokens = roleObj.value(QStringLiteral("visionTokens")).toInt(0);

        if (roleObj.contains(QStringLiteral("launch"))) {
            QString launchErr;
            binding.launch = LaunchProfile::parseParameters(roleObj.value(QStringLiteral("launch")).toArray(), launchErr, trDesc("Model profile"));
            if (!launchErr.isEmpty()) {
                setErr(error, launchErr);
                return descriptor;
            }
        }
        for (auto field = roleObj.constBegin(); field != roleObj.constEnd(); ++field) {
            if (!kKnownTaskKeys.contains(field.key()))
                binding.appFields.insert(field.key(), field.value());
        }
        descriptor.tasks.insert(it.key(), std::move(binding));
    }
    return descriptor;
}

}  // namespace gladllm
