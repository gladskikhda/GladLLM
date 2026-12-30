#include "gladllm/ModelInstallTransaction.h"
#include <QCoreApplication>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QRegularExpression>
#include <QSet>
#include <QtConcurrent>

#include <algorithm>
#include <utility>

#include "gladllm/ByteSize.h"
#include "gladllm/DownloadGroup.h"
#include "gladllm/DownloadManager.h"
#include "gladllm/FileDigest.h"
#include "gladllm/HostInfo.h"
#include "gladllm/HttpClient.h"
#include "gladllm/InstalledState.h"
#include "gladllm/InstallTransaction.h"
#include "gladllm/KnownModels.h"
#include "gladllm/RuntimePaths.h"
#include "gladllm/RuntimeSettings.h"
#include "gladllm/TaskRegistry.h"

namespace gladllm {

QString ModelInstallTransaction::repoDirName(const QString &repo)
{
    QStringList parts;
    static const QRegularExpression hostile(QStringLiteral("[^A-Za-z0-9._-]"));
    for (const QString &seg : repo.split(QLatin1Char('/'))) {
        QString s = seg.trimmed();
        if (s.isEmpty() || s == QLatin1String(".") || s == QLatin1String(".."))
            continue;
        s.replace(QLatin1Char('\\'), QStringLiteral("_"));
        s.replace(hostile, QStringLiteral("_"));
        if (!s.isEmpty())
            parts.append(s);
    }
    if (parts.isEmpty())
        return QStringLiteral("model");
    return parts.join(QStringLiteral("__"));
}

void ModelInstallTransaction::selectModelFiles(const QList<HfFile> &tree, const QString &prefer, const QString &preferMmproj, QStringList *modelPaths, QString &mmprojRel)
{
    modelPaths->clear();
    mmprojRel.clear();

    QStringList singles;  // repo-relative paths
    struct SplitGroup {
        QStringList paths;
        QSet<int> seenIndices;
        qint64 totalSize = 0;
    };
    QHash<QString, SplitGroup> groups;  // key -> split set
    QStringList projectors;
    QHash<QString, qint64> sizeByPath;

    for (const HfFile &f : tree) {
        if (f.isDir)
            continue;
        const ModelFileKind kind = ModelCatalog::fileKind(f.name);
        if (kind == ModelFileKind::NotModel || kind == ModelFileKind::Draft)
            continue;
        if (kind == ModelFileKind::Vision) {
            projectors.append(f.path);
            continue;
        }
        sizeByPath.insert(f.path, f.size);
        QString base;
        int idx = 0, cnt = 0;
        if (ModelCatalog::splitMultiPart(f.name, &base, &idx, &cnt)) {
            if (cnt <= 0 || idx < 1 || idx > cnt)
                continue;
            const QString key = base + QStringLiteral("::") + QString::number(cnt);
            SplitGroup &g = groups[key];
            if (g.seenIndices.contains(idx))
                continue;
            g.seenIndices.insert(idx);
            g.paths.append(f.path);
            g.totalSize += f.size;
        } else {
            singles.append(f.path);
        }
    }
    for (auto it = groups.begin(); it != groups.end();) {
        const int expected = it.key().section(QStringLiteral("::"), -1).toInt();
        if (it.value().seenIndices.size() != expected) {
            it = groups.erase(it);
            continue;
        }
        std::sort(it.value().paths.begin(), it.value().paths.end(), &ModelCatalog::splitAscending);
        ++it;
    }

    if (mmprojRel.isEmpty()) {
        for (const QString &p : projectors) {
            if (!preferMmproj.isEmpty() && ModelCatalog::leafName(p) == preferMmproj) {
                mmprojRel = p;
                break;
            }
        }
        if (mmprojRel.isEmpty() && !projectors.isEmpty())
            mmprojRel = projectors.first();
    }

    if (!prefer.isEmpty()) {
        QString base;
        int idx = 0, cnt = 0;
        if (ModelCatalog::splitMultiPart(prefer, &base, &idx, &cnt)) {
            const QString key = base + QStringLiteral("::") + QString::number(cnt);
            if (groups.contains(key))
                *modelPaths = groups.value(key).paths;
        } else {
            for (const QString &p : singles) {
                if (ModelCatalog::leafName(p) == prefer) {
                    *modelPaths = {p};
                    break;
                }
            }
        }
        if (!modelPaths->isEmpty())
            return;
    }

    QString largestSingle;
    qint64 largestSize = -1;
    for (const QString &p : singles) {
        const qint64 sz = sizeByPath.value(p);
        if (sz > largestSize) {
            largestSize = sz;
            largestSingle = p;
        }
    }

    QString largestGroup;
    qint64 groupBest = -1;
    for (auto it = groups.constBegin(); it != groups.constEnd(); ++it) {
        if (it.value().totalSize > groupBest || (it.value().totalSize == groupBest && it.key() < largestGroup)) {
            groupBest = it.value().totalSize;
            largestGroup = it.key();
        }
    }

    if (largestSingle.isEmpty() && largestGroup.isEmpty())
        return;

    if (groupBest > largestSize)
        *modelPaths = groups.value(largestGroup).paths;
    else
        *modelPaths = {largestSingle};
}

ModelInstallTransaction::ModelInstallTransaction(RuntimeSettings &settings, InstalledState &state, const KnownModels &models, const TaskRegistry &tasks, QObject *parent)
    : QObject(parent), m_settings(settings), m_installState(state), m_models(models), m_tasks(tasks), m_downloads(new DownloadManager(this)), m_pendingRole(tasks.defaultTask())
{
    m_group = new DownloadGroup(m_downloads, this);
    connect(m_group, &DownloadGroup::progressChanged, this, [this]() {
        setProgress(m_group->progress());
        if (m_state == State::Downloading)
            setStatusMessage(downloadingStatusMessage());
    });
    connect(m_group, &DownloadGroup::allFinished, this, [this](bool) { maybeFinishDownloads(); });
}

void ModelInstallTransaction::setSecretProvider(const SecretProvider &provider)
{
    m_secretProvider = provider;
}

void ModelInstallTransaction::setHubBaseUrl(const QUrl &baseUrl)
{
    m_hubBaseUrl = baseUrl;
    const bool loopbackHttp = baseUrl.isValid() && baseUrl.scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) == 0 && HttpClient::isAllowedUrl(baseUrl, true);
    m_downloads->setAllowLoopbackHttp(loopbackHttp);
}

