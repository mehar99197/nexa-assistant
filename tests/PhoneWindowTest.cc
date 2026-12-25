// android/PhoneWindow — the phone app's screens, driven the way a thumb would, against the real
// server on this machine: pairing by code, the conversation both ways, cancel, forgetting the PC,
// and trust on first use over TLS with the fingerprint dialog.

#include "ChatPage.h"
#include "LivePage.h"
#include "PairPage.h"
#include "PhoneLiveController.h"
#include "PhoneSettings.h"
#include "PhoneWindow.h"
#include "Recorder.h"
#include "SpeechPlayer.h"
#include "core/ai/ILiveSession.h"
#include "remote/IRemoteHost.h"
#include "remote/PairingManager.h"
#include "remote/RemoteClient.h"
#include "remote/RemoteServer.h"
#include "remote/TlsIdentity.h"
#include "ui/NexaTheme.h"

#include "QtStringMakers.h"

#include "remote/RemoteRoutes.h"
#include "ui/ElidedLabel.h"

#include <QAbstractButton>
#include <QApplication>
#include <QBuffer>
#include <QFrame>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class FakeHost : public IRemoteHost {
public:
    bool isBusy() const override { return false; }
    void submit(const QString &text, const QString &source) override { submitted.append(source + u": "_s + text); }
    void submitWithAttachments(const QString &text, const QString &source, const QStringList &savedPaths) override {
        submitted.append(source + u": "_s + text);
        uploadedPaths.append(savedPaths);
    }
    QString attachmentDir() const override { return uploadDir; }
    void cancel() override { ++cancels; }
    void transcribe(const QByteArray &, std::function<void(Result<QString>)> done) override {
        done(u"open the calculator"_s);
    }
    bool canTranscribe() const override { return true; }
    void renderSpeech(const QString &, std::function<void(Result<QByteArray>)> done) override {
        done(QByteArrayLiteral("RIFF-fake-wav"));
    }

    void unlock() override { ++unlocks; }
    void answer(quint64 id, bool allow) override { answers.append(u"%1:%2"_s.arg(id).arg(allow ? u"yes"_s : u"no"_s)); }

    remote::LiveState liveState() const override { return live; }
    QByteArray liveFrameJpeg() const override { return live.active ? frameJpeg : QByteArray(); }
    QString liveOverlayJson() const override { return live.active ? overlayJson : QString(); }
    void handleLiveAction(const QString &action, const QString &arg, quint64 id, bool allow) override {
        liveActions.append(u"%1|%2|%3|%4"_s.arg(action, arg).arg(id).arg(allow ? 1 : 0));
    }

    QStringList submitted;
    QString uploadDir;
    QStringList uploadedPaths;
    int cancels{0};
    int unlocks{0};
    QStringList answers;
    remote::LiveState live;
    QByteArray frameJpeg;
    QString overlayJson;
    QStringList liveActions;
};

class ScriptedPhoneLiveSession : public ILiveSession {
public:
    explicit ScriptedPhoneLiveSession(QObject *parent = nullptr) : ILiveSession(parent) {}

    void connectSession(const LiveSessionConfig &config) override {
        lastConfig = config;
        status_ = LiveSessionStatus::Ready;
        emit statusChanged(status_);
        emit connected();
    }
    void disconnectSession() override {
        status_ = LiveSessionStatus::Disconnected;
        emit statusChanged(status_);
        emit disconnected();
    }
    LiveSessionStatus status() const override { return status_; }
    QString providerName() const override { return u"FakeGeminiLive"_s; }
    void sendAudioPcm16k(const QByteArray &pcm) override { audioSent.append(pcm); }
    void sendVideoFrameJpeg(const QByteArray &jpeg) override { videoSent.append(jpeg); }
    void sendUserText(const QString &text, bool endOfTurn) override {
        textsSent.append(u"%1:%2"_s.arg(text).arg(endOfTurn ? 1 : 0));
    }
    void sendToolResponse(const QString &, const QString &, const QString &, bool,
                          const std::optional<ImageAttachment> &) override {}
    void interrupt() override {
        ++interrupts;
        emit interrupted();
    }

    LiveSessionConfig lastConfig;
    LiveSessionStatus status_{LiveSessionStatus::Disconnected};
    QList<QByteArray> audioSent;
    QList<QByteArray> videoSent;
    QStringList textsSent;
    int interrupts{0};
};

int freePortPair() {
    for (int attempt = 0; attempt < 50; ++attempt) {
        QTcpServer probe;
        if (!probe.listen(QHostAddress::LocalHost, 0)) continue;
        const int port = probe.serverPort();
        probe.close();
        QTcpServer first;
        QTcpServer second;
        if (port < 65000 && first.listen(QHostAddress::Any, quint16(port))
            && second.listen(QHostAddress::LocalHost, quint16(port + 1))) {
            return port;
        }
    }
    return 0;
}

struct Fixture {
    Fixture()
        : pairing(directory.filePath(u"devices.json"_s)), tls(directory.filePath(u"tls"_s)),
          server(&pairing, &host, &tls), settings(directory.filePath(u"phone.ini"_s)),
          window(&settings, &client, &recorder, &player) {
        // The look the app runs with, so the screens (and their pictures) are the real ones.
        NexaTheme::apply(qApp, ThemeScheme::Dark);
        window.setScheme(ThemeScheme::Dark);
        pages = window.findChild<QStackedWidget *>();
        pair = window.findChild<PairPage *>();
        chat = window.findChild<ChatPage *>();
        for (QLineEdit *field : pair->findChildren<QLineEdit *>()) {
            if (field->placeholderText().contains(u"7777"_s)) address = field;
            else if (field->placeholderText().contains(u"code"_s, Qt::CaseInsensitive)) code = field;
            else name = field;
        }
        pairButton = pair->findChild<QPushButton *>();
        messages = chat->findChild<QListWidget *>();
        input = chat->findChild<QLineEdit *>();
        status = chat->findChild<QLabel *>(u"statusPill"_s);
        send = chat->findChild<QAbstractButton *>(u"send"_s);
        talk = chat->findChild<QWidget *>(u"talk"_s);
    }

