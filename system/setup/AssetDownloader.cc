#include "system/setup/AssetDownloader.h"

#include "core/Logging.h"
#include "core/ProcessUtils.h"
#include "core/config/Portable.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QSslError>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QUuid>

#ifdef NEXA_HAVE_BZIP2
#include <bzlib.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <vector>
#endif

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr QFileDevice::Permissions kPrivate = QFileDevice::ReadOwner | QFileDevice::WriteOwner;

Result<QString> sha256Of(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return Error{ErrorCode::Io, u"Cannot read %1: %2"_s.arg(path, file.errorString())};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return Error{ErrorCode::Io, u"Cannot read %1."_s.arg(path)};
    return QString::fromLatin1(hash.result().toHex());
}

// Moves a file into place, copying when the two folders are on different file systems.
Result<void> moveInto(const QString &from, const QString &to) {
    const QString parentDir = QFileInfo(to).path();
    if (!QDir().mkpath(parentDir)) {
        return Error{ErrorCode::Io, u"Cannot create folder %1."_s.arg(parentDir)};
    }
    const auto attempt = [&]() -> bool {
        if (QFile::exists(to) && !QFile::remove(to)) return false;
        if (QFile::rename(from, to)) return true;
        return QFile::copy(from, to) && QFile::remove(from);
    };
    bool ok = attempt();
#ifdef Q_OS_WIN
    // Windows Defender or indexing may hold a brief handle on a freshly written archive/model file.
    for (int retry = 0; !ok && retry < 5; ++retry) {
        QThread::msleep(150);
        ok = attempt();
    }
#endif
    if (!ok) return Error{ErrorCode::Io, u"Cannot place %1."_s.arg(to)};
#ifndef Q_OS_WIN
    QFile::setPermissions(to, kPrivate | QFileDevice::ReadGroup | QFileDevice::ReadOther);
#endif
    return {};
}

#ifdef NEXA_HAVE_BZIP2
constexpr qint64 kTarBlockSize = 512;
constexpr qint64 kMaxMetaSize = 256 * 1024;

QString cleanTarPath(QString raw) {
    raw.replace(u'\\', u'/');
    while (raw.startsWith(u"./"_s)) raw.remove(0, 2);
    while (raw.endsWith(u'/')) raw.chop(1);
    return raw;
}

bool isSafeRelativeTarPath(const QString &path) {
    if (path.isEmpty() || path.startsWith(u'/')) return false;
    for (const QString &part : path.split(u'/')) {
        if (part == u".."_s) return false;
    }
    return true;
}

bool parseTarSize(const unsigned char *field, int len, qint64 &out) {
    if ((field[0] & 0x80) != 0) {
        if ((field[0] & 0x40) != 0) return false;
        quint64 val = field[0] & 0x3f;
        for (int i = 1; i < len; ++i) {
            if (val > (std::numeric_limits<quint64>::max() >> 8)) return false;
            val = (val << 8) | field[i];
        }
        if (val > quint64(std::numeric_limits<qint64>::max())) return false;
        out = qint64(val);
        return true;
    }
    int i = 0;
    while (i < len && (field[i] == ' ' || field[i] == '\0')) ++i;
    quint64 val = 0;
    while (i < len && field[i] >= '0' && field[i] <= '7') {
        val = val * 8 + quint64(field[i] - '0');
        ++i;
    }
    out = qint64(val);
    return true;
}

bool validTarChecksum(const std::array<unsigned char, kTarBlockSize> &hdr) {
    qint64 stored = 0;
    if (!parseTarSize(&hdr[148], 8, stored)) return false;
    qint64 unsignedSum = 0;
    for (qint64 i = 0; i < kTarBlockSize; ++i) {
        unsignedSum += (i >= 148 && i < 156) ? ' ' : hdr[size_t(i)];
    }
    return unsignedSum == stored;
}

QString ustarHeaderPath(const std::array<unsigned char, kTarBlockSize> &hdr) {
    const auto slice = [](const unsigned char *ptr, int maxLen) -> QString {
        int len = 0;
        while (len < maxLen && ptr[len] != '\0') ++len;
        return QString::fromUtf8(reinterpret_cast<const char *>(ptr), len);
    };
    const QString name = slice(&hdr[0], 100);
    const QString prefix = slice(&hdr[345], 155);
    return prefix.isEmpty() ? name : prefix + u'/' + name;
}

