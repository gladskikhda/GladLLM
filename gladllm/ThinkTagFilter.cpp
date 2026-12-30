#include "gladllm/ThinkTagFilter.h"

#include <algorithm>
#include <utility>

namespace gladllm {

ThinkTagFilter::ThinkTagFilter(QString openTag, QString closeTag) : m_openTag(std::move(openTag)), m_closeTag(std::move(closeTag)) {}

qsizetype ThinkTagFilter::partialMatchLength(QStringView text, const QString &tag) const
{
    if (tag.isEmpty())
        return 0;
    const qsizetype maxLen = std::min(text.size(), tag.size() - 1);
    for (qsizetype len = maxLen; len > 0; --len) {
        if (text.endsWith(QStringView(tag).left(len)))
            return len;
    }
    return 0;
}

ThinkTagFilter::Output ThinkTagFilter::feed(QStringView chunk)
{
    Output out;
    if (chunk.isEmpty())
        return out;

    m_buffer.append(chunk);
    if (m_openTag.isEmpty() || m_closeTag.isEmpty()) {
        out.visible = std::move(m_buffer);
        m_buffer.clear();
        return out;
    }

    while (!m_buffer.isEmpty()) {
        const QString &tag = m_inThinking ? m_closeTag : m_openTag;
        const qsizetype idx = m_buffer.indexOf(tag);
        if (idx >= 0) {
            if (idx > 0) {
                if (m_inThinking)
                    out.thinking.append(QStringView(m_buffer).left(idx));
                else
                    out.visible.append(QStringView(m_buffer).left(idx));
            }
            m_buffer.remove(0, idx + tag.size());
            m_inThinking = !m_inThinking;
            continue;
        }

        const qsizetype keep = partialMatchLength(m_buffer, tag);
        const qsizetype emitLen = m_buffer.size() - keep;
        if (emitLen > 0) {
            if (m_inThinking)
                out.thinking.append(QStringView(m_buffer).left(emitLen));
            else
                out.visible.append(QStringView(m_buffer).left(emitLen));
            m_buffer.remove(0, emitLen);
        }
        break;
    }
    return out;
}

ThinkTagFilter::Output ThinkTagFilter::flush()
{
    Output out;
    if (m_buffer.isEmpty())
        return out;
    if (m_inThinking)
        out.thinking = std::move(m_buffer);
    else
        out.visible = std::move(m_buffer);
    m_buffer.clear();
    return out;
}

void ThinkTagFilter::reset()
{
    m_buffer.clear();
    m_inThinking = false;
}

}  // namespace gladllm