    bool start() {
        port = freePortPair();
        if (port == 0) return false;
        bool done = false;
        server.start(port, [&done](Result<QString>) { done = true; });
        return QTest::qWaitFor([&done] { return done; }, 30'000) && server.isRunning();
    }

    bool wired() const {
        return pages && pair && chat && address && code && name && pairButton && messages && input && status && send && talk;
    }
    QString pairError() const { return pair->findChildren<QLabel *>().last()->text(); }
    void clickPair() { QTest::mouseClick(pairButton, Qt::LeftButton); }
    bool onChat() const { return pages->currentWidget() == chat && client.isOnline(); }
    QStringList shown() const {
        QStringList lines;
        for (int i = 0; i < messages->count(); ++i) lines.append(messages->item(i)->text());
        return lines;
    }

    QTemporaryDir directory;
    PairingManager pairing;
    TlsIdentity tls;
    FakeHost host;
    RemoteServer server;
    PhoneSettings settings;
    RemoteClient client;
    Recorder recorder;
    SpeechPlayer player;
    PhoneWindow window;
    int port{0};

    QStackedWidget *pages{nullptr};
    PairPage *pair{nullptr};
    ChatPage *chat{nullptr};
    QLineEdit *address{nullptr};
    QLineEdit *code{nullptr};
    QLineEdit *name{nullptr};
    QPushButton *pairButton{nullptr};
    QListWidget *messages{nullptr};
    QLineEdit *input{nullptr};
    QLabel *status{nullptr};
    QAbstractButton *send{nullptr};
    QWidget *talk{nullptr};             // the Talk button is the Nexa core, not a QPushButton
};

bool haveOpenssl() {
    return !QStandardPaths::findExecutable(u"openssl"_s).isEmpty();
}

// NEXA_TEST_SCREENSHOTS=<dir>: keep a picture of each screen as the test saw it, to look at.
void snapshot(QWidget &widget, const QString &name) {
    const QString directory = qEnvironmentVariable("NEXA_TEST_SCREENSHOTS");
    if (directory.isEmpty()) return;
    QTest::qWait(50);   // a label that just changed is laid out again on the next turn of the loop
    widget.grab().save(directory + u'/' + name + u".png"_s);
}

} // namespace

TEST_CASE("The phone app pairs, chats, cancels and forgets, through adb's plain loopback") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    f.window.show();
    f.window.start();
    CHECK(f.pages->currentWidget() == f.pair);
    CHECK(f.name->text().startsWith(u"Nexa app on "_s));

    f.address->setText(u"not a host:port:junk"_s);
    f.code->setText(u"123456"_s);
    f.clickPair();
    CHECK(f.pairError().contains(u"not an address"_s));
    snapshot(f.window, u"phone-pair"_s);

    // No code is open on the PC: Nexa says no, and the phone stays unpaired.
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return !f.pairError().isEmpty(); }, 10'000));
    CHECK(f.pages->currentWidget() == f.pair);
    CHECK_FALSE(f.settings.isPaired());

    // The right code: paired under the name given, connected, and told Nexa can hear.
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.name->setText(u"Test phone"_s);
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));
    CHECK(f.settings.isPaired());
    CHECK(f.settings.token() == f.client.token());
    // Plain HTTP over adb shows no certificate; the PC's welcome hands over its fingerprint (for Tailscale's HTTPS),
    // taken because adb is the phone's own loopback.
    CHECK(QTest::qWaitFor([&f] { return f.settings.fingerprint() == f.server.fingerprint(); }, 5000));
    CHECK(static_cast<ElidedLabel *>(f.status)->fullText() == u"Your PC · connected"_s);
    REQUIRE(f.pairing.devices().size() == 1);
    CHECK(f.pairing.devices().first().name == u"Test phone"_s);
    CHECK(QTest::qWaitFor([&f] { return f.talk->isVisibleTo(f.chat); }, 5000));

    // Typed: reaches Nexa as the phone's, and the line empties.
    QTest::keyClicks(f.input, u"open firefox"_s);
    QTest::keyClick(f.input, Qt::Key_Return);
    CHECK(QTest::qWaitFor([&f] { return f.host.submitted == QStringList{u"phone: open firefox"_s}; }, 5000));
    CHECK(f.input->text().isEmpty());

    // The conversation, whoever started it, streamed into the list.
    f.server.onUserMessage(u"volume 30"_s);
    f.server.onReplyStarted(u"gui"_s);
    f.server.onReplyDelta(u"Do"_s);
    f.server.onReplyDelta(u"ne."_s);
    f.server.onReplyStep(u"set_volume — 30% · 3 ms"_s, true);
    f.server.onReplyFinished(u"stop"_s);
    REQUIRE(QTest::qWaitFor([&f] { return f.messages->count() >= 3; }, 5000));
    CHECK(f.shown() == QStringList{u"volume 30"_s, u"Done."_s, u"set_volume — 30% · 3 ms"_s});

    // A failure is a line of its own, and does not run into the next reply.
    f.server.onReplyStarted(u"gui"_s);
    f.server.onReplyFailed(u"The model is not answering."_s);
    REQUIRE(QTest::qWaitFor([&f] { return f.messages->count() >= 4; }, 5000));
    CHECK(f.shown().last() == u"The model is not answering."_s);
    f.server.onReplyStarted(u"gui"_s);
    f.server.onReplyDelta(u"Again."_s);
    REQUIRE(QTest::qWaitFor([&f] { return f.messages->count() >= 5; }, 5000));
    CHECK(f.shown().last() == u"Again."_s);
    f.server.onReplyFinished(u"stop"_s);

    // Busy: the send button becomes Stop, and Stop cancels.
    f.server.onBusyChanged(true);
    REQUIRE(QTest::qWaitFor([&f] { return f.send->property("busy").toBool(); }, 5000));
    CHECK(f.send->toolTip() == u"Stop"_s);
    snapshot(f.window, u"phone-chat"_s);
    QTest::mouseClick(f.send, Qt::LeftButton);
    CHECK(QTest::qWaitFor([&f] { return f.host.cancels == 1; }, 5000));
    f.server.onBusyChanged(false);
    CHECK(QTest::qWaitFor([&f] { return !f.send->property("busy").toBool(); }, 5000));

    // The core on the phone shows the PC's state, by name as well as by colour.
    f.server.onCoreChanged(u"act"_s, {u"pc"_s, u"tools"_s});
    QLabel *stateTitle = f.chat->findChild<QLabel *>(u"stateTitle"_s);
    REQUIRE(stateTitle);
    CHECK(QTest::qWaitFor([stateTitle] { return stateTitle->text() == u"Acting"_s; }, 5000));
    f.server.onCoreChanged(u"idle"_s, {});
    CHECK(QTest::qWaitFor([stateTitle] { return stateTitle->text() == u"Ready"_s; }, 5000));

    // Forgetting the PC: unpaired here, gone from Nexa's count, back to the first screen.
    emit f.chat->forgetRequested();
    CHECK(f.pages->currentWidget() == f.pair);
    CHECK_FALSE(f.settings.isPaired());
    CHECK(f.messages->count() == 0);
    CHECK(QTest::qWaitFor([&f] { return f.server.clientCount() == 0; }, 5000));
}

