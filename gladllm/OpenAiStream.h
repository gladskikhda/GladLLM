#pragma once

#include <QByteArray>
#include <QFuture>
#include <QString>

#include <functional>

#include "gladllm/ConnectionConfig.h"

namespace gladllm {

class LlamaClient;

struct OpenAiStreamChunk {
    QString content;
    QString reasoning;
    QString finishReason;
    bool hasUsage = false;
    int promptTokens = 0;
    int completionTokens = 0;
    int totalTokens = 0;
};

struct OpenAiStreamOptions {
    bool stripThinkTags = true;
    bool trimLeadingWhitespace = false;
    QString openThinkTag = QStringLiteral("<think>");
    QString closeThinkTag = QStringLiteral("</think>");
    QString endpointPath = QStringLiteral("/v1/chat/completions");
};

struct OpenAiStreamResult {
    bool ok = false;
    bool canceled = false;
    bool timedOut = false;
    int httpStatus = 0;
    QString text;
    QString reasoning;
    QString finishReason;
    QString error;
};

OpenAiStreamChunk parseOpenAiStreamChunk(const QByteArray &sseData);

QFuture<OpenAiStreamResult> streamOpenAiCompletion(LlamaClient &client,
                                                   const ConnectionConfig &config,
                                                   const QByteArray &body,
                                                   std::function<void(const QString &)> onDelta,
                                                   const OpenAiStreamOptions &options = {},
                                                   std::function<void(const QString &)> onReasoning = {});

}  // namespace gladllm
