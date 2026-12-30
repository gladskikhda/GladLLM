#include "gladllm/OpenAiStream.h"

#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPromise>

#include <memory>
#include <utility>

#include "gladllm/LlamaClient.h"
#include "gladllm/ThinkTagFilter.h"

namespace gladllm {

OpenAiStreamChunk parseOpenAiStreamChunk(const QByteArray &sseData)
{
    OpenAiStreamChunk out;
    const QJsonDocument doc = QJsonDocument::fromJson(sseData);
    if (!doc.isObject())
        return out;
    const QJsonObject root = doc.object();

    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (!choices.isEmpty()) {
        const QJsonObject choice = choices.first().toObject();
        const QJsonValue finishVal = choice.value(QStringLiteral("finish_reason"));
        if (finishVal.isString())
            out.finishReason = finishVal.toString();

        const QJsonObject delta = choice.value(QStringLiteral("delta")).toObject();
        if (!delta.isEmpty()) {
            out.content = delta.value(QStringLiteral("content")).toString();
            const QString reasoningContent = delta.value(QStringLiteral("reasoning_content")).toString();
            out.reasoning = !reasoningContent.isEmpty() ? reasoningContent : delta.value(QStringLiteral("reasoning")).toString();
        } else {
            out.content = choice.value(QStringLiteral("text")).toString();
        }
    }

    const QJsonObject usage = root.value(QStringLiteral("usage")).toObject();
    if (!usage.isEmpty()) {
        out.hasUsage = true;
        out.promptTokens = usage.value(QStringLiteral("prompt_tokens")).toInt();
        out.completionTokens = usage.value(QStringLiteral("completion_tokens")).toInt();
        out.totalTokens = usage.value(QStringLiteral("total_tokens")).toInt();
    }
    return out;
}

QFuture<OpenAiStreamResult> streamOpenAiCompletion(LlamaClient &client,
                                                   const ConnectionConfig &config,
                                                   const QByteArray &body,
                                                   std::function<void(const QString &)> onDelta,
                                                   const OpenAiStreamOptions &options,
                                                   std::function<void(const QString &)> onReasoning)
{
    struct Context {
        ThinkTagFilter filter;
        OpenAiStreamOptions options;
        std::function<void(const QString &)> onDelta;
        std::function<void(const QString &)> onReasoning;
        QString text;
        QString reasoning;
        QString finishReason;
        bool emittedContent = false;

        explicit Context(const OpenAiStreamOptions &opts, std::function<void(const QString &)> deltaCb, std::function<void(const QString &)> reasoningCb)
            : filter(opts.openThinkTag, opts.closeThinkTag), options(opts), onDelta(std::move(deltaCb)), onReasoning(std::move(reasoningCb))
        {
        }

        void emitVisible(QString visible)
        {
            if (options.trimLeadingWhitespace && !emittedContent) {
                qsizetype firstNonSpace = 0;
                while (firstNonSpace < visible.size() && visible.at(firstNonSpace).isSpace())
                    ++firstNonSpace;
                if (firstNonSpace > 0)
                    visible.remove(0, firstNonSpace);
            }
            if (visible.isEmpty())
                return;
            emittedContent = true;
            text += visible;
            if (onDelta)
                onDelta(visible);
        }

        void emitReasoning(const QString &chunk)
        {
            if (chunk.isEmpty())
                return;
            reasoning += chunk;
            if (onReasoning)
                onReasoning(chunk);
        }
    };

    auto context = std::make_shared<Context>(options, std::move(onDelta), std::move(onReasoning));
    auto promise = std::make_shared<QPromise<OpenAiStreamResult>>();
    promise->start();
    QFuture<OpenAiStreamResult> future = promise->future();

    const QUrl url = LlamaClient::endpointUrl(config.baseUrl, options.endpointPath);
    QFuture<HttpResponse> httpFuture = client.postJsonStream(url, body, config.apiKey, config.modelId, config.connectionTimeoutMs, config.responseTimeoutMs, [context](const QByteArray &dataPayload) {
        const OpenAiStreamChunk chunk = parseOpenAiStreamChunk(dataPayload);
        if (!chunk.finishReason.isEmpty())
            context->finishReason = chunk.finishReason;
        if (!chunk.reasoning.isEmpty())
            context->emitReasoning(chunk.reasoning);
        if (!chunk.content.isEmpty()) {
            if (context->options.stripThinkTags) {
                const ThinkTagFilter::Output filtered = context->filter.feed(chunk.content);
                context->emitReasoning(filtered.thinking);
                context->emitVisible(filtered.visible);
            } else {
                context->emitVisible(chunk.content);
            }
        }
    });

    auto *watcher = new QFutureWatcher<HttpResponse>();
    QObject::connect(watcher, &QFutureWatcher<HttpResponse>::finished, watcher, [watcher, promise, context]() {
        const bool hasResponse = watcher->future().resultCount() > 0;
        const HttpResponse response = hasResponse ? watcher->result() : HttpResponse{};
        OpenAiStreamResult result;
        result.httpStatus = response.httpStatus;
        result.timedOut = response.timedOut;
        result.canceled = !hasResponse || response.canceled;
        result.finishReason = std::move(context->finishReason);

        if (hasResponse && response.success) {
            if (context->options.stripThinkTags) {
                const ThinkTagFilter::Output flushed = context->filter.flush();
                context->emitReasoning(flushed.thinking);
                context->emitVisible(flushed.visible);
            }
            result.ok = true;
        } else {
            result.ok = false;
            result.error = hasResponse ? response.error : QStringLiteral("Request cancelled");
        }
        result.text = std::move(context->text);
        result.reasoning = std::move(context->reasoning);
        promise->addResult(std::move(result));
        promise->finish();
        watcher->deleteLater();
    });
    watcher->setFuture(httpFuture);
    return future;
}

}  // namespace gladllm