TEST_CASE("Handed the address and the code by the PC, the phone app pairs by itself") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    f.window.show();
    f.window.start();
    CHECK(f.pages->currentWidget() == f.pair);

    // What app/PhoneLink puts in the launch intent: the adb address, the code, a name.
    f.pairing.startPairing();
    f.window.pairWith(u"localhost:%1"_s.arg(f.port + 1), f.pairing.code(), u"Nexa app on Test phone"_s);
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));
    CHECK(f.settings.isPaired());
    REQUIRE(f.pairing.devices().size() == 1);
    CHECK(f.pairing.devices().first().name == u"Nexa app on Test phone"_s);
    CHECK(f.pairing.code().isEmpty());       // spent

    // A wrong code leaves it on the pairing page, saying so.
    f.window.pairWith(u"localhost:%1"_s.arg(f.port + 1), u"000000"_s, {});
    REQUIRE(QTest::qWaitFor([&f] { return !f.pairError().isEmpty(); }, 10'000));
    CHECK(f.pages->currentWidget() == f.pair);
}

TEST_CASE("Over the network the phone app shows Nexa's fingerprint and trusts it once") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    const QString lan = RemoteServer::lanAddress();
    if (lan.isEmpty()) SKIP("this machine has no network address to reach itself by");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    f.window.show();
    f.window.start();
    f.pairing.startPairing();
    f.address->setText(u"%1:%2"_s.arg(lan).arg(f.port));
    f.code->setText(f.pairing.code());

    // The trust screen opens in-window (no floating QMessageBox): verify the full fingerprint is shown and clickable.
    f.clickPair();
    auto *trustPage = f.window.findChild<QWidget *>(u"trustPage"_s);
    auto *trustFingerprint = f.window.findChild<QPlainTextEdit *>(u"trustFingerprintEdit"_s);
    auto *trustConfirm = f.window.findChild<QPushButton *>(u"trustConfirmButton"_s);
    REQUIRE(trustPage);
    REQUIRE(trustFingerprint);
    REQUIRE(trustConfirm);
    REQUIRE(QTest::qWaitFor([&] { return f.pages->currentWidget() == trustPage; }, 10'000));
    CHECK(trustFingerprint->toPlainText().contains(f.server.fingerprint()));
    QTest::mouseClick(trustConfirm, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 20'000));
    CHECK(f.settings.fingerprint() == f.server.fingerprint());
    CHECK(f.settings.endpoint().tls);
    CHECK(f.settings.endpoint().host == lan);
    CHECK(f.settings.endpoint().port == f.port);

    // Next time the certificate is known: straight in, no trust prompt.
    f.client.disconnectFromNexa();
    CHECK(QTest::qWaitFor([&f] { return f.server.clientCount() == 0; }, 5000));
    f.window.start();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));
    CHECK(f.pages->currentWidget() == f.chat);
}

TEST_CASE("The phone app shows the PC locked, unlocks it, and answers the question a task waits on") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    f.window.show();
    f.window.start();
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));

    QFrame *bar = f.chat->findChild<QFrame *>(u"lockBar"_s);
    QPushButton *unlock = f.chat->findChild<QPushButton *>(u"unlockButton"_s);
    REQUIRE(bar);
    REQUIRE(unlock);
    CHECK_FALSE(bar->isVisibleTo(f.chat));
    f.server.onLockChanged(true, u"Keyboard and mouse locked until “sort the photos” is done."_s);
    REQUIRE(QTest::qWaitFor([bar, &f] { return bar->isVisibleTo(f.chat); }, 5000));
    CHECK(f.chat->findChild<QLabel *>(u"lockText"_s)->text().contains(u"sort the photos"_s));

    f.server.onApprovalAsked(7, u"CODE-02"_s, u"run_command"_s, u"Run this command? rm -r ~/Downloads/duplicates"_s);
    REQUIRE(QTest::qWaitFor([&f] { return f.chat->findChild<QPushButton *>(u"deny"_s) != nullptr; }, 5000));
    snapshot(f.window, u"phone-hardcore"_s);

    QTest::mouseClick(f.chat->findChild<QPushButton *>(u"deny"_s), Qt::LeftButton);
    CHECK(QTest::qWaitFor([&f] { return f.host.answers == QStringList{u"7:no"_s}; }, 5000));
    f.server.onApprovalSettled(7, false);
    CHECK(QTest::qWaitFor([&f] { return f.chat->findChild<QPushButton *>(u"deny"_s) == nullptr; }, 5000));

    QTest::mouseClick(unlock, Qt::LeftButton);
    CHECK(QTest::qWaitFor([&f] { return f.host.unlocks == 1; }, 5000));
    f.server.onLockChanged(false, {});
    CHECK(QTest::qWaitFor([bar, &f] { return !bar->isVisibleTo(f.chat); }, 5000));
}

