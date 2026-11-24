// system/setup/AssetDownloader: the models fetched into the data folder — resumed, verified, unpacked.

#include "system/setup/AssetDownloader.h"

#include "FakeHttpServer.h"
#include "QtStringMakers.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#ifdef NEXA_HAVE_BZIP2
#include <bzlib.h>
#include <array>
#include <cstring>
#endif

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

constexpr int kWaitMs = 10'000;

QString sha256(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QByteArray body(int size) {
    QByteArray out;
    out.reserve(size);
    for (int i = 0; i < size; ++i) out.append(char('a' + i % 23));
    return out;
}

QByteArray readAll(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

struct Rig {
    Rig() : downloader(data.path()) {
        downloader.setCacheDir(cache.path());
        QObject::connect(&downloader, &AssetDownloader::finished, [this] { done = true; });
        QObject::connect(&downloader, &AssetDownloader::failed, [this](const QString &id, const Error &error) {
            failedId = id;
            failure = error;
        });
        QObject::connect(&downloader, &AssetDownloader::assetInstalled, [this](const QString &id) { installed.append(id); });
        QObject::connect(&downloader, &AssetDownloader::progress, [this](const QString &, qint64 received, qint64) { lastProgress = received; });
    }

    engineassets::Asset plain(const QByteArray &bytes, const QString &name = u"file.bin"_s) {
        engineassets::Asset asset;
        asset.id = u"test-"_s + name;
        asset.group = u"listening"_s;
        asset.url = server.baseUrl().toString() + u'/' + name;
        asset.bytes = bytes.size();
        asset.sha256 = sha256(bytes);
        asset.installDir = u"models"_s;
        asset.files = {name};
        return asset;
    }

    bool wait() { return QTest::qWaitFor([this] { return done || failure.has_value(); }, kWaitMs); }

    test::FakeHttpServer server;
    QTemporaryDir data;
    QTemporaryDir cache;
    AssetDownloader downloader;
    bool done{false};
    QString failedId;
    std::optional<Error> failure;
    QStringList installed;
    qint64 lastProgress{0};
};

} // namespace

TEST_CASE("A plain file downloads, verifies and lands in its folder") {
    Rig rig;
    const QByteArray bytes = body(30'000);
    rig.server.respond({.status = 200, .contentType = "application/octet-stream", .body = bytes, .honourRange = true});
    rig.downloader.start({rig.plain(bytes)});
    REQUIRE(rig.wait());
    CHECK_FALSE(rig.failure.has_value());
    CHECK(rig.installed == QStringList{u"test-file.bin"_s});
    CHECK(readAll(rig.data.path() + u"/models/file.bin"_s) == bytes);
    CHECK(rig.lastProgress == bytes.size());
    CHECK_FALSE(QFile::exists(rig.cache.path() + u"/file.bin.part"_s));
    CHECK_FALSE(rig.downloader.isRunning());
}

TEST_CASE("A part file resumes from where it stopped") {
    Rig rig;
    const QByteArray bytes = body(20'000);
    QFile part(rig.cache.path() + u"/file.bin.part"_s);
    REQUIRE(part.open(QIODevice::WriteOnly));
    part.write(bytes.left(5'000));
    part.close();
    rig.server.respond({.status = 200, .contentType = "application/octet-stream", .body = bytes, .honourRange = true});
    rig.downloader.start({rig.plain(bytes)});
    REQUIRE(rig.wait());
    CHECK_FALSE(rig.failure.has_value());
    REQUIRE(!rig.server.requestHeads().isEmpty());
    CHECK(rig.server.requestHeads().last().contains("Range: bytes=5000-"));
    CHECK(readAll(rig.data.path() + u"/models/file.bin"_s) == bytes);
}

TEST_CASE("A server that ignores the range starts the file over, and the result is still right") {
    Rig rig;
    const QByteArray bytes = body(12'000);
    QFile part(rig.cache.path() + u"/file.bin.part"_s);
    REQUIRE(part.open(QIODevice::WriteOnly));
    part.write("garbage that would spoil the file");
    part.close();
    rig.server.respond({.status = 200, .contentType = "application/octet-stream", .body = bytes, .honourRange = false});
    rig.downloader.start({rig.plain(bytes)});
    REQUIRE(rig.wait());
    CHECK_FALSE(rig.failure.has_value());
    CHECK(readAll(rig.data.path() + u"/models/file.bin"_s) == bytes);
}

TEST_CASE("A wrong hash removes the part and fails the asset in words") {
    Rig rig;
    const QByteArray bytes = body(8'000);
    rig.server.respond({.status = 200, .contentType = "application/octet-stream", .body = bytes, .honourRange = true});
    engineassets::Asset asset = rig.plain(bytes);
    asset.sha256 = QString(64, u'0');
    rig.downloader.start({asset});
    REQUIRE(rig.wait());
    REQUIRE(rig.failure.has_value());
    CHECK(rig.failure->code == ErrorCode::Parse);
    CHECK(rig.failure->message.contains(u"did not match its checksum"_s));
    CHECK(rig.failedId == u"test-file.bin"_s);
    CHECK_FALSE(QFile::exists(rig.cache.path() + u"/file.bin.part"_s));
    CHECK_FALSE(QFile::exists(rig.data.path() + u"/models/file.bin"_s));
    CHECK(rig.installed.isEmpty());
}

TEST_CASE("An archive unpacks and only the listed members are installed") {
    Rig rig;
    QTemporaryDir source;
    QDir().mkpath(source.path() + u"/pkg-1"_s);
    for (const char *name : {"a.txt", "b.txt", "skip.txt"}) {
        QFile file(source.path() + u"/pkg-1/"_s + QLatin1StringView(name));
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write(name);
    }
    QString tarProgram = u"tar"_s;
#ifdef Q_OS_WIN
    const QString winTar =
        QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot", u"C:/Windows"_s)) + u"/System32/tar.exe"_s;
    if (QFile::exists(winTar)) tarProgram = winTar;
#endif
    QProcess tar;
    tar.start(tarProgram, {u"-cjf"_s, source.path() + u"/pkg.tar.bz2"_s, u"-C"_s, source.path(), u"pkg-1"_s});
    REQUIRE(tar.waitForFinished(kWaitMs));
    REQUIRE(tar.exitCode() == 0);
    const QByteArray bytes = readAll(source.path() + u"/pkg.tar.bz2"_s);
    REQUIRE(!bytes.isEmpty());
    rig.server.respond({.status = 200, .contentType = "application/x-bzip2", .body = bytes, .honourRange = true});
    engineassets::Asset asset = rig.plain(bytes, u"pkg.tar.bz2"_s);
    asset.installDir = u"sherpa/kws"_s;
    asset.files = {u"a.txt"_s, u"b.txt"_s};
    asset.archiveTop = u"pkg-1"_s;
    rig.downloader.start({asset});
    REQUIRE(rig.wait());
    CHECK_FALSE(rig.failure.has_value());
    CHECK(readAll(rig.data.path() + u"/sherpa/kws/a.txt"_s) == "a.txt");
    CHECK(readAll(rig.data.path() + u"/sherpa/kws/b.txt"_s) == "b.txt");
    CHECK_FALSE(QFile::exists(rig.data.path() + u"/sherpa/kws/skip.txt"_s));
    CHECK_FALSE(QFile::exists(rig.cache.path() + u"/pkg.tar.bz2.part"_s));
    CHECK(QDir(rig.cache.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());   // the scratch folder is gone
}

TEST_CASE("Without tar an archive asset fails in words") {
    Rig rig;
    const QByteArray bytes = body(2'000);
    rig.server.respond({.status = 200, .contentType = "application/x-bzip2", .body = bytes, .honourRange = true});
    engineassets::Asset asset = rig.plain(bytes, u"pkg.tar.bz2"_s);
    asset.archiveTop = u"pkg-1"_s;
    rig.downloader.setTarProgram(u"/nonexistent/tar"_s);
    rig.downloader.start({asset});
    REQUIRE(rig.wait());
    REQUIRE(rig.failure.has_value());
    CHECK(rig.failure->code == ErrorCode::NotSupported);
    CHECK(rig.failure->message.contains(u"tar is needed"_s));
}

TEST_CASE("cancel() stops and leaves the part for next time; a stalled download times out in words") {
    Rig rig;
    const QByteArray bytes = body(50'000);
    rig.server.respond({.status = 200, .contentType = "application/octet-stream", .holdOpen = true, .body = bytes, .honourRange = true,
                        .sendOnly = 9'000});
    rig.downloader.setIdleTimeoutMs(60'000);
    rig.downloader.start({rig.plain(bytes)});
    REQUIRE(QTest::qWaitFor([&rig] { return rig.lastProgress > 0; }, kWaitMs));
    rig.downloader.cancel();
    CHECK_FALSE(rig.downloader.isRunning());
    CHECK(QFile(rig.cache.path() + u"/file.bin.part"_s).size() > 0);
    CHECK_FALSE(rig.done);
    CHECK_FALSE(rig.failure.has_value());

    Rig stalled;
    stalled.server.respond({.status = 200, .contentType = "application/octet-stream", .holdOpen = true, .body = bytes, .honourRange = true,
                            .sendOnly = 9'000});
    stalled.downloader.setIdleTimeoutMs(400);
    stalled.downloader.start({stalled.plain(bytes)});
    REQUIRE(stalled.wait());
    REQUIRE(stalled.failure.has_value());
    CHECK(stalled.failure->code == ErrorCode::Timeout);
    CHECK(stalled.failure->message.contains(u"stopped arriving"_s));
}

TEST_CASE("Several assets install in turn, and an empty list finishes at once") {
    Rig rig;
    const QByteArray bytes = body(1'000);
    rig.server.respond({.status = 200, .contentType = "application/octet-stream", .body = bytes, .honourRange = true});
    rig.downloader.start({rig.plain(bytes, u"one.bin"_s), rig.plain(bytes, u"two.bin"_s)});
    REQUIRE(rig.wait());
    CHECK(rig.installed == QStringList{u"test-one.bin"_s, u"test-two.bin"_s});
    Rig empty;
    empty.downloader.start({});
    CHECK(empty.done);
}

#ifdef NEXA_HAVE_BZIP2
TEST_CASE("A tar.bz2 archive unpacks in-process without needing an external tar binary") {
    const auto makeUstar = [](const QList<std::pair<QString, QByteArray>> &entries) {
        QByteArray tar;
        for (const auto &[path, content] : entries) {
            std::array<unsigned char, 512> hdr{};
            const QByteArray name = path.toUtf8();
            REQUIRE(name.size() < 100);
            std::memcpy(hdr.data(), name.constData(), size_t(name.size()));
            std::memcpy(&hdr[100], "0000644\0", 8);
            std::memcpy(&hdr[108], "0000000\0", 8);
            std::memcpy(&hdr[116], "0000000\0", 8);
            const QByteArray sizeOct = QByteArray::number(content.size(), 8).rightJustified(11, '0');
            std::memcpy(&hdr[124], sizeOct.constData(), 11);
            std::memcpy(&hdr[136], "00000000000\0", 12);
            std::memset(&hdr[148], ' ', 8);
            hdr[156] = '0';
            std::memcpy(&hdr[257], "ustar", 5);
            hdr[263] = '0';
            hdr[264] = '0';
            unsigned sum = 0;
            for (unsigned char b : hdr) sum += b;
            const QByteArray csumOct = QByteArray::number(sum, 8).rightJustified(6, '0');
            std::memcpy(&hdr[148], csumOct.constData(), 6);
            hdr[154] = '\0';
            hdr[155] = ' ';
            tar.append(reinterpret_cast<const char *>(hdr.data()), 512);
            tar.append(content);
            if (const qsizetype rem = content.size() % 512; rem != 0) tar.append(QByteArray(512 - rem, '\0'));
        }
        tar.append(QByteArray(1024, '\0'));
        return tar;
    };

    const QByteArray tarBytes = makeUstar({
        {u"pkg-top/a.txt"_s, QByteArray("hello-a")},
        {u"pkg-top/sub/b.txt"_s, QByteArray("hello-b")},
        {u"pkg-top/skip.txt"_s, QByteArray("ignored")},
    });
    unsigned int dstLen = unsigned(tarBytes.size() + tarBytes.size() / 100 + 600);
    QByteArray bz2(qsizetype(dstLen), '\0');
    REQUIRE(BZ2_bzBuffToBuffCompress(bz2.data(), &dstLen, const_cast<char *>(tarBytes.constData()),
                                     unsigned(tarBytes.size()), 1, 0, 0)
            == BZ_OK);
    bz2.truncate(qsizetype(dstLen));

    Rig rig;
    rig.server.respond({.status = 200, .contentType = "application/x-bzip2", .body = bz2, .honourRange = true});
    engineassets::Asset asset = rig.plain(bz2, u"inproc.tar.bz2"_s);
    asset.installDir = u"sherpa/zipvoice"_s;
    asset.files = {u"a.txt"_s, u"sub/b.txt"_s};
    asset.archiveTop = u"pkg-top"_s;
    rig.downloader.start({asset});
    REQUIRE(rig.wait());
    CHECK_FALSE(rig.failure.has_value());
    CHECK(readAll(rig.data.path() + u"/sherpa/zipvoice/a.txt"_s) == "hello-a");
    CHECK(readAll(rig.data.path() + u"/sherpa/zipvoice/b.txt"_s) == "hello-b");
    CHECK_FALSE(QFile::exists(rig.data.path() + u"/sherpa/zipvoice/skip.txt"_s));
    CHECK_FALSE(QFile::exists(rig.cache.path() + u"/inproc.tar.bz2.part"_s));
}
#endif

TEST_CASE("A server returning 416 drops the stale part file and restarts from zero") {
    const QByteArray bytes = body(6'000);
    QTcpServer server;
    REQUIRE(server.listen(QHostAddress::LocalHost, 0));
    int requests = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&server, &requests, &bytes] {
        while (QTcpSocket *sock = server.nextPendingConnection()) {
            auto buf = std::make_shared<QByteArray>();
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf, &requests, &bytes] {
                buf->append(sock->readAll());
                if (!buf->contains("\r\n\r\n")) return;
                ++requests;
                if (requests == 1 && buf->toLower().contains("range: bytes=")) {
                    sock->write("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                } else {
                    sock->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(bytes.size())
                                + "\r\nConnection: close\r\n\r\n");
                    sock->write(bytes);
                }
                sock->disconnectFromHost();
            });
        }
    });

    QTemporaryDir data, cache;
    AssetDownloader downloader(data.path());
    downloader.setCacheDir(cache.path());
    QFile part(cache.path() + u"/retry.bin.part"_s);
    REQUIRE(part.open(QIODevice::WriteOnly));
    part.write("stale");
    part.close();

    bool done = false;
    std::optional<Error> failure;
    QObject::connect(&downloader, &AssetDownloader::finished, [&done] { done = true; });
    QObject::connect(&downloader, &AssetDownloader::failed, [&failure](const QString &, const Error &e) { failure = e; });

    engineassets::Asset asset;
    asset.id = u"test-416"_s;
    asset.group = u"listening"_s;
    asset.url = u"http://127.0.0.1:%1/retry.bin"_s.arg(server.serverPort());
    asset.bytes = bytes.size();
    asset.sha256 = sha256(bytes);
    asset.installDir = u"models"_s;
    asset.files = {u"retry.bin"_s};
    downloader.start({asset});
    REQUIRE(QTest::qWaitFor([&] { return done || failure.has_value(); }, kWaitMs));
    CHECK_FALSE(failure.has_value());
    CHECK(done);
    CHECK(requests == 2);
    CHECK(readAll(data.path() + u"/models/retry.bin"_s) == bytes);
}

TEST_CASE("HTTP errors do not corrupt the .part file and lastError() records the failure until the next run") {
    Rig rig;
    const QByteArray prefix = body(1'000);
    QFile part(rig.cache.path() + u"/err.bin.part"_s);
    REQUIRE(part.open(QIODevice::WriteOnly));
    part.write(prefix);
    part.close();

    rig.server.respond({.status = 500, .contentType = "text/html", .body = "<html>server error</html>", .honourRange = false});
    engineassets::Asset asset = rig.plain(body(4'000), u"err.bin"_s);
    rig.downloader.start({asset});
    REQUIRE(rig.wait());
    REQUIRE(rig.failure.has_value());
    CHECK(rig.downloader.lastErrorAssetId() == u"test-err.bin"_s);
    REQUIRE(rig.downloader.lastError().has_value());
    CHECK(readAll(rig.cache.path() + u"/err.bin.part"_s) == prefix);

    rig.downloader.clearLastError();
    CHECK(rig.downloader.lastErrorAssetId().isEmpty());
    CHECK_FALSE(rig.downloader.lastError().has_value());
}

TEST_CASE("AssetDownloader emits started on start() and cancelled on cancel()") {
    Rig rig;
    QSignalSpy started(&rig.downloader, &AssetDownloader::started);
    QSignalSpy cancelled(&rig.downloader, &AssetDownloader::cancelled);
    rig.server.respond({.status = 200, .body = body(4'096)});
    rig.downloader.start({rig.plain(body(4'096), u"sig.bin"_s)});
    CHECK(started.count() == 1);
    CHECK(rig.downloader.isRunning());
    rig.downloader.cancel();
    CHECK(cancelled.count() == 1);
    CHECK_FALSE(rig.downloader.isRunning());
    rig.downloader.cancel();    // cancelling while idle does not emit again
    CHECK(cancelled.count() == 1);
}
