#pragma once

#include <memory>

class QLocale;
class QObject;
class QTranslator;

void gladllmInitResources();

namespace gladllm {

std::unique_ptr<QTranslator> createTranslator(const QLocale &locale, QObject *parent = nullptr);

}  // namespace gladllm