QString paxPathFrom(const QByteArray &data) {
    qsizetype pos = 0;
    while (pos < data.size()) {
        const qsizetype nl = data.indexOf('\n', pos);
        if (nl < 0) break;
        const QByteArray record = data.mid(pos, nl - pos);
        pos = nl + 1;
        const qsizetype sp = record.indexOf(' ');
        if (sp < 0) continue;
        const QByteArray kv = record.mid(sp + 1);
        if (kv.startsWith("path=")) return QString::fromUtf8(kv.mid(5));
    }
    return {};
}

class Bz2Reader {
public:
    ~Bz2Reader() { close(); }

    bool open(const QString &path, QString &errorOut) {
#ifdef Q_OS_WIN
        file_ = ::_wfopen(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(path).utf16()), L"rb");
#else
        file_ = std::fopen(QFile::encodeName(path).constData(), "rb");
#endif
        if (!file_) {
            errorOut = u"Cannot open archive %1"_s.arg(path);
            return false;
        }
        int err = BZ_OK;
        bz_ = BZ2_bzReadOpen(&err, file_, 0, 0, nullptr, 0);
        if (err != BZ_OK || !bz_) {
            errorOut = u"Cannot initialize bzip2 reader (error %1)"_s.arg(err);
            close();
            return false;
        }
        return true;
    }

    // Returns bytes read, 0 on clean EOF, or -1 on error (with errorOut populated).
    qint64 readExact(unsigned char *dst, qint64 want, QString &errorOut) {
        qint64 total = 0;
        while (total < want) {
            if (!bz_) return total;
            int err = BZ_OK;
            const int chunk = int(std::min<qint64>(want - total, 64 * 1024));
            const int got = BZ2_bzRead(&err, bz_, dst + total, chunk);
            if (err != BZ_OK && err != BZ_STREAM_END) {
                errorOut = u"Corrupt bzip2 stream (error %1)"_s.arg(err);
                return -1;
            }
            total += got;
            if (err == BZ_STREAM_END) {
                if (!advanceConcatenatedStream(errorOut)) return -1;
                if (!bz_) return total;
            }
        }
        return total;
    }

private:
    bool advanceConcatenatedStream(QString &errorOut) {
        void *unused = nullptr;
        int nUnused = 0;
        int err = BZ_OK;
        BZ2_bzReadGetUnused(&err, bz_, &unused, &nUnused);
        std::vector<char> carry;
        if (err == BZ_OK && nUnused > 0 && unused) {
            const auto *p = static_cast<const char *>(unused);
            carry.assign(p, p + nUnused);
        }
        BZ2_bzReadClose(&err, bz_);
        bz_ = nullptr;

        if (carry.empty()) {
            const int nextByte = std::fgetc(file_);
            if (nextByte == EOF) return true;
            std::ungetc(nextByte, file_);
        }
        bz_ = BZ2_bzReadOpen(&err, file_, 0, 0, carry.empty() ? nullptr : carry.data(), int(carry.size()));
        if (err != BZ_OK || !bz_) {
            errorOut = u"Corrupt trailing bzip2 stream (error %1)"_s.arg(err);
            if (bz_) {
                BZ2_bzReadClose(&err, bz_);
                bz_ = nullptr;
            }
            return false;
        }
        return true;
    }

    void close() {
        if (bz_) {
            int err = BZ_OK;
            BZ2_bzReadClose(&err, bz_);
            bz_ = nullptr;
        }
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
    }

    FILE *file_{nullptr};
    BZFILE *bz_{nullptr};
};