void ModelInstallTransaction::setRetryDelaysMs(const QList<int> &delaysMs)
{
    m_downloads->setRetryDelaysMs(delaysMs);
}

namespace {

bool isSecretBlocked(SecretStatus status)
{
    return status == SecretStatus::Refused || status == SecretStatus::Failed || status == SecretStatus::Unavailable;
}

}  // namespace

SecretValue ModelInstallTransaction::readHubToken() const
{
    if (!m_secretProvider)
        return SecretValue{{}, {}, SecretStatus::NotFound};
    return m_secretProvider(SecretKind::ModelHubToken, QString());
}

ModelInstallTransaction::~ModelInstallTransaction()
{
    shutdown();
}

void ModelInstallTransaction::shutdown()
{
    ++m_prepareGeneration;
    ++m_downloadGeneration;
    if (m_downloads)
        m_downloads->cancelAll(true);
    if (m_staging) {
        m_staging->setKeepOnDestruct(false);
        m_staging.reset();
    }
    cleanupSessionStaging();
    setCanResume(false);
    releaseInstallLock();
    if (m_installState.installLock().tryLock(0)) {
        InstallTransaction::cleanupStaging(m_installState.paths(), false);
        m_installState.installLock().unlock();
    }
}

void ModelInstallTransaction::cleanupSessionStaging()
{
    for (const QString &dir : std::as_const(m_sessionStagingDirs)) {
        if (!dir.isEmpty() && QFileInfo::exists(dir))
            QDir(dir).removeRecursively();
    }
    m_sessionStagingDirs.clear();
}

void ModelInstallTransaction::setState(State next)
{
    if (m_state == next)
        return;
    m_state = next;
    emit stateChanged(static_cast<int>(next));
}

void ModelInstallTransaction::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit busyChanged(busy);
}

void ModelInstallTransaction::setCanResume(bool canResume)
{
    if (m_canResume == canResume)
        return;
    m_canResume = canResume;
    emit canResumeChanged(canResume);
}

void ModelInstallTransaction::setProgress(double p)
{
    if (qFuzzyCompare(m_progress, p) || p < 0.0 || p > 1.0)
        return;
    m_progress = p;
    emit progressChanged(p);
}

void ModelInstallTransaction::setStatusMessage(const QString &msg)
{
    if (m_statusMessage == msg)
        return;
    m_statusMessage = msg;
    emit statusMessageChanged(msg);
}

QString ModelInstallTransaction::downloadingStatusMessage() const
{
    const qint64 total = m_group ? m_group->totalBytes() : 0;
    if (total > 0)
        return tr("Downloading %1 … (%2 / %3)").arg(m_pending.title, formatBytes(m_group->receivedBytes()), formatBytes(total));
    return tr("Downloading %1 …").arg(m_pending.title);
}

