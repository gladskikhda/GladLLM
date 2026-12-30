#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>

#include "gladllm/LogDocumentSync.h"

class QTextDocument;

namespace gladllm {

class LlamaServerProcess;
class RuntimeSettings;

class RuntimeLog : public QObject
{
    Q_OBJECT

    Q_PROPERTY(int lineCount READ lineCount NOTIFY serverLogChanged FINAL)
    Q_PROPERTY(int journalLineCount READ journalLineCount NOTIFY serverLogChanged FINAL)

public:
    explicit RuntimeLog(RuntimeSettings &settings, QObject *parent = nullptr);

    Q_INVOKABLE QString serverLog() const;
    Q_INVOKABLE QString journalLog() const;
    Q_INVOKABLE QString combinedLog() const;
    int lineCount() const;
    int journalLineCount() const;

    Q_INVOKABLE QString serverLogPath() const;
    Q_INVOKABLE QString serverLogDir() const;
    Q_INVOKABLE void copyServerLog();
    Q_INVOKABLE void clearServerLog();
    Q_INVOKABLE void openServerLogFolder();
    Q_INVOKABLE void attachLogView(QTextDocument *doc);
    Q_INVOKABLE void attachJournalView(QTextDocument *doc);
    Q_INVOKABLE void setLogViewVisible(bool visible);

    void setServer(LlamaServerProcess *server);

signals:
    void serverLogChanged();

private:
    void flushToView();
    void flushJournalToView();

    static constexpr int kMaxLines = 2000;

    RuntimeSettings &m_settings;
    QPointer<LlamaServerProcess> m_server;
    QTimer m_flushTimer;
    QStringList m_lines;
    int m_pendingDropped = 0;
    int m_journalDropped = 0;
    bool m_viewVisible = false;
    LogDocumentSync m_sync;
    LogDocumentSync m_journalSync;
};

}  // namespace gladllm
