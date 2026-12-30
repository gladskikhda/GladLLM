#include "gladllm/RequestJournal.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

namespace gladllm {

namespace {

QString sizeText(int bytes)
{
    if (bytes <= 0)
        return QStringLiteral("0 B");
    if (bytes < 1024)
        return QString::number(bytes) + QStringLiteral(" B");
    if (bytes < 1024 * 1024)
        return QString::number(bytes / 1024.0, 'f', 1) + QStringLiteral(" KiB");
    return QString::number(bytes / (1024.0 * 1024.0), 'f', 1) + QStringLiteral(" MiB");
}

QString errorTextFromDoc(const QJsonDocument &doc)
{
    if (!doc.isObject())
        return QString();
    const QJsonValue error = doc.object().value(QStringLiteral("error"));
    if (error.isObject())
        return error.toObject().value(QStringLiteral("message")).toString();
    if (error.isString())
        return error.toString();
    return QString();
}

QString truncateExcerpt(QString text)
{
    if (text.size() > RequestJournal::kExcerptLimit)
        text = text.left(RequestJournal::kExcerptLimit) + QStringLiteral("…");
    return text;
}

}  // namespace

RequestJournal &RequestJournal::instance()
{
    static RequestJournal *const journal = new RequestJournal();
    return *journal;
}

void RequestJournal::record(const Record &record)
{
    Record capped = record;
    capped.excerpt = truncateExcerpt(capped.excerpt);
    {
        QMutexLocker locker(&m_mutex);
        m_records.append(std::move(capped));
        while (m_records.size() > kMaxRecords) {
            // format() is the only source of the line count: the mirror of
            // the journal must drop exactly the lines the record occupied.
            m_droppedLines += format(m_records.first()).size();
            m_records.removeFirst();
        }
    }
    emit changed();
}

QStringList RequestJournal::lines() const
{
    QMutexLocker locker(&m_mutex);
    QStringList out;
    for (const Record &record : m_records)
        out += format(record);
    return out;
}

int RequestJournal::count() const
{
    QMutexLocker locker(&m_mutex);
    return m_records.size();
}

int RequestJournal::droppedLines() const
{
    QMutexLocker locker(&m_mutex);
    return m_droppedLines;
}

void RequestJournal::clear()
{
    {
        QMutexLocker locker(&m_mutex);
        m_records.clear();
        m_droppedLines = 0;
    }
    emit changed();
}

QString RequestJournal::excerptOf(const QByteArray &body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const QJsonArray choices = doc.object().value(QStringLiteral("choices")).toArray();
        if (!choices.isEmpty()) {
            const QJsonObject choice = choices.first().toObject();
            const QString content = choice.value(QStringLiteral("message")).toObject().value(QStringLiteral("content")).toString();
            if (!content.isEmpty())
                return truncateExcerpt(content);
            const QString text = choice.value(QStringLiteral("text")).toString();
            if (!text.isEmpty())
                return truncateExcerpt(text);
        }
        const QString error = errorTextFromDoc(doc);
        if (!error.isEmpty())
            return truncateExcerpt(error);
    }
    return truncateExcerpt(QString::fromUtf8(body.left(kExcerptLimit * 4)).simplified());
}

QStringList RequestJournal::format(const Record &record)
{
    QStringList out;
    out.append(record.at.toString(QStringLiteral("HH:mm:ss.zzz")) + QStringLiteral("  POST ") + record.endpoint);
    QString meta = QStringLiteral("request ") + sizeText(record.requestBytes);
    if (!record.model.isEmpty())
        meta += QStringLiteral(" · model ") + record.model;
    if (record.status > 0)
        meta += QStringLiteral(" · HTTP ") + QString::number(record.status);
    meta += QStringLiteral(" · reply ") + sizeText(record.responseBytes);
    meta += QStringLiteral(" · ") + QString::number(record.durationMs / 1000.0, 'f', 1) + QStringLiteral(" s");
    out.append(QStringLiteral("    ") + meta);
    if (!record.error.isEmpty())
        out.append(QStringLiteral("    error: ") + record.error);
    if (!record.excerpt.isEmpty()) {
        QString excerpt = record.excerpt;
        if (excerpt.size() > kExcerptLimit)
            excerpt = excerpt.left(kExcerptLimit) + QStringLiteral("…");
        excerpt.replace(QLatin1Char('\n'), QStringLiteral(" "));
        out.append(QStringLiteral("    reply: ") + excerpt);
    }
    // One record occupies one block of the mirror: a line break inside the
    // text would make the mirror count a line the journal never held.
    for (QString &line : out) {
        line.replace(QLatin1Char('\r'), QLatin1Char(' '));
        line.replace(QLatin1Char('\n'), QLatin1Char(' '));
    }
    return out;
}

}  // namespace gladllm