Result<void> extractTarBz2(const QString &archivePath, const QString &archiveName, const QString &archiveTop,
                           const QStringList &wantedFiles, const QString &destDir,
                           const std::atomic_bool &cancelled) {
    Bz2Reader reader;
    QString ioError;
    if (!reader.open(archivePath, ioError)) {
        return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(archiveName, ioError)};
    }
    if (!QDir().mkpath(destDir)) {
        return Error{ErrorCode::Io, u"Cannot create folder %1."_s.arg(destDir)};
    }

    const QString top = cleanTarPath(archiveTop);
    QHash<QString, QString> wantedByArchivePath;
    for (const QString &member : wantedFiles) {
        const QString cleanMember = cleanTarPath(member);
        if (!isSafeRelativeTarPath(cleanMember)) {
            return Error{ErrorCode::Parse, u"%1 contains unsafe member %2."_s.arg(archiveName, member)};
        }
        const QString fullPath = top.isEmpty() ? cleanMember : top + u'/' + cleanMember;
        wantedByArchivePath.insert(fullPath, destDir + u'/' + QFileInfo(cleanMember).fileName());
    }
    QHash<QString, bool> found;
    for (auto it = wantedByArchivePath.cbegin(); it != wantedByArchivePath.cend(); ++it) found.insert(it.key(), false);

    QString pendingLongName;
    QString pendingPaxPath;
    std::vector<unsigned char> scratch(64 * 1024);

    const auto skipBytes = [&](qint64 count) -> bool {
        while (count > 0) {
            if (cancelled.load()) return false;
            const qint64 step = std::min<qint64>(count, qint64(scratch.size()));
            const qint64 got = reader.readExact(scratch.data(), step, ioError);
            if (got != step) {
                if (got >= 0 && ioError.isEmpty()) ioError = u"unexpected end of archive"_s;
                return false;
            }
            count -= step;
        }
        return true;
    };

    const auto readMeta = [&](qint64 count, QByteArray &out) -> bool {
        if (count < 0 || count > kMaxMetaSize) {
            ioError = u"oversized metadata header"_s;
            return false;
        }
        out.resize(qsizetype(count));
        if (count > 0) {
            const qint64 got = reader.readExact(reinterpret_cast<unsigned char *>(out.data()), count, ioError);
            if (got != count) {
                if (got >= 0 && ioError.isEmpty()) ioError = u"unexpected end of archive"_s;
                return false;
            }
        }
        const qint64 pad = (kTarBlockSize - (count % kTarBlockSize)) % kTarBlockSize;
        return skipBytes(pad);
    };

    std::array<unsigned char, kTarBlockSize> hdr{};
    while (!cancelled.load()) {
        const qint64 got = reader.readExact(hdr.data(), kTarBlockSize, ioError);
        if (got < 0) return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(archiveName, ioError)};
        if (got == 0) break;
        if (got != kTarBlockSize) {
            return Error{ErrorCode::Io, u"%1 could not be unpacked: truncated tar header"_s.arg(archiveName)};
        }
        if (std::all_of(hdr.cbegin(), hdr.cend(), [](unsigned char b) { return b == 0; })) break;
        if (!validTarChecksum(hdr)) {
            return Error{ErrorCode::Io, u"%1 could not be unpacked: invalid tar header checksum"_s.arg(archiveName)};
        }

        qint64 size = 0;
        if (!parseTarSize(&hdr[124], 12, size) || size < 0) {
            return Error{ErrorCode::Io, u"%1 could not be unpacked: invalid tar entry size"_s.arg(archiveName)};
        }
        const char type = char(hdr[156]);
        if (type == 'L') {
            QByteArray meta;
            if (!readMeta(size, meta)) {
                return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(archiveName, ioError)};
            }
            while (meta.endsWith('\0')) meta.chop(1);
            pendingLongName = QString::fromUtf8(meta);
            continue;
        }
        if (type == 'x' || type == 'X') {
            QByteArray meta;
            if (!readMeta(size, meta)) {
                return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(archiveName, ioError)};
            }
            if (const QString p = paxPathFrom(meta); !p.isEmpty()) pendingPaxPath = p;
            continue;
        }
        if (type == 'K' || type == 'g') {
            if (!skipBytes(size + (kTarBlockSize - (size % kTarBlockSize)) % kTarBlockSize)) {
                return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(archiveName, ioError)};
            }
            continue;
        }

        QString entryPath = !pendingPaxPath.isEmpty() ? pendingPaxPath
                          : !pendingLongName.isEmpty() ? pendingLongName
                                                       : ustarHeaderPath(hdr);
        pendingPaxPath.clear();
        pendingLongName.clear();

        const qint64 pad = (kTarBlockSize - (size % kTarBlockSize)) % kTarBlockSize;
        const bool isRegular = (type == '0' || type == '\0');
        if (isRegular) {
            entryPath = cleanTarPath(entryPath);
            if (!isSafeRelativeTarPath(entryPath)) {
                return Error{ErrorCode::Parse, u"%1 contains unsafe path %2."_s.arg(archiveName, entryPath)};
            }
            if (const auto targetIt = wantedByArchivePath.constFind(entryPath); targetIt != wantedByArchivePath.constEnd()) {
                const QString tempFile =
                    destDir + u"/.unpack-"_s + QUuid::createUuid().toString(QUuid::WithoutBraces) + u".tmp"_s;
                QFile outFile(tempFile);
                if (!outFile.open(QIODevice::WriteOnly)) {
                    return Error{ErrorCode::Io, u"Cannot write %1: %2"_s.arg(tempFile, outFile.errorString())};
                }
                qint64 remaining = size;
                while (remaining > 0) {
                    if (cancelled.load()) {
                        outFile.close();
                        QFile::remove(tempFile);
                        return Error{ErrorCode::Cancelled, u"Cancelled"_s};
                    }
                    const qint64 step = std::min<qint64>(remaining, qint64(scratch.size()));
                    const qint64 n = reader.readExact(scratch.data(), step, ioError);
                    if (n != step) {
                        outFile.close();
                        QFile::remove(tempFile);
                        return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(
                                                        archiveName, ioError.isEmpty() ? u"unexpected EOF"_s : ioError)};
                    }
                    if (outFile.write(reinterpret_cast<const char *>(scratch.data()), step) != step) {
                        outFile.close();
                        QFile::remove(tempFile);
                        return Error{ErrorCode::Io, u"The disk refused %1 — is it full?"_s.arg(targetIt.value())};
                    }
                    remaining -= step;
                }
                outFile.close();
                if (!skipBytes(pad)) {
                    QFile::remove(tempFile);
                    if (cancelled.load()) return Error{ErrorCode::Cancelled, u"Cancelled"_s};
                    return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(archiveName, ioError)};
                }
                if (const Result<void> placed = moveInto(tempFile, targetIt.value()); !placed) {
                    QFile::remove(tempFile);
                    return placed;
                }
                found[entryPath] = true;
                continue;
            }
        }
        if (!skipBytes(size + pad)) {
            if (cancelled.load()) return Error{ErrorCode::Cancelled, u"Cancelled"_s};
            return Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(archiveName, ioError)};
        }
    }
    if (cancelled.load()) return Error{ErrorCode::Cancelled, u"Cancelled"_s};

    for (const QString &member : wantedFiles) {
        const QString fullPath = top.isEmpty() ? cleanTarPath(member) : top + u'/' + cleanTarPath(member);
        if (!found.value(fullPath, false)) {
            return Error{ErrorCode::Parse, u"%1 does not contain %2."_s.arg(archiveName, member)};
        }
    }
    return {};
}
#endif

} // namespace