void ModelInstallTransaction::retranslate()
{
    switch (m_state) {
    case State::Downloading:
        setStatusMessage(downloadingStatusMessage());
        break;
    case State::ReadyToDownload:
        setStatusMessage(tr("Ready: %1 (%2)").arg(m_pending.title, m_pending.repo));
        break;
    case State::Idle:
    case State::Fetching:
    case State::Error:
        break;
    }
}

void ModelInstallTransaction::prepare(const ModelPreset &preset, const QString &role)
{
    if (m_busy)
        return;
    m_pendingRole = role.isEmpty() ? QString() : m_tasks.canonical(role);
    beginPrepare(preset);
}

void ModelInstallTransaction::beginPrepare(const ModelPreset &preset)
{
    setCanResume(false);
    setBusy(true);
    setState(State::Fetching);
    setStatusMessage(tr("Looking up %1 …").arg(preset.repo));

    const QString repo = preset.repo;
    const QString pin = preset.revision;
    const QString prefer = preset.model;
    const QString preferMmproj = preset.mmproj;

    const SecretProvider secretProvider = m_secretProvider;
    const QString modelsDir = m_installState.paths().modelsDir();
    const QUrl hubBaseUrl = m_hubBaseUrl;
    const QString modelId = preset.modelId.isEmpty() ? m_models.idForRepo(repo) : preset.modelId;
    const ModelTaskBinding *binding = m_models.binding(modelId, m_pendingRole);
    const QJsonObject appFields = binding ? binding->appFields : QJsonObject();

    QFuture<std::pair<InstallPlan, QString>> future =
        QtConcurrent::run([modelId, repo, pin, prefer, preferMmproj, preset, appFields, secretProvider, modelsDir, hubBaseUrl]() -> std::pair<InstallPlan, QString> {
            QString token;
            if (secretProvider) {
                const SecretValue secret = secretProvider(SecretKind::ModelHubToken, QString());
                if (isSecretBlocked(secret.status)) {
                    return {InstallPlan{},
                            secret.error.isEmpty() ? QCoreApplication::translate("gladllm::ModelInstallTransaction", "The system secret store did not give the Hugging Face token") : secret.error};
                }
                if (secret.status == SecretStatus::Ok)
                    token = secret.value;
            }
            QString err;
            QByteArray auth;
            if (!token.isEmpty())
                auth = QStringLiteral("Bearer %1").arg(token).toUtf8();
            QString rev;
            if (!pin.isEmpty()) {
                rev = pin;
            } else {
                rev = ModelCatalog::fetchHeadSha(nullptr, repo, err, auth, ModelCatalog::kRequestTimeoutMs, hubBaseUrl);
                if (rev.isEmpty())
                    return {InstallPlan{}, err.isEmpty() ? QCoreApplication::translate("gladllm::ModelInstallTransaction", "Could not resolve repository %1").arg(repo) : err};
            }
            const QList<HfFile> tree = ModelCatalog::fetchTree(nullptr, repo, rev, err, auth, ModelCatalog::kRequestTimeoutMs, hubBaseUrl);
            if (tree.isEmpty())
                return {InstallPlan{}, err.isEmpty() ? QCoreApplication::translate("gladllm::ModelInstallTransaction", "No files found in %1").arg(repo) : err};

            QStringList modelNames;
            QString mmprojRel;
            selectModelFiles(tree, prefer, preferMmproj, &modelNames, mmprojRel);
            if (modelNames.isEmpty())
                return {InstallPlan{}, QCoreApplication::translate("gladllm::ModelInstallTransaction", "No usable model file found in %1").arg(repo)};

            QString mtpRel;
            QString mtpRepo;
            QString mtpRevision;
            QList<HfFile> mtpTree;
            if (!preset.mtp.isEmpty()) {
                mtpRepo = preset.mtpRepo.isEmpty() ? repo : preset.mtpRepo;
                if (!preset.mtpRevision.isEmpty()) {
                    mtpRevision = preset.mtpRevision;
                } else if (mtpRepo == repo) {
                    mtpRevision = rev;
                } else {
                    mtpRevision = ModelCatalog::fetchHeadSha(nullptr, mtpRepo, err, auth, ModelCatalog::kRequestTimeoutMs, hubBaseUrl);
                    if (mtpRevision.isEmpty())
                        return {InstallPlan{}, err.isEmpty() ? QCoreApplication::translate("gladllm::ModelInstallTransaction", "Could not resolve repository %1").arg(mtpRepo) : err};
                }
                mtpTree = mtpRepo == repo ? tree : ModelCatalog::fetchTree(nullptr, mtpRepo, mtpRevision, err, auth, ModelCatalog::kRequestTimeoutMs, hubBaseUrl);
                if (mtpTree.isEmpty())
                    return {InstallPlan{}, err.isEmpty() ? QCoreApplication::translate("gladllm::ModelInstallTransaction", "No files found in %1").arg(mtpRepo) : err};
                const QString wantLeaf = ModelCatalog::leafName(preset.mtp);
                for (const HfFile &f : mtpTree) {
                    if (!f.isDir && ModelCatalog::leafName(f.path) == wantLeaf) {
                        mtpRel = f.path;
                        break;
                    }
                }
                if (mtpRel.isEmpty())
                    return {InstallPlan{}, QCoreApplication::translate("gladllm::ModelInstallTransaction", "Draft module %1 not found in %2").arg(preset.mtp, mtpRepo)};
            }

            InstallPlan p;
            p.modelId = modelId;
            p.repo = repo;
            p.revision = rev;
            p.title = preset.title.isEmpty() ? repo : preset.title;
            p.license = preset.license;
            p.appFields = appFields;
            p.ctxSize = preset.ctxSize;
            p.presetId = preset.id;
            p.dir = QDir(modelsDir).filePath(repoDirName(repo));
            p.mmprojRel = mmprojRel;
            p.mtpRel = mtpRel;
            p.mtpRepo = mtpRepo;
            p.mtpRevision = mtpRevision;
            p.modelNames = modelNames;
            p.fileSha256 = preset.sha256;
            p.files = tree;
            p.mtpFiles = mtpTree;
            return {std::move(p), QString()};
        });

    const int generation = ++m_prepareGeneration;

    future.then(this, [this, generation](const std::pair<InstallPlan, QString> &res) {
        if (generation != m_prepareGeneration)
            return;
        setBusy(false);
        onPrepareDone(res.first, res.second);
    });
}

