#include <QtTest>

#include "gladllm/ThinkTagFilter.h"

using gladllm::ThinkTagFilter;

class TestThinkTagFilter : public QObject
{
    Q_OBJECT

private slots:
    void wholeStringWithThinkBlock();
    void singleCharStreamingAcrossBoundaries();
    void falseAlarmPrefixesAndMultipleBlocks();
    void unclosedTagFlushesToThinkingAndResetClearsState();
};

void TestThinkTagFilter::wholeStringWithThinkBlock()
{
    ThinkTagFilter filter;
    const ThinkTagFilter::Output out = filter.feed(QStringLiteral("Hello <think>secret reasoning</think>world!"));
    const ThinkTagFilter::Output tail = filter.flush();
    QCOMPARE(out.visible + tail.visible, QStringLiteral("Hello world!"));
    QCOMPARE(out.thinking + tail.thinking, QStringLiteral("secret reasoning"));
    QVERIFY(!filter.inThinking());
}

void TestThinkTagFilter::singleCharStreamingAcrossBoundaries()
{
    ThinkTagFilter filter;
    const QString input = QStringLiteral("A<think>step 1\nstep 2</think>B");
    QString visible;
    QString thinking;
    for (const QChar ch : input) {
        const ThinkTagFilter::Output out = filter.feed(QStringView(&ch, 1));
        visible += out.visible;
        thinking += out.thinking;
    }
    const ThinkTagFilter::Output tail = filter.flush();
    visible += tail.visible;
    thinking += tail.thinking;
    QCOMPARE(visible, QStringLiteral("AB"));
    QCOMPARE(thinking, QStringLiteral("step 1\nstep 2"));
}

void TestThinkTagFilter::falseAlarmPrefixesAndMultipleBlocks()
{
    ThinkTagFilter filter;
    ThinkTagFilter::Output o1 = filter.feed(QStringLiteral("x <th"));
    QCOMPARE(o1.visible, QStringLiteral("x "));
    ThinkTagFilter::Output o2 = filter.feed(QStringLiteral("ere <think>one</think> mid <think>two</think> <t"));
    ThinkTagFilter::Output tail = filter.flush();
    QCOMPARE(o1.visible + o2.visible + tail.visible, QStringLiteral("x <there  mid  <t"));
    QCOMPARE(o1.thinking + o2.thinking + tail.thinking, QStringLiteral("onetwo"));
}

void TestThinkTagFilter::unclosedTagFlushesToThinkingAndResetClearsState()
{
    ThinkTagFilter filter;
    const ThinkTagFilter::Output out = filter.feed(QStringLiteral("<think>unfinished"));
    QVERIFY(filter.inThinking());
    const ThinkTagFilter::Output tail = filter.flush();
    QCOMPARE(out.thinking + tail.thinking, QStringLiteral("unfinished"));
    QVERIFY((out.visible + tail.visible).isEmpty());

    filter.reset();
    QVERIFY(!filter.inThinking());
    const ThinkTagFilter::Output after = filter.feed(QStringLiteral("plain"));
    const ThinkTagFilter::Output afterTail = filter.flush();
    QCOMPARE(after.visible + afterTail.visible, QStringLiteral("plain"));
}

QTEST_GUILESS_MAIN(TestThinkTagFilter)
#include "test_think_tag_filter.moc"