AssetDownloader::AssetDownloader(QString dataDir, QObject *parent)
    : QObject(parent), dataDir_(std::move(dataDir)), cacheDir_(defaultCacheDir()) {
    pool_.setMaxThreadCount(1);
    idle_.setSingleShot(true);
    connect(&idle_, &QTimer::timeout, this, [this] {
        if (reply_) reply_->abort();
    });
}

AssetDownloader::~AssetDownloader() {
    stop(false);
    pool_.waitForDone();
}

QString AssetDownloader::defaultCacheDir() {
    return portable::cacheDir() + u"/downloads"_s;
}

void AssetDownloader::clearLastError() {
    lastErrorAssetId_.clear();
    lastError_.reset();
}

void AssetDownloader::start(const QList<engineassets::Asset> &assets) {
    if (running_) return;
    clearLastError();
    retryCount_ = 0;
    queue_ = assets;
    running_ = !queue_.isEmpty();
    ++generation_;
    if (!running_) {
        emit finished();
        return;
    }
    QDir().mkpath(cacheDir_);
    emit started();
    next();
}

void AssetDownloader::cancel() {
    stop(true);
}

void AssetDownloader::stop(bool notify) {
    if (!running_) return;
    ++generation_;
    running_ = false;
    queue_.clear();
    idle_.stop();
    if (unpackCancelled_) {
        unpackCancelled_->store(true);
        unpackCancelled_.reset();
    }
    if (reply_) {
        QNetworkReply *reply = std::exchange(reply_, nullptr);
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (part_.isOpen()) part_.close();      // the .part stays: the next start resumes it
    if (tarProcess_) {
        tarProcess_->disconnect(this);
        tarProcess_->kill();
        tarProcess_->deleteLater();
        tarProcess_ = nullptr;
    }
    if (notify) emit cancelled();
}

void AssetDownloader::next() {
    if (queue_.isEmpty()) {
        running_ = false;
        clearLastError();
        emit finished();
        return;
    }
    retryCount_ = 0;
    current_ = queue_.takeFirst();
    fetch();
}

QString AssetDownloader::fileName() const {
    return QUrl(current_.url).fileName();
}

QString AssetDownloader::partPath() const {
    return cacheDir_ + u'/' + fileName() + u".part"_s;
}

void AssetDownloader::fetch() {
    // What is there already is kept: the request asks for the rest.
    part_.setFileName(partPath());
    resumedFrom_ = part_.exists() ? part_.size() : 0;
    if (resumedFrom_ >= current_.bytes && current_.bytes > 0) {
        received_ = resumedFrom_;
        verify();
        return;
    }
    QDir().mkpath(cacheDir_);
    if (!part_.open(QIODevice::WriteOnly | QIODevice::Append)) {
        fail(Error{ErrorCode::Io, u"Cannot write %1: %2"_s.arg(part_.fileName(), part_.errorString())});
        return;
    }
#ifndef Q_OS_WIN
    QFile::setPermissions(part_.fileName(), kPrivate);
#endif
    received_ = resumedFrom_;
    sslErrorDetail_.clear();
    QNetworkRequest request{QUrl(current_.url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setHeader(QNetworkRequest::UserAgentHeader, u"nexa-assistant"_s);
    if (resumedFrom_ > 0) request.setRawHeader("Range", "bytes=" + QByteArray::number(resumedFrom_) + "-");
    reply_ = manager_.get(request);
    const quint64 generation = generation_;
    connect(reply_, &QNetworkReply::sslErrors, this, [this, generation](const QList<QSslError> &errors) {
        if (generation != generation_ || !sslErrorDetail_.isEmpty() || errors.isEmpty()) return;
        QStringList msgs;
        for (int i = 0; i < std::min<qsizetype>(2, errors.size()); ++i) msgs.append(errors.at(i).errorString());
        sslErrorDetail_ = msgs.join(u"; "_s);
    });
    connect(reply_, &QNetworkReply::readyRead, this, [this, generation] {
        if (generation == generation_) onReadyRead();
    });
    connect(reply_, &QNetworkReply::finished, this, [this, generation] {
        if (generation == generation_) onReplyFinished();
    });
    idle_.start(idleTimeoutMs_);
    emit progress(current_.id, received_, current_.bytes);
}

void AssetDownloader::onReadyRead() {
    idle_.start(idleTimeoutMs_);
    const int status = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    // Never append HTML error bodies (4xx/5xx/redirect pages) into the .part archive/model file.
    if (status != 0 && status != 200 && status != 206) {
        (void)reply_->readAll();
        return;
    }
    if (resumedFrom_ > 0 && status == 200 && received_ == resumedFrom_) {
        // The server ignored the range: start the file over.
        part_.close();
        part_.remove();
        if (!part_.open(QIODevice::WriteOnly)) {
            fail(Error{ErrorCode::Io, u"Cannot write %1."_s.arg(part_.fileName())});
            return;
        }
        received_ = 0;
        resumedFrom_ = 0;
    }
    const QByteArray bytes = reply_->readAll();
    if (part_.write(bytes) != bytes.size()) {
        fail(Error{ErrorCode::Io, u"The disk refused %1 — is it full?"_s.arg(part_.fileName())});
        return;
    }
    received_ += bytes.size();
    emit progress(current_.id, received_, current_.bytes);
}

void AssetDownloader::onReplyFinished() {
    idle_.stop();
    QNetworkReply *reply = reply_;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || (status != 200 && status != 206)) {
        reply_ = nullptr;
        const QNetworkReply::NetworkError netErr = reply->error();
        const bool timedOut = netErr == QNetworkReply::OperationCanceledError;
        QString said = reply->errorString();
        if (netErr == QNetworkReply::SslHandshakeFailedError && !sslErrorDetail_.isEmpty()
            && !said.contains(sslErrorDetail_)) {
            said += u" (%1)"_s.arg(sslErrorDetail_);
        }
        reply->deleteLater();
        part_.close();
        if (status == 416 && resumedFrom_ > 0) {
            part_.remove();
            resumedFrom_ = 0;
            received_ = 0;
            fetch();
            return;
        }
        const bool transient = netErr == QNetworkReply::RemoteHostClosedError
                            || netErr == QNetworkReply::TemporaryNetworkFailureError
                            || netErr == QNetworkReply::NetworkSessionFailedError
                            || netErr == QNetworkReply::UnknownNetworkError;
        if (transient && retryCount_ < 2 && running_) {
            ++retryCount_;
            const quint64 generation = generation_;
            qCInfo(lcApp).noquote() << "download" << current_.id << "transient error (" << said << "), retrying";
            QTimer::singleShot(1'500, this, [this, generation] {
                if (running_ && generation == generation_) fetch();
            });
            return;
        }
        fail(Error{timedOut ? ErrorCode::Timeout : ErrorCode::Network,
                   timedOut ? u"%1 stopped arriving; what came is kept, try again."_s.arg(fileName())
                            : u"%1 could not be downloaded: %2 (what came is kept, try again)."_s.arg(fileName(), said)});
        return;
    }
    onReadyRead();      // whatever is still buffered (reply_ still set; a disk error in there cancels everything)
    if (!running_ || reply_ != reply) return;
    reply_ = nullptr;
    reply->deleteLater();
    part_.close();
    verify();
}

void AssetDownloader::verify() {
    const QPointer<AssetDownloader> self(this);
    const QString path = partPath();
    const QString expected = current_.sha256;
    const quint64 generation = generation_;
    pool_.start([self, path, expected, generation] {
        const Result<QString> hash = sha256Of(path);
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, hash, expected, generation] {
            if (generation != self->generation_) return;
            if (!hash) {
                self->fail(hash.error());
                return;
            }
            if (hash.value() != expected) {
                QFile::remove(self->partPath());
                self->fail(Error{ErrorCode::Parse,
                                 u"%1 did not match its checksum — the download was removed; try again later."_s.arg(self->fileName())});
                return;
            }
            self->install();
        }, Qt::QueuedConnection);
    });
}