void ModelInstallTransaction::onPrepareDone(const InstallPlan &p, const QString &err)
{
    if (!err.isEmpty()) {
        setStatusMessage(err);
        setState(State::Error);
        return;
    }
    m_pending = p;
    setStatusMessage(tr("Ready: %1 (%2)").arg(p.title, p.repo));
    setState(State::ReadyToDownload);
}

void ModelInstallTransaction::installPrepared()
{
    if (m_state == State::Downloading)
        return;
    if (m_pending.modelNames.isEmpty()) {
        setStatusMessage(tr("Nothing prepared to install"));
        setState(State::Error);
        return;
    }
    beginDownload();
}

void ModelInstallTransaction::resume()
{
    if (m_busy || !m_canResume || m_pending.modelNames.isEmpty())
        return;
    beginDownload();
}

void ModelInstallTransaction::beginDownload()
{
    m_installState.ensureDirectories();

    const RuntimePaths paths = m_installState.paths();
    const QString targetStaging = StagedInstall::stagingPathFor(paths.modelStagingDir(), QStringLiteral("model-%1").arg(repoDirName(m_pending.repo)));
    if (m_staging && m_staging->stagingPath() == targetStaging && m_staging->isValid()) {
        m_staging->setFinalPath(m_pending.dir);
        QDir().mkpath(targetStaging);
    } else {
        // Keep another paused model's staging dir on disk until app exit so
        // switching tasks doesn't discard its partial download.
        if (m_staging)
            m_staging->setKeepOnDestruct(true);
        m_staging = std::make_unique<StagedInstall>(targetStaging, m_pending.dir);
    }
    if (!m_staging->isValid()) {
        setBusy(false);
        setStatusMessage(m_staging->error());
        setState(State::Error);
        return;
    }
    m_sessionStagingDirs.insert(targetStaging);
    if (!m_lock || !m_lock->held()) {
        if (!m_lock)
            m_lock = std::make_unique<InstallLockGuard>([this]() -> QLockFile & { return m_installState.installLock(); });
        if (!m_lock->tryLock()) {
            setBusy(false);
            setCanResume(true);
            setStatusMessage(tr("Another %1 instance is installing a model right "
                                "now; try again in a moment.")
                                 .arg(applicationName()));
            setState(State::Error);
            m_lock.reset();
            return;
        }
    }
    m_installDir = m_staging->stagingPath();

    setCanResume(false);
    setState(State::Downloading);
    setBusy(true);
    setStatusMessage(tr("Downloading %1 …").arg(m_pending.title));

    m_group->begin();

    const QString dir = m_installDir;
    const QString revision = m_pending.revision;
    const QList<ModelEntry> installed = m_installed;
    struct PendingCheck {
        QString relPath;
        QString leaf;
        QString expectedSha;
        QString ModelEntry::*moduleField;
    };
    QList<PendingCheck> checks;
    for (const QString &path : std::as_const(m_pending.modelNames))
        checks.append({path, ModelCatalog::leafName(path), expectedShaFor(path), nullptr});
    if (!m_pending.mmprojRel.isEmpty())
        checks.append({m_pending.mmprojRel, ModelCatalog::leafName(m_pending.mmprojRel), expectedShaFor(m_pending.mmprojRel), &ModelEntry::mmprojPath});
    if (!m_pending.mtpRel.isEmpty())
        checks.append({m_pending.mtpRel, ModelCatalog::leafName(m_pending.mtpRel), expectedShaFor(m_pending.mtpRel, true), &ModelEntry::draftPath});

    const SecretValue secret = readHubToken();
    if (isSecretBlocked(secret.status)) {
        setBusy(false);
        setStatusMessage(secret.error.isEmpty() ? tr("The system secret store did not give the Hugging Face token") : secret.error);
        setState(State::Error);
        releaseInstallLock();
        return;
    }
    const QString token = secret.status == SecretStatus::Ok ? secret.value : QString();

    const int downloadGen = ++m_downloadGeneration;
    auto *watcher = new QFutureWatcher<QHash<QString, qint64>>(this);
    connect(watcher, &QFutureWatcher<QHash<QString, qint64>>::finished, this, [this, watcher, downloadGen, token]() {
        const QHash<QString, qint64> completedSizes = watcher->result();
        watcher->deleteLater();
        if (downloadGen != m_downloadGeneration || m_state != State::Downloading)
            return;
        enqueueModelFiles(completedSizes, token);
    });
    watcher->setFuture(QtConcurrent::run([dir, revision, installed, checks]() {
        QHash<QString, qint64> completed;
        for (const PendingCheck &check : checks) {
            const QString target = QDir(dir).filePath(check.leaf);
            const QFileInfo fi(target);
            if (!fi.exists())
                continue;
            bool valid = false;
            if (check.moduleField) {
                valid = moduleAlreadyOnDisk(dir, check.relPath, check.expectedSha, revision, installed, check.moduleField);
            } else if (fi.size() > 0 && !check.expectedSha.isEmpty()) {
                bool ok = false;
                const QByteArray digest = sha256File(target, &ok);
                valid = ok && QString::fromLatin1(digest) == check.expectedSha.toLower();
            }
            if (valid)
                completed.insert(check.leaf, fi.size());
            else
                QFile::remove(target);
        }
        return completed;
    }));
}