TEST_CASE("On a phone 360 pixels wide every control stays on the screen") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    // The OnePlus Nord N100: 720 × 1600 at density 320, so 360 × 800 for the layout.
    f.window.resize(360, 800);
    f.window.show();
    f.window.start();
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.name->setText(u"Nexa app on BE2012"_s);
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));
    QTest::qWait(100);

    CHECK(f.chat->minimumSizeHint().width() <= 360);
    CHECK(f.window.width() == 360);
    const auto onScreen = [&f](QWidget *widget) {
        const QRect box(widget->mapTo(&f.window, QPoint(0, 0)), widget->size());
        INFO(widget->objectName().toStdString() << " at " << box.x() << "," << box.y() << " " << box.width() << "x"
                                                << box.height());
        return QRect(0, 0, f.window.width(), f.window.height()).contains(box);
    };
    CHECK(onScreen(f.send));
    CHECK(onScreen(f.input));
    CHECK(onScreen(f.status));
    CHECK(onScreen(f.chat->findChild<QWidget *>(u"moreButton"_s)));
    snapshot(f.window, u"phone-360"_s);

    // Locked by hardcore mode, with a question: the bar and the card fit too.
    f.server.onLockChanged(true, u"Keyboard and mouse locked until “sort the photos in Downloads by year” is done."_s);
    f.server.onApprovalAsked(7, u"CODE-02"_s, u"run_command"_s, u"Run this command? rm -r ~/Downloads/duplicates"_s);
    REQUIRE(QTest::qWaitFor([&f] { return f.chat->findChild<QPushButton *>(u"deny"_s) != nullptr; }, 5000));
    QTest::qWait(100);
    CHECK(f.chat->minimumSizeHint().width() <= 360);
    CHECK(onScreen(f.chat->findChild<QPushButton *>(u"unlockButton"_s)));
    CHECK(onScreen(f.chat->findChild<QPushButton *>(u"deny"_s)));
    snapshot(f.window, u"phone-360-locked"_s);

    // Worst-case 360 px width stress across both voice == false and voice == true, with active Hub badge
    // ("Hub · 2/3"), active Live indicator ("● Live"), hands-free voice hint, long unbroken alert/attachment
    // strings, mobile finger-sized QSS overrides (android/main.cc), and mono remote theme.
    const QString baseAppCss = qApp->styleSheet();
    const auto restoreCss = qScopeGuard([&baseAppCss] { qApp->setStyleSheet(baseAppCss); });
    qApp->setStyleSheet(baseAppCss
                        + u"\nQPushButton { min-height: 44px; padding: 0 16px; }"
                          "QLineEdit { min-height: 40px; }"
                          "QToolButton#moreButton { min-height: 44px; min-width: 44px; }"_s);

    auto *hubBtn = f.chat->findChild<QPushButton *>(u"hubButton"_s);
    auto *liveBtn = f.chat->findChild<QPushButton *>(u"liveButton"_s);
    auto *moreBtn = f.chat->findChild<QToolButton *>(u"moreButton"_s);
    REQUIRE(hubBtn != nullptr);
    REQUIRE(liveBtn != nullptr);
    REQUIRE(moreBtn != nullptr);

    remote::MissionSnapshot runningSnap;
    runningSnap.running = 2;
    runningSnap.queued = 1;
    f.chat->setMissionSnapshot(runningSnap);
    f.chat->setProactiveItems({
        remote::RemoteProactiveItem{.id = u"t1"_s, .kind = u"timer"_s, .label = u"Tea"_s, .enabled = true},
        remote::RemoteProactiveItem{.id = u"t2"_s, .kind = u"timer"_s, .label = u"Pasta"_s, .enabled = true},
        remote::RemoteProactiveItem{.id = u"w1"_s, .kind = u"watcher"_s, .label = u"Build"_s, .enabled = true},
    });
    CHECK(hubBtn->text() == u"Hub · 2/3"_s);
    f.chat->setLiveActive(true);
    CHECK(liveBtn->text() == u"● Live"_s);
    f.chat->showProactiveAlert(remote::RemoteProactiveAlert{
        .itemId = u"w1"_s,
        .kind = u"watcher"_s,
        .title = u"https://very-long-unbroken-staging-service-hostname.internal.example.com/healthz"_s,
        .message = u"endpoint_check_failed_without_spaces_on_narrow_phone_viewport"_s,
    });
    f.chat->addPendingFiles({
        u"/tmp/very_long_attached_diagnostic_bundle_filename_2026_12_25.tar.gz"_s,
        u"/tmp/second_attachment_notes.txt"_s,
        u"/tmp/third_attachment_trace.log"_s,
    });

    for (const bool voice : {false, true}) {
        INFO("voice=" << voice);
        f.chat->setVoiceAvailable(voice);
        f.chat->setHandsFree(voice);
        QTest::qWait(30);
        CHECK(f.chat->minimumSizeHint().width() <= 360);
        CHECK(onScreen(f.status));
        CHECK(onScreen(hubBtn));
        CHECK(onScreen(liveBtn));
        CHECK(onScreen(moreBtn));
        CHECK(onScreen(f.input));
        CHECK(onScreen(f.send));

        for (const int tab : {0, 1, 2}) {
            f.chat->openHub(tab);
            QTest::qWait(15);
            CHECK(f.chat->minimumSizeHint().width() <= 360);
        }
        f.chat->closeMore();
        QTest::mouseClick(moreBtn, Qt::LeftButton);
        QTest::qWait(15);
        CHECK(f.chat->minimumSizeHint().width() <= 360);
        f.chat->closeMore();
    }

    // Remote mono theme with maximum corner radius still fits 360 px cleanly in both voice configurations.
    remote::ThemeStyle monoStyle;
    monoStyle.fontFace = u"mono"_s;
    monoStyle.radius = 22;
    f.chat->applyRemoteTheme(monoStyle);
    for (const bool voice : {false, true}) {
        f.chat->setVoiceAvailable(voice);
        QTest::qWait(20);
        CHECK(f.chat->minimumSizeHint().width() <= 360);
        CHECK(onScreen(moreBtn));
    }
    f.chat->clearPendingFiles();
    f.chat->dismissProactiveAlert();
}

TEST_CASE("The pairing page fits a phone 360 pixels wide") {
    Fixture f;
    REQUIRE(f.wired());
    f.window.resize(360, 800);
    f.window.show();
    f.window.start();
    QTest::qWait(100);
    CHECK(f.pair->minimumSizeHint().width() <= 360);
    CHECK(f.window.width() == 360);
    const QRect button(f.pairButton->mapTo(&f.window, QPoint(0, 0)), f.pairButton->size());
    CHECK(QRect(0, 0, 360, 800).contains(button));
    snapshot(f.window, u"phone-360-pair"_s);
}