void AssetDownloader::install() {
    if (current_.isArchive()) {
        installArchive();
    } else {
        installFile();
    }
}

void AssetDownloader::installFile() {
    const QString target = dataDir_ + u'/' + current_.installDir + u'/' + current_.files.first();
    if (const Result<void> moved = moveInto(partPath(), target); !moved) {
        fail(moved.error());
        return;
    }
    qCInfo(lcApp).noquote() << "installed" << target;
    emit assetInstalled(current_.id);
    next();
}

void AssetDownloader::installArchive() {
#ifdef NEXA_HAVE_BZIP2
    if (tar_ == u"tar"_s && fileName().endsWith(u".tar.bz2"_s, Qt::CaseInsensitive)) {
        const QPointer<AssetDownloader> self(this);
        const quint64 generation = generation_;
        const QString archivePath = partPath();
        const QString archiveName = fileName();
        const QString top = current_.archiveTop;
        const QStringList files = current_.files;
        const QString destDir = dataDir_ + u'/' + current_.installDir;
        auto cancelFlag = std::make_shared<std::atomic_bool>(false);
        unpackCancelled_ = cancelFlag;
        pool_.start([self, generation, archivePath, archiveName, top, files, destDir, cancelFlag] {
            const Result<void> unpacked = extractTarBz2(archivePath, archiveName, top, files, destDir, *cancelFlag);
            if (!self) return;
            QMetaObject::invokeMethod(self, [self, generation, unpacked, archivePath, destDir, cancelFlag] {
                if (self->unpackCancelled_ == cancelFlag) self->unpackCancelled_.reset();
                if (generation != self->generation_) return;
                if (!unpacked) {
                    self->fail(unpacked.error());
                    return;
                }
                QFile::remove(archivePath);
                qCInfo(lcApp).noquote() << "installed" << self->current_.id << "into" << destDir;
                emit self->assetInstalled(self->current_.id);
                self->next();
            }, Qt::QueuedConnection);
        });
        return;
    }
#endif
    auto scratch = std::make_shared<QTemporaryDir>(cacheDir_ + u"/unpack-XXXXXX"_s);
    if (!scratch->isValid()) {
        fail(Error{ErrorCode::Io, u"Cannot make a folder to unpack %1 in."_s.arg(fileName())});
        return;
    }
    tarProcess_ = new QProcess(this);
    process::configureChild(*tarProcess_);
    const quint64 generation = generation_;
    connect(tarProcess_, &QProcess::finished, this, [this, scratch, generation](int exitCode, QProcess::ExitStatus status) {
        if (generation != generation_) return;
        QProcess *tar = std::exchange(tarProcess_, nullptr);
        const QString said = QString::fromUtf8(tar->readAllStandardError()).trimmed();
        tar->deleteLater();
        if (status != QProcess::NormalExit || exitCode != 0) {
            fail(Error{ErrorCode::Io, u"%1 could not be unpacked: %2"_s.arg(fileName(), said.isEmpty() ? u"tar failed"_s : said)});
            return;
        }
        for (const QString &member : current_.files) {
            const QString from = scratch->path() + u'/' + current_.archiveTop + u'/' + member;
            const QString to = dataDir_ + u'/' + current_.installDir + u'/' + QFileInfo(member).fileName();
            if (!QFileInfo::exists(from)) {
                fail(Error{ErrorCode::Parse, u"%1 does not contain %2."_s.arg(fileName(), member)});
                return;
            }
            if (const Result<void> moved = moveInto(from, to); !moved) {
                fail(moved.error());
                return;
            }
        }
        QFile::remove(partPath());
        qCInfo(lcApp).noquote() << "installed" << current_.id << "into" << dataDir_ + u'/' + current_.installDir;
        emit assetInstalled(current_.id);
        next();
    });
    connect(tarProcess_, &QProcess::errorOccurred, this, [this, generation](QProcess::ProcessError error) {
        if (generation != generation_ || error != QProcess::FailedToStart) return;
        QProcess *tar = std::exchange(tarProcess_, nullptr);
        tar->deleteLater();
        fail(Error{ErrorCode::NotSupported, u"tar is needed to unpack %1 and was not found (%2)."_s.arg(fileName(), tar_)});
    });
    QString tarProgram = tar_;
    QString archiveArg = partPath();
    QString destArg = scratch->path();
    QString flag = u"-xf"_s;
#ifdef Q_OS_WIN
    if (tarProgram == u"tar"_s) {
        const QString winTar =
            QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot", u"C:/Windows"_s)) + u"/System32/tar.exe"_s;
        if (QFileInfo::exists(winTar)) tarProgram = winTar;
    }
    archiveArg = QDir::toNativeSeparators(archiveArg);
    destArg = QDir::toNativeSeparators(destArg);
    if (fileName().endsWith(u".tar.bz2"_s, Qt::CaseInsensitive)) {
        flag = u"-xjf"_s;
    } else if (fileName().endsWith(u".tar.gz"_s, Qt::CaseInsensitive) || fileName().endsWith(u".tgz"_s, Qt::CaseInsensitive)) {
        flag = u"-xzf"_s;
    }
#endif
    tarProcess_->start(tarProgram, {flag, archiveArg, u"-C"_s, destArg});
}

void AssetDownloader::fail(const Error &error) {
    const QString id = current_.id;
    lastErrorAssetId_ = id;
    lastError_ = error;
    qCWarning(lcApp).noquote() << "download of" << id << "failed:" << error.message;
    if (part_.isOpen()) part_.close();
    cancel();
    emit failed(id, error);
}

} // namespace nexa