void ModelInstallTransaction::enqueueModelFiles(const QHash<QString, qint64> &completedSizes, const QString &token)
{
    QSet<QString> leaves;
    for (const QString &path : std::as_const(m_pending.modelNames))
        leaves.insert(ModelCatalog::leafName(path));
    if (!m_pending.mmprojRel.isEmpty())
        leaves.insert(ModelCatalog::leafName(m_pending.mmprojRel));
    if (!m_pending.mtpRel.isEmpty())
        leaves.insert(ModelCatalog::leafName(m_pending.mtpRel));
    const int expectedCount = m_pending.modelNames.size() + (m_pending.mmprojRel.isEmpty() ? 0 : 1) + (m_pending.mtpRel.isEmpty() ? 0 : 1);
    if (leaves.size() < expectedCount) {
        setBusy(false);
        setStatusMessage(tr("Repository contains identically named files in "
                            "different subdirectories; cannot install"));
        setState(State::Error);
        releaseInstallLock();
        return;
    }

    for (auto it = completedSizes.constBegin(); it != completedSizes.constEnd(); ++it)
        m_group->addCompletedBytes(it.value());

    const QString repo = m_pending.repo;
    const QString rev = m_pending.revision;
    int enqueued = 0;
    for (const QString &path : std::as_const(m_pending.modelNames)) {
        if (completedSizes.contains(ModelCatalog::leafName(path)))
            continue;
        enqueueFile(path, repo, rev, token);
        ++enqueued;
        if (m_state != State::Downloading)
            return;
    }
    if (m_state == State::Downloading && !m_pending.mmprojRel.isEmpty() && !completedSizes.contains(ModelCatalog::leafName(m_pending.mmprojRel))) {
        enqueueFile(m_pending.mmprojRel, repo, rev, token);
        ++enqueued;
    }
    if (m_state == State::Downloading && !m_pending.mtpRel.isEmpty() && !completedSizes.contains(ModelCatalog::leafName(m_pending.mtpRel))) {
        enqueueFile(m_pending.mtpRel, m_pending.mtpRepo, m_pending.mtpRevision, token, true);
        ++enqueued;
    }

    setProgress(m_group->progress());
    setStatusMessage(downloadingStatusMessage());

    if (enqueued == 0 && m_state == State::Downloading)
        QMetaObject::invokeMethod(this, [this]() { maybeFinishDownloads(); }, Qt::QueuedConnection);
}