TEST_CASE("With the keyboard up, the page is short and the core moves beside its title instead of over it") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    f.window.resize(360, 800);
    f.window.show();
    f.window.start();
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));
    // The OnePlus Nord N100 with its keyboard up: about 360 × 450 left for the app. Android fixes the window's size
    // (an offscreen window would grow back to its layout's minimum instead), so the test does too.
    f.window.setFixedSize(360, 450);
    // Laid out again once the resize has gone through (the presence turns into a row on the next turn of the loop).
    const auto sendInside = [&f] {
        return QRect(0, 0, 360, 450).contains(QRect(f.send->mapTo(&f.window, QPoint(0, 0)), f.send->size()));
    };
    const bool settled = QTest::qWaitFor([&f, &sendInside] { return f.window.height() == 450 && sendInside(); }, 5000);
    INFO("window " << f.window.width() << "x" << f.window.height() << ", smallest " << f.window.minimumSizeHint().width()
                   << "x" << f.window.minimumSizeHint().height() << ", chat smallest " << f.chat->minimumSizeHint().height()
                   << ", messages " << f.messages->count());
    REQUIRE(settled);
    auto *core = f.chat->findChild<QWidget *>(u"core"_s);
    auto *title = f.chat->findChild<QLabel *>(u"stateTitle"_s);
    REQUIRE(core);
    REQUIRE(title);
    const QRect coreBox(core->mapTo(f.chat, QPoint(0, 0)), core->size());
    const QRect titleBox(title->mapTo(f.chat, QPoint(0, 0)), title->size());
    CHECK_FALSE(coreBox.intersects(titleBox));
    CHECK(core->height() <= 80);
    CHECK(f.chat->minimumSizeHint().height() <= 450);
    CHECK(sendInside());
    snapshot(f.window, u"phone-360-keyboard"_s);
    // The keyboard goes: the large presence comes back while there is no conversation.
    f.window.setFixedSize(360, 800);
    CHECK(QTest::qWaitFor([core] { return core->height() >= 150; }, 5000));
}

TEST_CASE("Connected over adb, the phone app keeps every way to the PC and its certificate, and says the way it uses") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    f.server.setRoutes({{RemoteRoute::Kind::Tailscale, u"https://100.101.102.103:%1"_s.arg(f.port)},
                        {RemoteRoute::Kind::Cloudflare, u"https://nexa.nexacodesolutions.online"_s}});
    f.window.show();
    f.window.start();
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));      // over adb: plain, on the phone's own loopback
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));
    REQUIRE(QTest::qWaitFor([&f] { return f.settings.routes().size() == 2; }, 5000));
    const QList<RemoteRoute> kept = f.settings.routes();
    CHECK(std::any_of(kept.cbegin(), kept.cend(), [](const RemoteRoute &r) { return r.kind == RemoteRoute::Kind::Tailscale; }));
    CHECK(std::any_of(kept.cbegin(), kept.cend(), [](const RemoteRoute &r) { return r.kind == RemoteRoute::Kind::Cloudflare; }));
    CHECK(f.settings.fingerprint() == f.server.fingerprint());     // taken over adb, for Tailscale's HTTPS
    CHECK(static_cast<ElidedLabel *>(f.status)->fullText() == u"Your PC · connected"_s);

    // Away, through Tailscale: the pill says so.
    emit f.client.connectedVia(u"Tailscale"_s);
    CHECK(static_cast<ElidedLabel *>(f.status)->fullText() == u"Your PC · connected · via Tailscale"_s);
}

