#pragma once

#include <QString>
#include <QStringView>

namespace gladllm {

class ThinkTagFilter
{
public:
    struct Output {
        QString visible;
        QString thinking;
    };

    explicit ThinkTagFilter(QString openTag = QStringLiteral("<think>"), QString closeTag = QStringLiteral("</think>"));

    Output feed(QStringView chunk);
    Output flush();

    bool inThinking() const { return m_inThinking; }
    void reset();

private:
    qsizetype partialMatchLength(QStringView text, const QString &tag) const;

    QString m_openTag;
    QString m_closeTag;
    QString m_buffer;
    bool m_inThinking = false;
};

}  // namespace gladllm