void ModelInstallTransaction::enqueueFile(const QString &repoPath, const QString &repo, const QString &commitSha, const QString &token, bool isMtp)
{
    const QString leaf = ModelCatalog::leafName(repoPath);
    const QUrl url = ModelCatalog::resolveUrl(repo, commitSha, repoPath, m_hubBaseUrl);
    QString auth;
    if (!token.isEmpty())
        auth = QStringLiteral("Bearer %1").arg(token);

    DownloadTask::Request req;
    req.url = url;
    req.targetDir = m_installDir;  // the staging directory; published on commit
    req.fileName = leaf;
    req.sha256 = expectedShaFor(repoPath, isMtp);
    req.authorization = auth;
    req.requireSha256 = true;  // ADR 272: the same rule the runtime downloads follow (ADR 236)

    m_group->enqueue(req);
}

QString ModelInstallTransaction::expectedShaFor(const QString &repoPath, bool isMtp) const
{
    const QString leaf = ModelCatalog::leafName(repoPath);
    const QString pinned = m_pending.fileSha256.value(leaf.toLower());
    if (!pinned.isEmpty())
        return pinned;
    const QList<HfFile> &candidates = (isMtp && !m_pending.mtpFiles.isEmpty()) ? m_pending.mtpFiles : m_pending.files;
    for (const HfFile &hf : candidates) {
        if (hf.path == repoPath)
            return hf.lfsOid;
    }
    return QString();
}

bool ModelInstallTransaction::preserveExistingFiles(const QString &finalDir, const QString &stagingDir, const QStringList &writtenNames, QString *error, QStringList *movedFiles)
{
    auto fail = [error](const QString &path) {
        if (error)
            *error = QCoreApplication::translate("gladllm::ModelInstallTransaction", "Unable to keep the existing file %1").arg(path);
        return false;
    };

    if (movedFiles)
        movedFiles->clear();

    QDir source(finalDir);
    if (!source.exists())
        return true;

    const QDir target(stagingDir);
    QSet<QString> written;
    for (const QString &name : writtenNames)
        written.insert(name);

    QStringList moved;
    const QFileInfoList entries = source.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &entry : entries) {
        const QString name = entry.fileName();
        if (written.contains(name) || entry.suffix() == QStringLiteral("part"))
            continue;

        const QString to = target.filePath(name);
        if (QFileInfo::exists(to)) {
            const bool gone = entry.isDir() ? QDir(entry.absoluteFilePath()).removeRecursively() : QFile::remove(entry.absoluteFilePath());
            if (!gone)
                return fail(entry.absoluteFilePath());
            continue;
        }
        if (!QDir().rename(entry.absoluteFilePath(), to)) {
            for (int i = moved.size() - 1; i >= 0; --i)
                QDir().rename(target.filePath(QFileInfo(moved.at(i)).fileName()), moved.at(i));
            return fail(entry.absoluteFilePath());
        }
        moved.append(entry.absoluteFilePath());
    }
    if (movedFiles)
        *movedFiles = moved;
    return true;
}

bool ModelInstallTransaction::preservePendingFiles(QString *error, QStringList *movedFiles)
{
    QStringList written;
    for (const QString &path : std::as_const(m_pending.modelNames))
        written.append(ModelCatalog::leafName(path));
    if (!m_pending.mmprojRel.isEmpty())
        written.append(ModelCatalog::leafName(m_pending.mmprojRel));
    if (!m_pending.mtpRel.isEmpty())
        written.append(ModelCatalog::leafName(m_pending.mtpRel));
    return preserveExistingFiles(m_pending.dir, m_staging->stagingPath(), written, error, movedFiles);
}