TEST_CASE("PhoneWindow syncs PC theme/design tokens and uploads file attachments") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    f.host.uploadDir = f.directory.filePath(u"phone-uploads"_s);
    REQUIRE(f.wired());
    REQUIRE(f.start());

    remote::ThemeStyle theme;
    theme.themeId = u"ember"_s;
    theme.designId = u"cards"_s;
    theme.ground = u"#120e0c"_s;
    theme.panel = u"#1d1612"_s;
    theme.line = u"#362822"_s;
    theme.text = u"#f5e9e2"_s;
    theme.idle = u"#ff7b54"_s;
    theme.onAccent = u"#120e0c"_s;
    theme.bubbleStyle = u"cards"_s;
    theme.fontFace = u"mono"_s;
    theme.radius = 8;
    f.server.setTheme(theme);

    f.window.show();
    f.window.start();
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));

    // Welcome theme synced onto ChatPage stylesheet + delegate.
    REQUIRE(QTest::qWaitFor([&f] { return f.chat->styleSheet().contains(u"#120e0c"_s); }, 5'000));

    // Attach a sample file and submit.
    const QString samplePath = f.directory.filePath(u"report.txt"_s);
    QFile sample(samplePath);
    REQUIRE(sample.open(QIODevice::WriteOnly));
    sample.write("phone attached bytes");
    sample.close();

    f.chat->addPendingFiles({samplePath});
    REQUIRE(f.chat->pendingFiles().size() == 1);
    const QList<QToolButton *> chips = f.chat->findChildren<QToolButton *>(u"attachmentChip"_s);
    REQUIRE(chips.size() == 1);
    QTest::mouseClick(chips.first(), Qt::LeftButton);
    QTest::qWait(20);
    CHECK(f.chat->pendingFiles().isEmpty());

    f.chat->addPendingFiles({samplePath});
    CHECK(f.chat->pendingFiles().size() == 1);
    f.input->setText(u"read my report"_s);
    QTest::mouseClick(f.send, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&f] { return f.host.uploadedPaths.size() == 1; }, 5'000));
    CHECK(QFileInfo(f.host.uploadedPaths.first()).fileName() == u"report.txt"_s);
    CHECK(f.host.submitted.last() == u"phone: read my report"_s);

    f.server.onUserMessageFrom(u"read my report"_s, u"phone"_s, u"report.txt (20 B)"_s);
    REQUIRE(QTest::qWaitFor([&f] { return !f.shown().isEmpty(); }, 5'000));
    CHECK(f.shown().last().contains(u"report.txt (20 B)"_s));

    // Hands-free voice follow-up switch via in-window More sheet updates ChatPage state and hint.
    f.chat->setVoiceAvailable(true);
    CHECK_FALSE(f.chat->isHandsFree());
    auto *moreBtn = f.chat->findChild<QToolButton *>(u"moreButton"_s);
    auto *handsFreeBtn = f.chat->findChild<QPushButton *>(u"handsFreeButton"_s);
    auto *moreBackBtn = f.chat->findChild<QToolButton *>(u"moreBackButton"_s);
    REQUIRE(moreBtn != nullptr);
    REQUIRE(handsFreeBtn != nullptr);
    REQUIRE(moreBackBtn != nullptr);
    QTest::mouseClick(moreBtn, Qt::LeftButton);
    CHECK(f.chat->isMoreOpen());
    QTest::mouseClick(handsFreeBtn, Qt::LeftButton);
    CHECK(f.chat->isHandsFree());
    QTest::mouseClick(moreBackBtn, Qt::LeftButton);
    CHECK_FALSE(f.chat->isMoreOpen());
    const auto *talkHint = f.chat->findChild<QLabel *>(u"talkHint"_s);
    REQUIRE(talkHint != nullptr);
    CHECK(talkHint->text().contains(u"Hands-free on"_s));
}

TEST_CASE("PhoneWindow runs paired PC Nexa Live with live screen mirror, overlays, steering, approvals, and takeover",
          "[live][android]") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());

    // Prepare a real tiny JPEG frame for /api/live/frame.
    QImage sampleImg(160, 90, QImage::Format_RGB888);
    sampleImg.fill(QColor(0x18, 0x24, 0x36));
    QBuffer buf(&f.host.frameJpeg);
    buf.open(QIODevice::WriteOnly);
    REQUIRE(sampleImg.save(&buf, "JPEG", 80));

    f.window.show();
    f.window.start();
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));

    // Privacy gate: while PC Live Mode is OFF, /api/live/frame must fail (404).
    bool privacyChecked = false;
    bool privacyBlocked = false;
    f.client.fetchLiveFrame([&](Result<QByteArray> res) {
        privacyChecked = true;
        privacyBlocked = !res.isOk();
    });
    REQUIRE(QTest::qWaitFor([&] { return privacyChecked; }, 5'000));
    CHECK(privacyBlocked);

    // Tapping Live in ChatPage header switches to LivePage and asks PC to enter Live Mode.
    auto *liveBtn = f.chat->findChild<QPushButton *>(u"liveButton"_s);
    auto *livePage = f.window.findChild<LivePage *>();
    REQUIRE(liveBtn != nullptr);
    REQUIRE(livePage != nullptr);
    QTest::mouseClick(liveBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&f] { return !f.host.liveActions.isEmpty(); }, 5'000));
    CHECK(f.pages->currentWidget() == livePage);
    CHECK(f.host.liveActions.first().startsWith(u"enter|"_s));

    // Simulate PC entering Live Mode in Guide mode with a guided target, overlay JSON, and frame.
    remote::LiveState st;
    st.active = true;
    st.phase = u"guiding"_s;
    st.mode = u"guide"_s;
    st.engine = u"gemini-live"_s;
    st.engineLabel = u"Gemini Live"_s;
    st.inputMode = u"voice"_s;
    st.ticker = u"Look at the Settings icon"_s;
    st.guidedAvailable = true;
    st.guidedLabel = u"Settings"_s;
    st.geminiAvailable = true;
    f.host.live = st;
    f.host.overlayJson =
        uR"({"watchBorder":true,"watchBadge":"LIVE · GUIDE","canvasW":160,"canvasH":90,"items":[{"kind":"box","x":20,"y":15,"w":50,"h":30,"label":"Settings","opacity":1.0}]})"_s;
    f.server.onLiveStateChanged(st);
    f.server.onLiveOverlayChanged(f.host.overlayJson);
    f.server.onLiveFrameReady(1, 160, 90, 1920, 1080);

    REQUIRE(QTest::qWaitFor([&] { return livePage->phaseKey() == u"guiding"_s && livePage->isDoItVisible(); }, 5'000));
    CHECK(livePage->tickerText() == u"Look at the Settings icon"_s);
    snapshot(f.window, u"phone-live-guide"_s);

    // Click "Do it for me" → sends do_it live_action.
    auto *doItBtn = livePage->findChild<QPushButton *>(u"liveDoItButton"_s);
    REQUIRE(doItBtn != nullptr);
    QTest::mouseClick(doItBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return f.host.liveActions.contains(u"do_it||0|0"_s); }, 5'000));

    // Mid-task text steering from Android LivePage.
    auto *steerInput = livePage->findChild<QLineEdit *>(u"liveSteerInput"_s);
    auto *steerSend = livePage->findChild<QToolButton *>(u"liveSteerSend"_s);
    REQUIRE(steerInput != nullptr);
    REQUIRE(steerSend != nullptr);
    steerInput->setText(u"actually open Firefox instead"_s);
    QTest::mouseClick(steerSend, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor(
        [&] { return f.host.liveActions.contains(u"steer|actually open Firefox instead|0|0"_s); }, 5'000));

    // Inline Smart Live Safeguards approval card synced to Android and approved from Android.
    st.phase = u"approval"_s;
    st.mode = u"act"_s;
    st.guidedAvailable = false;
    st.approvalId = 77;
    st.approvalTool = u"run_command"_s;
    st.approvalSummary = u"rm -rf /tmp/demo"_s;
    st.approvalRisk = u"deletes files"_s;
    f.host.live = st;
    f.server.onLiveStateChanged(st);
    REQUIRE(QTest::qWaitFor([&] { return livePage->isApprovalVisible(); }, 5'000));
    snapshot(f.window, u"phone-live-approval"_s);
    auto *approveBtn = livePage->findChild<QPushButton *>(u"liveApproveButton"_s);
    REQUIRE(approveBtn != nullptr);
    QTest::mouseClick(approveBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return f.host.liveActions.contains(u"answer||77|1"_s); }, 5'000));

    // Mouse takeover paused state synced to Android and resumed from Android.
    st.approvalId = 0;
    st.phase = u"paused"_s;
    st.paused = true;
    st.pauseReason = u"You took over the mouse"_s;
    f.host.live = st;
    f.server.onLiveStateChanged(st);
    REQUIRE(QTest::qWaitFor([&] { return livePage->isPausedVisible(); }, 5'000));
    auto *resumeBtn = livePage->findChild<QPushButton *>(u"liveResumeButton"_s);
    REQUIRE(resumeBtn != nullptr);
    QTest::mouseClick(resumeBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return f.host.liveActions.contains(u"resume||0|0"_s); }, 5'000));

    // Exit Live from Android returns to ChatPage and notifies PC.
    auto *exitBtn = livePage->findChild<QPushButton *>(u"liveExitButton"_s);
    REQUIRE(exitBtn != nullptr);
    QTest::mouseClick(exitBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return f.host.liveActions.contains(u"exit||0|0"_s); }, 5'000));
    CHECK(f.pages->currentWidget() == f.chat);
}

TEST_CASE("PhoneWindow runs direct on-device Gemini Live session on Android without a PC", "[live][android]") {
    Fixture f;
    REQUIRE(f.wired());
    f.settings.setGeminiApiKey(u"test-gemini-secret-key"_s);
    f.settings.setGeminiModel(u"gemini-2.5-flash-native-audio-preview-12-2025"_s);
    f.settings.setGeminiVoice(u"Aoede"_s);

    ScriptedPhoneLiveSession *fakeSess = nullptr;
    f.window.phoneLiveController()->setSessionFactory([&]() -> std::unique_ptr<ILiveSession> {
        auto s = std::make_unique<ScriptedPhoneLiveSession>();
        fakeSess = s.get();
        return s;
    });

    f.window.show();
    f.window.start();
    CHECK(f.pages->currentWidget() == f.pair);

    auto *directBtn = f.pair->findChild<QPushButton *>(u"directLiveButton"_s);
    auto *livePage = f.window.findChild<LivePage *>();
    REQUIRE(directBtn != nullptr);
    REQUIRE(livePage != nullptr);

    QTest::mouseClick(directBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return fakeSess != nullptr && f.window.phoneLiveController()->isActive(); }, 5'000));
    CHECK(f.pages->currentWidget() == livePage);
    CHECK(livePage->target() == LivePage::Target::PhoneLive);
    CHECK(fakeSess->lastConfig.voiceName == u"Aoede"_s);

    // Text steering reaches Gemini Live session directly.
    auto *steerInput = livePage->findChild<QLineEdit *>(u"liveSteerInput"_s);
    auto *steerSend = livePage->findChild<QToolButton *>(u"liveSteerSend"_s);
    REQUIRE(steerInput != nullptr);
    REQUIRE(steerSend != nullptr);
    steerInput->setText(u"What is on my desk?"_s);
    QTest::mouseClick(steerSend, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return fakeSess->textsSent == QStringList{u"What is on my desk?:1"_s}; }, 5'000));

    // Output transcript updates ticker immediately on first token and coalesces rapid token storms.
    emit fakeSess->outputTranscriptDelta(u"I see a laptop and notebook."_s);
    CHECK(livePage->tickerText() == u"I see a laptop and notebook."_s);

    QSignalSpy stateSpy(f.window.phoneLiveController(), &PhoneLiveController::stateChanged);
    for (int i = 0; i < 60; ++i) {
        emit fakeSess->outputTranscriptDelta(u" word"_s);
    }
    CHECK(stateSpy.count() <= 2); // throttled instead of 60 full UI repaints
    REQUIRE(QTest::qWaitFor([&] { return livePage->tickerText().endsWith(u"word word"_s); }, 2'000));

    // Bilingual voice pause/resume controls work identically on Android.
    emit fakeSess->inputTranscriptReceived(u"zara ruko"_s);
    CHECK(f.window.phoneLiveController()->isPaused());
    CHECK(livePage->isPausedVisible());
    f.window.phoneLiveController()->resume();
    CHECK_FALSE(f.window.phoneLiveController()->isPaused());

    // Failure signal inside ILiveSession safely defers session teardown without use-after-free.
    emit fakeSess->failed(Error{ErrorCode::Network, u"socket reset"_s});
    REQUIRE(QTest::qWaitFor([&] { return !f.window.phoneLiveController()->isActive(); }, 2'000));

    // Restart via Start Live button and verify Exit returns cleanly to PairPage.
    auto *exitBtn = livePage->findChild<QPushButton *>(u"liveExitButton"_s);
    REQUIRE(exitBtn != nullptr);
    QTest::mouseClick(exitBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&] { return f.window.phoneLiveController()->isActive(); }, 2'000));
    QTest::mouseClick(exitBtn, Qt::LeftButton);
    CHECK_FALSE(f.window.phoneLiveController()->isActive());
    CHECK(f.pages->currentWidget() == f.pair);
}

TEST_CASE("LivePage preserves openai-realtime, gemini-live, and universal engine states from PC",
          "[live][android][regression]") {
    LivePage page;
    page.setTarget(LivePage::Target::PcLive);
    page.resize(360, 800);
    page.show();
    auto *engineBtn = page.findChild<QPushButton *>(u"liveEngineButton"_s);
    REQUIRE(engineBtn != nullptr);

    remote::LiveState st;
    st.active = true;
    st.phase = u"watching"_s;
    st.mode = u"act"_s;
    st.engine = u"openai-realtime"_s;
    st.engineLabel = u"OpenAI Realtime"_s;
    st.openAiRealtimeAvailable = true;
    page.applyPcLiveState(st);
    CHECK(page.engine() == u"openai-realtime"_s);
    CHECK(engineBtn->text() == u"OpenAI"_s);
    CHECK(engineBtn->toolTip() == u"OpenAI Realtime"_s);

    // 360px phone viewport fit: OpenAI pill fits cleanly on-screen without overflowing horizontal bounds.
    QTest::qWait(30);
    CHECK(page.minimumSizeHint().width() <= 360);
    const QRect btnRect(engineBtn->mapTo(&page, QPoint(0, 0)), engineBtn->size());
    CHECK(QRect(0, 0, 360, 800).contains(btnRect));
    CHECK(engineBtn->width() >= 56);

    // Mixed-case/whitespace engine key normalizes cleanly and preserves openai-realtime even when engineLabel is omitted.
    st.engine = u" OpenAI-Realtime "_s;
    st.engineLabel.clear();
    page.applyPcLiveState(st);
    CHECK(page.engine() == u"openai-realtime"_s);
    CHECK(engineBtn->text() == u"OpenAI"_s);
    CHECK(engineBtn->toolTip() == u"OpenAI Realtime"_s);

    // Privacy Shield screenBlinded=true immediately clears any displayed PC preview frame and blocks new frames.
    QImage sampleFrame(160, 90, QImage::Format_RGB32);
    sampleFrame.fill(QColor(0x22, 0x33, 0x44));
    page.setPreviewFrame(sampleFrame);
    CHECK(page.hasPreviewFrame());
    st.screenBlinded = true;
    page.applyPcLiveState(st);
    CHECK(page.isScreenBlinded());
    CHECK_FALSE(page.hasPreviewFrame());
    page.setPreviewFrame(sampleFrame);
    CHECK_FALSE(page.hasPreviewFrame());
    st.screenBlinded = false;
    page.applyPcLiveState(st);
    CHECK_FALSE(page.isScreenBlinded());

    st.engine = u"gemini-live"_s;
    st.engineLabel = u"Gemini Live"_s;
    page.applyPcLiveState(st);
    CHECK(page.engine() == u"gemini-live"_s);
    CHECK(engineBtn->text() == u"Gemini"_s);
    CHECK(engineBtn->toolTip() == u"Gemini Live"_s);

    st.engine = u"universal"_s;
    st.engineLabel = u"Claude Code"_s;
    page.applyPcLiveState(st);
    CHECK(page.engine() == u"universal"_s);
    CHECK(engineBtn->text() == u"Claude Code"_s);
    CHECK(engineBtn->toolTip() == u"Claude Code"_s);

    // Unknown or empty engine falls back safely to universal.
    st.engine = u"unknown-engine"_s;
    st.engineLabel.clear();
    page.applyPcLiveState(st);
    CHECK(page.engine() == u"universal"_s);
    CHECK(engineBtn->text() == u"Universal"_s);
}

TEST_CASE("PhoneWindow mirrors PC openai-realtime state, engine toggle, and Privacy Shield blind over live wire",
          "[live][android][openai-realtime][regression]") {
    if (!haveOpenssl()) SKIP("openssl is needed to make the certificate");
    Fixture f;
    REQUIRE(f.wired());
    REQUIRE(f.start());
    f.window.resize(360, 800);
    f.window.show();
    f.window.start();
    f.address->setText(u"127.0.0.1:%1"_s.arg(f.port + 1));
    f.pairing.startPairing();
    f.code->setText(f.pairing.code());
    f.clickPair();
    REQUIRE(QTest::qWaitFor([&f] { return f.onChat(); }, 10'000));

    auto *liveBtn = f.chat->findChild<QPushButton *>(u"liveButton"_s);
    auto *livePage = f.window.findChild<LivePage *>();
    auto *engineBtn = livePage ? livePage->findChild<QPushButton *>(u"liveEngineButton"_s) : nullptr;
    REQUIRE(liveBtn != nullptr);
    REQUIRE(livePage != nullptr);
    REQUIRE(engineBtn != nullptr);

    QTest::mouseClick(liveBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&f] { return !f.host.liveActions.isEmpty(); }, 5'000));

    // PC enters OpenAI Realtime with an active screen frame.
    QImage sampleImg(160, 90, QImage::Format_RGB32);
    sampleImg.fill(QColor(0x1e, 0x3a, 0x5f));
    QBuffer jpegBuf(&f.host.frameJpeg);
    REQUIRE(jpegBuf.open(QIODevice::WriteOnly));
    REQUIRE(sampleImg.save(&jpegBuf, "JPEG", 80));

    remote::LiveState st;
    st.active = true;
    st.phase = u"watching"_s;
    st.mode = u"act"_s;
    st.engine = u"openai-realtime"_s;
    st.engineLabel = u"OpenAI Realtime"_s;
    st.openAiRealtimeAvailable = true;
    f.host.live = st;
    f.server.onLiveStateChanged(st);
    f.server.onLiveFrameReady(1, 160, 90, 1920, 1080);

    REQUIRE(QTest::qWaitFor(
        [&] { return livePage->engine() == u"openai-realtime"_s && livePage->hasPreviewFrame(); }, 5'000));
    CHECK(engineBtn->text() == u"OpenAI"_s);
    CHECK(engineBtn->toolTip() == u"OpenAI Realtime"_s);

    // Tapping engine button on Android sends live_action("engine") to PC.
    QTest::mouseClick(engineBtn, Qt::LeftButton);
    REQUIRE(QTest::qWaitFor([&f] { return f.host.liveActions.contains(u"engine||0|0"_s); }, 5'000));

    // PC toggles Privacy Shield screen blind ON -> phone immediately clears stale PC preview frame
    // and RemoteServer refuses /live/frame.jpg even though host still holds bytes in memory.
    st.screenBlinded = true;
    st.ticker = u"Privacy Shield ON — screen hidden (voice & text still live)"_s;
    f.host.live = st;
    f.server.onLiveStateChanged(st);
    REQUIRE(QTest::qWaitFor([&] { return livePage->isScreenBlinded() && !livePage->hasPreviewFrame(); }, 5'000));
    CHECK(livePage->engine() == u"openai-realtime"_s);
    f.server.onLiveFrameReady(2, 160, 90, 1920, 1080);
    QTest::qWait(80);
    CHECK_FALSE(livePage->hasPreviewFrame());

    // PC unblinds -> phone resumes fetching and displaying PC preview frames.
    st.screenBlinded = false;
    st.ticker = u"Screen watching resumed"_s;
    f.host.live = st;
    f.server.onLiveStateChanged(st);
    REQUIRE(QTest::qWaitFor([&] { return !livePage->isScreenBlinded() && livePage->hasPreviewFrame(); }, 5'000));
}
