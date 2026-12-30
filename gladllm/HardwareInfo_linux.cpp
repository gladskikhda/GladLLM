#include <dlfcn.h>

#include <algorithm>
#include <cstdint>

#include <QDir>
#include <QFile>

#include "gladllm/HardwareInfo.h"

namespace gladllm {

namespace {

struct NvmlMemory {
    std::uint64_t total;
    std::uint64_t free;
    std::uint64_t used;
};

QByteArray readTrimmed(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll().trimmed();
}

bool detectNvidiaNvml(QList<GpuAdapter> &adapters)
{
    void *lib = ::dlopen("libnvidia-ml.so.1", RTLD_LAZY);
    if (!lib)
        return false;

    using InitFn = int (*)();
    using ShutdownFn = int (*)();
    using DeviceCountFn = int (*)(unsigned int *);
    using DeviceHandleFn = int (*)(unsigned int, void **);
    using DeviceNameFn = int (*)(void *, char *, unsigned int);
    using DeviceMemFn = int (*)(void *, NvmlMemory *);

    const auto init = reinterpret_cast<InitFn>(::dlsym(lib, "nvmlInit_v2"));
    const auto shutdown = reinterpret_cast<ShutdownFn>(::dlsym(lib, "nvmlShutdown"));
    const auto countFn = reinterpret_cast<DeviceCountFn>(::dlsym(lib, "nvmlDeviceGetCount_v2"));
    const auto handleFn = reinterpret_cast<DeviceHandleFn>(::dlsym(lib, "nvmlDeviceGetHandleByIndex_v2"));
    const auto nameFn = reinterpret_cast<DeviceNameFn>(::dlsym(lib, "nvmlDeviceGetName"));
    const auto memFn = reinterpret_cast<DeviceMemFn>(::dlsym(lib, "nvmlDeviceGetMemoryInfo"));

    bool found = false;
    if (init && shutdown && countFn && handleFn && nameFn && memFn && init() == 0) {
        unsigned int count = 0;
        if (countFn(&count) == 0) {
            for (unsigned int i = 0; i < count; ++i) {
                void *dev = nullptr;
                if (handleFn(i, &dev) != 0 || !dev)
                    continue;
                NvmlMemory mem{};
                if (memFn(dev, &mem) != 0)
                    continue;
                char nameBuf[128] = {};
                nameFn(dev, nameBuf, sizeof(nameBuf));
                GpuAdapter entry;
                entry.name = nameBuf[0] ? QString::fromUtf8(nameBuf) : QStringLiteral("NVIDIA GPU %1").arg(i);
                entry.dedicatedBytes = static_cast<qint64>(mem.total);
                entry.vendorId = 0x10de;
                adapters.push_back(entry);
                found = true;
            }
        }
        shutdown();
    }
    ::dlclose(lib);
    return found;
}

void detectSysfsDrm(QList<GpuAdapter> &adapters, bool skipNvidia)
{
    const QDir drm(QStringLiteral("/sys/class/drm"));
    if (!drm.exists())
        return;

    const QStringList cards = drm.entryList({QStringLiteral("card*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &card : cards) {
        if (card.contains(QLatin1Char('-')))
            continue;
        const QString deviceDir = drm.filePath(card + QStringLiteral("/device"));
        const QByteArray vramBytes = readTrimmed(deviceDir + QStringLiteral("/mem_info_vram_total"));
        if (vramBytes.isEmpty())
            continue;
        bool ok = false;
        const qulonglong total = vramBytes.toULongLong(&ok);
        if (!ok || total == 0)
            continue;

        const QByteArray vendorText = readTrimmed(deviceDir + QStringLiteral("/vendor"));
        bool vendorOk = false;
        const uint vendorId = vendorText.toUInt(&vendorOk, 16);
        if (skipNvidia && vendorOk && vendorId == 0x10de)
            continue;

        const QByteArray productName = readTrimmed(deviceDir + QStringLiteral("/product_name"));
        GpuAdapter entry;
        entry.name = productName.isEmpty() ? card : QString::fromUtf8(productName);
        entry.dedicatedBytes = static_cast<qint64>(total);
        entry.vendorId = vendorOk ? vendorId : 0;
        adapters.push_back(entry);
    }
}

}  // namespace

QList<GpuAdapter> HardwareInfo::detectAdapters()
{
    QList<GpuAdapter> adapters;
    const bool hasNvidia = detectNvidiaNvml(adapters);
    detectSysfsDrm(adapters, hasNvidia);
    std::stable_sort(adapters.begin(), adapters.end(), [](const GpuAdapter &a, const GpuAdapter &b) { return a.dedicatedBytes > b.dedicatedBytes; });
    return adapters;
}

}  // namespace gladllm