void ModelInstallTransaction::cleanupUnlistedStagingFiles() const
{
    if (!m_staging)
        return;
    QSet<QString> expectedLeaves;
    for (const QString &path : std::as_const(m_pending.modelNames))
        expectedLeaves.insert(ModelCatalog::leafName(path));
    if (!m_pending.mmprojRel.isEmpty())
        expectedLeaves.insert(ModelCatalog::leafName(m_pending.mmprojRel));
    if (!m_pending.mtpRel.isEmpty())
        expectedLeaves.insert(ModelCatalog::leafName(m_pending.mtpRel));

    const QDir staging(m_staging->stagingPath());
    const QFileInfoList entries = staging.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &entry : entries) {
        if (expectedLeaves.contains(entry.fileName()))
            continue;
        if (entry.isDir())
            QDir(entry.absoluteFilePath()).removeRecursively();
        else
            QFile::remove(entry.absoluteFilePath());
    }
}

bool ModelInstallTransaction::moduleAlreadyOnDisk(
    const QString &dir, const QString &relPath, const QString &expected, const QString &revision, const QList<ModelEntry> &installed, QString ModelEntry::*which)
{
    const QString target = QDir(dir).filePath(ModelCatalog::leafName(relPath));
    const QFileInfo fi(target);
    if (!fi.exists() || fi.size() <= 0)
        return false;

    if (!revision.isEmpty()) {
        for (const ModelEntry &x : std::as_const(installed)) {
            if (x.revision == revision && (x.*which) == target)
                return true;
        }
    }

    if (expected.isEmpty())
        return false;

    bool ok = false;
    const QByteArray digest = sha256File(target, &ok);
    return ok && QString::fromLatin1(digest) == expected.toLower();
}

void ModelInstallTransaction::releaseInstallLock()
{
    m_lock.reset();
}

void ModelInstallTransaction::maybeFinishDownloads()
{
    if (m_state != State::Downloading)
        return;
    if (m_group->failed()) {
        setProgress(m_group->progress());
        releaseInstallLock();
        setCanResume(true);
        const qint64 received = m_group->receivedBytes();
        const qint64 total = m_group->totalBytes();
        if (received > 0 && total > 0)
            setStatusMessage(tr("Download interrupted (%1 / %2) — check your connection and click Resume to continue").arg(formatBytes(received), formatBytes(total)));
        else if (!m_group->firstError().isEmpty())
            setStatusMessage(tr("Download failed: %1").arg(m_group->firstError()));
        else
            setStatusMessage(tr("Download failed — check your connection and try again"));
        setBusy(false);
        setState(State::Error);
        return;
    }
    // The lock is held since beginDownload(); this is the terminal transition,
    // so it is released on every exit of completeInstall() — success, GGUF
    // validation and registry-save failures alike (the guard otherwise stays
    // with the session-long transaction object and blocks later installs).
    completeInstall();
    releaseInstallLock();
}

