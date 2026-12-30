#include "gladllm/MemoryEstimateReport.h"

#include "gladllm/ByteSize.h"
#include "gladllm/HardwareInfo.h"

namespace gladllm {

QVariantMap buildMemoryEstimateReport(const ModelMemoryShape &shape, const ModelMemoryBudget &budget, bool valid, const QString &error, bool cpuOffload, double memoryBudgetFactor)
{
    QVariantMap out;
    const ModelMemoryEstimate e = estimateMemory(shape, budget);

    out.insert(QStringLiteral("modelBytes"), e.modelBytes);
    out.insert(QStringLiteral("mmprojBytes"), e.mmprojBytes);
    out.insert(QStringLiteral("draftBytes"), e.draftBytes);
    out.insert(QStringLiteral("draftContextBytes"), e.draftContextBytes);
    out.insert(QStringLiteral("kvCacheBytes"), e.kvCacheBytes);
    out.insert(QStringLiteral("computeBufferBytes"), e.computeBufferBytes);
    out.insert(QStringLiteral("visionBufferBytes"), e.visionBufferBytes);
    out.insert(QStringLiteral("overheadBytes"), e.overheadBytes);
    out.insert(QStringLiteral("totalBytes"), e.totalBytes);
    out.insert(QStringLiteral("requiredVramBytes"), e.requiredVramBytes);
    out.insert(QStringLiteral("systemRamBytes"), e.systemRamBytes);
    out.insert(QStringLiteral("valid"), valid);
    out.insert(QStringLiteral("error"), error);
    out.insert(QStringLiteral("nLayer"), e.nLayer);
    out.insert(QStringLiteral("nKvLayer"), e.nKvLayer);
    out.insert(QStringLiteral("nKvHead"), e.nKvHead);
    out.insert(QStringLiteral("headDim"), e.headDim);
    out.insert(QStringLiteral("overBudget"), valid && e.systemRamBytes > 0 && e.requiredVramBytes > static_cast<qint64>(e.systemRamBytes * memoryBudgetFactor));

    const HardwareReport hardware = HardwareInfo::detect();
    out.insert(QStringLiteral("vramBytes"), hardware.primaryGpuMemoryBytes());
    out.insert(QStringLiteral("vramBudgetBytes"), hardware.memoryBudgetBytes());
    out.insert(QStringLiteral("overVramBudget"), valid && hardware.primaryGpuMemoryBytes() > 0 && e.requiredVramBytes > hardware.primaryGpuMemoryBytes());
    out.insert(QStringLiteral("totalLabel"), formatBytes(e.totalBytes));
    out.insert(QStringLiteral("requiredLabel"), formatBytes(e.requiredVramBytes));
    out.insert(QStringLiteral("draftLabel"), formatBytes(e.draftBytes + e.draftContextBytes));
    out.insert(QStringLiteral("modelLabel"), formatBytes(e.modelBytes));
    out.insert(QStringLiteral("mmprojLabel"), formatBytes(e.mmprojBytes));
    out.insert(QStringLiteral("kvLabel"), formatBytes(e.kvCacheBytes));
    out.insert(QStringLiteral("computeLabel"), formatBytes(e.computeBufferBytes));
    out.insert(QStringLiteral("visionLabel"), formatBytes(e.visionBufferBytes));
    out.insert(QStringLiteral("overheadLabel"), formatBytes(e.overheadBytes));
    out.insert(QStringLiteral("vramLabel"), formatBytes(hardware.primaryGpuMemoryBytes()));

    out.insert(QStringLiteral("cpuOffload"), cpuOffload);
    const qint64 vramBudget = hardware.primaryGpuMemoryBytes() > 0 ? hardware.memoryBudgetBytes() : 0;
    const MemorySplit s = splitForVramBudget(e, vramBudget);
    out.insert(QStringLiteral("splitInVramLabel"), cpuOffload ? (s.weightsInVramBytes > 0 ? formatBytes(s.weightsInVramBytes) : QStringLiteral("0 B")) : QString());
    out.insert(QStringLiteral("splitInRamLabel"), cpuOffload ? formatBytes(s.weightsInRamBytes) : QString());
    out.insert(QStringLiteral("vramFloorLabel"), cpuOffload ? formatBytes(e.vramFloorBytes) : QString());
    out.insert(QStringLiteral("requiredRamLabel"), cpuOffload ? formatBytes(ramFloorLabelBytes(e.requiredRamBytes)) : QString());
    out.insert(QStringLiteral("ramLabel"), formatBytes(e.systemRamBytes));
    out.insert(QStringLiteral("overRamBudget"), cpuOffload && valid && e.systemRamBytes > 0 && e.requiredRamBytes > e.systemRamBytes);
    return out;
}

}  // namespace gladllm
