#include "gladllm/ModuleResources.h"

#include <QLocale>
#include <QString>
#include <QtGlobal>
#include <QTranslator>

#include <mutex>

void gladllmInitResources()
{
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    static bool initialized = false;
    if (initialized)
        return;
    initialized = true;
    Q_INIT_RESOURCE(gladllm_launch);
#ifdef GLADLLM_HAVE_TRANSLATIONS
    Q_INIT_RESOURCE(gladllm_translations);
#endif
}

namespace gladllm {

std::unique_ptr<QTranslator> createTranslator(const QLocale &locale, QObject *parent)
{
    gladllmInitResources();
#ifndef GLADLLM_HAVE_TRANSLATIONS
    Q_UNUSED(locale);
    Q_UNUSED(parent);
    return nullptr;
#else
    if (locale.language() == QLocale::English)
        return nullptr;

    const QString lang = locale.name().section(QLatin1Char('_'), 0, 0);
    if (lang.isEmpty())
        return nullptr;

    auto translator = std::make_unique<QTranslator>(parent);
    if (!translator->load(QStringLiteral(":/gladllm/i18n/gladllm_%1.qm").arg(lang)))
        return nullptr;
    return translator;
#endif
}

}  // namespace gladllm