void ModelInstallTransaction::completeInstall()
{
    // Paths point at the staging directory until the swap below.
    auto localPath = [this](const QString &repoPath) { return QDir(m_installDir).filePath(ModelCatalog::leafName(repoPath)); };
    // ... and at the published directory afterwards.
    auto installedPath = [this](const QString &repoPath) { return QDir(m_pending.dir).filePath(ModelCatalog::leafName(repoPath)); };

    const QString primary = localPath(m_pending.modelNames.first());

    QFile f(primary);
    if (!f.open(QIODevice::ReadOnly)) {
        setBusy(false);
        setStatusMessage(tr("Unable to read downloaded file %1").arg(primary));
        setState(State::Error);
        return;
    }
    if (!f.read(4).startsWith("GGUF")) {
        if (m_staging) {
            m_sessionStagingDirs.remove(m_staging->stagingPath());
            m_staging->setKeepOnDestruct(false);
            m_staging.reset();
        }
        setCanResume(false);
        setBusy(false);
        setStatusMessage(tr("File %1 is not a valid GGUF (missing magic)").arg(primary));
        setState(State::Error);
        return;
    }
    f.close();

    ModelEntry e;
    {
        const QString baseId = repoDirName(m_pending.repo);
        const QString quant = ModelCatalog::quantizationForFile(m_models, m_pending.repo, ModelCatalog::leafName(m_pending.modelNames.first()));
        e.id = quant.isEmpty() ? baseId : baseId + QLatin1Char('_') + quant;
    }
    e.title = m_pending.title;
    e.repo = m_pending.repo;
    e.repoId = m_pending.repo;
    e.revision = m_pending.revision;
    e.dir = m_pending.dir;
    e.origin = ModelOrigin::Managed;
    e.modelPath = installedPath(m_pending.modelNames.first());
    for (const QString &path : std::as_const(m_pending.modelNames)) {
        if (path != m_pending.modelNames.first())
            e.parts.append(installedPath(path));
    }
    if (!m_pending.mmprojRel.isEmpty())
        e.mmprojPath = installedPath(m_pending.mmprojRel);
    if (!m_pending.mtpRel.isEmpty())
        e.draftPath = installedPath(m_pending.mtpRel);
    e.quantization = ModelCatalog::quantizationForFile(m_models, m_pending.repo, ModelCatalog::leafName(m_pending.modelNames.first()));
    e.license = m_pending.license;
    e.appFields = m_pending.appFields;
    e.ctxSize = m_pending.ctxSize;
    e.ctxSizeSet = m_pending.ctxSize > 0;
    e.addedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    for (const ModelEntry &x : std::as_const(m_installed)) {
        if (x.id != e.id)
            continue;
        for (const QString &t : x.tasks)
            if (!e.tasks.contains(t))
                e.tasks.append(t);
    }
    const QString installRole = m_pendingRole;
    if (!installRole.isEmpty() && !e.tasks.contains(installRole))
        e.tasks.append(installRole);

    qint64 total = 0;
    for (const QString &path : std::as_const(m_pending.modelNames))
        total += QFileInfo(localPath(path)).size();
    if (!m_pending.mmprojRel.isEmpty())
        total += QFileInfo(localPath(m_pending.mmprojRel)).size();
    if (!m_pending.mtpRel.isEmpty())
        total += QFileInfo(localPath(m_pending.mtpRel)).size();
    e.byteSize = total;

    if (m_staging) {
        cleanupUnlistedStagingFiles();
        QString commitError;
        QStringList movedFiles;
        if (!preservePendingFiles(&commitError, &movedFiles)) {
            setBusy(false);
            setStatusMessage(commitError);
            setState(State::Error);
            return;
        }
        if (!m_staging->commit(&commitError)) {
            const QString stagingPath = m_staging->stagingPath();
            for (qsizetype i = movedFiles.size() - 1; i >= 0; --i) {
                const QString orig = movedFiles.at(i);
                QDir().rename(QDir(stagingPath).filePath(QFileInfo(orig).fileName()), orig);
            }
            setBusy(false);
            setStatusMessage(commitError);
            setState(State::Error);
            return;
        }
        m_sessionStagingDirs.remove(m_installDir);
        m_staging.reset();
    }
    setCanResume(false);

    const QString pendingModelsDir = QFileInfo(m_pending.dir).absolutePath();
    QString saveErr;
    QList<ModelEntry> updated;
    // Atomic read-modify-write: a second instance installing its own model must
    // not have its entry dropped by a first-writer-wins save.
    const bool saved = ModelRegistry::update(
        m_tasks,
        pendingModelsDir,
        [&updated, &e](QList<ModelEntry> &entries) {
            // The model file is the identity of an installed model: an entry
            // pointing at the same file is the same model, whatever its id
            // (the id carries the quant, and the quant of a file whose name
            // carries no token is only known from the model descriptor).
            entries.removeIf([&](const ModelEntry &x) { return x.id == e.id || (!e.modelPath.isEmpty() && x.modelPath == e.modelPath); });
            entries.append(e);
            updated = entries;
            return entries;
        },
        saveErr,
        nullptr,
        m_models);
    if (!saved) {
        setBusy(false);
        setStatusMessage(tr("Model downloaded, but the registry could not be "
                            "saved: %1")
                             .arg(saveErr));
        setState(State::Error);
        return;
    }
    m_installed = updated;

    // An empty role is a management-window download: the model lands in the
    // registry unassigned, the task window decides what uses it.
    if (!m_pendingRole.isEmpty()) {
        m_settings.setModelPathForTask(m_pendingRole, e.modelPath);
        m_settings.setProjectorPathForTask(m_pendingRole, e.mmprojPath);
        m_settings.setDraftPathForTask(m_pendingRole, e.draftPath);
        if (!m_pending.modelId.isEmpty())
            m_settings.activateModel(m_pending.modelId, m_pendingRole);
    }
    m_settings.save();

    setBusy(false);
    setStatusMessage(tr("Installed %1").arg(e.title));
    emit installedListReplaced(m_installed);
    setState(State::Idle);
}

void ModelInstallTransaction::cancel()
{
    ++m_prepareGeneration;
    ++m_downloadGeneration;
    if (m_downloads)
        m_downloads->cancelAll(true);
    if (m_staging) {
        m_sessionStagingDirs.remove(m_staging->stagingPath());
        m_staging->setKeepOnDestruct(false);
        m_staging.reset();
    }
    releaseInstallLock();
    setCanResume(false);
    setBusy(false);
    setProgress(0.0);
    setStatusMessage(tr("Download canceled"));
    setState(State::Idle);
}

}  // namespace gladllm
