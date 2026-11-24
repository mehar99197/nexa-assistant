// MicrophoneCheck: when the microphone's sound is clipped or drowned in noise, Nexa says so — and Lower it
// steps the input volume down until nothing clips.

#include "voice/capture/MicrophoneCheck.h"

#include "QtStringMakers.h"
#include "VoiceTestAudio.h"

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

// `clipped` of every 100 samples at full scale, the rest silent.
QByteArray clipping(int ms, int clipped) {
    QByteArray pcm(ms * 32, Qt::Uninitialized);
    auto *samples = reinterpret_cast<qint16 *>(pcm.data());
    for (int i = 0; i < ms * 16; ++i) samples[i] = qint16(i % 100 < clipped ? (i % 200 < 100 ? 32767 : -32768) : 0);
    return pcm;
}

// Feeds `pcm` in 100 ms chunks, the clock running from `fromMs`; gives the clock after it.
qint64 feed(MicrophoneCheck &check, const QByteArray &pcm, qint64 fromMs = 0) {
    qint64 now = fromMs;
    for (qsizetype offset = 0; offset < pcm.size(); offset += 3200) {
        now += 100;
        check.feed(QByteArrayView(pcm).mid(offset, 3200), now);
    }
    return now;
}

} // namespace

TEST_CASE("Speech in a quiet room does not overload the microphone") {
    MicrophoneCheck check;
    QByteArray room;
    for (int i = 0; i < 6; ++i) room += testaudio::quiet(700) + testaudio::speech(800);
    const qint64 now = feed(check, room);
    CHECK_FALSE(check.overloaded());
    CHECK_FALSE(check.notice(now));
}

TEST_CASE("Clipped sound overloads the microphone, and Nexa says how much") {
    MicrophoneCheck check;
    const qint64 now = feed(check, clipping(3000, 52));
    CHECK(check.overloaded());
    const std::optional<QString> notice = check.notice(now);
    REQUIRE(notice);
    CHECK(notice->contains(u"52 %"_s));
    CHECK(notice->contains(u"GNOME Settings → Sound → Input"_s));
}

TEST_CASE("A loud floor for 10 s overloads the microphone; for 9 s it does not") {
    const QByteArray loud = testaudio::make(10'000, 0.0, 0.17, 5);       // noise around -20 dBFS
    MicrophoneCheck nine;
    feed(nine, loud.left(9'000 * 32));
    CHECK_FALSE(nine.overloaded());
    MicrophoneCheck ten;
    feed(ten, loud);
    CHECK(ten.overloaded());
}

TEST_CASE("The overload notice comes at most once a minute") {
    MicrophoneCheck check;
    const qint64 now = feed(check, clipping(3000, 52));
    CHECK(check.notice(now));
    CHECK_FALSE(check.notice(now + 30'000));
    CHECK(check.notice(now + 61'000));
}

TEST_CASE("Lower it steps the input down until nothing clips and a voice has room") {
    using Stats = MicrophoneCheck::Stats;
    CHECK(MicrophoneCheck::nextVolume(100, Stats{.clippedShare = 0.3, .floorDb = -10, .p90Db = -2}) == 95);
    CHECK(MicrophoneCheck::nextVolume(20, Stats{.clippedShare = 0.0, .floorDb = -45, .p90Db = -18}) == 15);
    CHECK(MicrophoneCheck::nextVolume(20, Stats{.clippedShare = 0.0, .floorDb = -45, .p90Db = -22}) == std::nullopt);
    CHECK(MicrophoneCheck::nextVolume(5, Stats{.clippedShare = 0.1, .floorDb = -20, .p90Db = -3}) == std::nullopt);

    const Stats clipped = MicrophoneCheck::measure(clipping(2000, 52));
    CHECK(clipped.clippedShare > 0.5);
    CHECK(clipped.clippedShare < 0.54);
    const Stats quiet = MicrophoneCheck::measure(testaudio::quiet(2000));
    CHECK(quiet.clippedShare == 0.0);
    CHECK(quiet.p90Db < -50.0);
}

TEST_CASE("Continuous digital or near-digital silence for 5 s is reported once per device") {
    const QByteArray digitalSilence(5'000 * 32, '\0');

    // Shorter than 5 s: not silent yet.
    MicrophoneCheck shortCheck;
    shortCheck.beginSession(u"Galaxy Buds"_s);
    const qint64 tShort = feed(shortCheck, digitalSilence.left(4'900 * 32));
    CHECK_FALSE(shortCheck.silent());
    CHECK_FALSE(shortCheck.notice(tShort));

    // 5 s of digital silence with a handful of tiny non-zero samples (like A2DP earbuds: 8 non-zero samples in 4 s).
    QByteArray a2dp = digitalSilence;
    auto *samples = reinterpret_cast<qint16 *>(a2dp.data());
    for (int i = 0; i < 10; ++i) samples[i * 7'000 + 100] = qint16(i % 2 == 0 ? 5 : -6);

    MicrophoneCheck check;
    check.beginSession(u"Galaxy Buds"_s);
    qint64 now = feed(check, a2dp);
    CHECK(check.silent());
    CHECK_FALSE(check.overloaded());
    const std::optional<QString> first = check.notice(now);
    REQUIRE(first);
    CHECK(*first
          == u"The microphone “Galaxy Buds” gives no sound. Bluetooth earbuds in music mode have no microphone — "
             "choose another input in GNOME Settings → Sound, or switch the earbuds to their Headset profile."_s);

    // Reported only once for the same device/session, even after another minute or a fresh Talk press on the same mic.
    now = feed(check, digitalSilence, now);
    CHECK_FALSE(check.notice(now + 120'000));
    check.beginSession(u"Galaxy Buds"_s);
    now = feed(check, digitalSilence, now);
    CHECK(check.silent());
    CHECK_FALSE(check.notice(now));

    // Switching to another device resets suppression, so a second silent device is reported once too.
    check.beginSession(u"Sony WH-1000XM5"_s);
    now = feed(check, digitalSilence, now);
    const std::optional<QString> second = check.notice(now);
    REQUIRE(second);
    CHECK(second->contains(u"“Sony WH-1000XM5”"_s));

    // Real sound returning clears the silent state immediately.
    now = feed(check, testaudio::quiet(200), now);
    CHECK_FALSE(check.silent());
    CHECK(check.describe().isEmpty());
}

TEST_CASE("A quiet room (~RMS 200), speech, and small real signals are not reported as silent") {
    // Quiet room with RMS around 200 (uniform noise of amplitude ~346 has RMS ≈ 200).
    const QByteArray quietRoom = testaudio::make(6'000, 0.0, 346.0 / 32767.0, 11);
    MicrophoneCheck roomCheck;
    roomCheck.beginSession(u"Built-in Mic"_s);
    qint64 now = feed(roomCheck, quietRoom);
    CHECK_FALSE(roomCheck.silent());
    CHECK_FALSE(roomCheck.overloaded());
    CHECK_FALSE(roomCheck.notice(now));

    // Even quieter synthetic room noise (~RMS 38) is still live audio, not digital silence.
    MicrophoneCheck softerCheck;
    softerCheck.beginSession(u"Built-in Mic"_s);
    now = feed(softerCheck, testaudio::quiet(6'000));
    CHECK_FALSE(softerCheck.silent());

    // Speech and clipping are never flagged as silent; clipping still triggers overload.
    MicrophoneCheck speechCheck;
    speechCheck.beginSession(u"Built-in Mic"_s);
    now = feed(speechCheck, testaudio::speech(6'000));
    CHECK_FALSE(speechCheck.silent());
    CHECK_FALSE(speechCheck.overloaded());

    // Peak above 8 prevents a false silent report even if most samples are zero.
    QByteArray tinySpike(5'000 * 32, '\0');
    reinterpret_cast<qint16 *>(tinySpike.data())[10'000] = 9;
    MicrophoneCheck spikeCheck;
    spikeCheck.beginSession(u"USB Mic"_s);
    feed(spikeCheck, tinySpike);
    CHECK_FALSE(spikeCheck.silent());

    // Clipping is still detected as before.
    MicrophoneCheck clipCheck;
    clipCheck.beginSession(u"USB Mic"_s);
    now = feed(clipCheck, clipping(3'000, 52));
    CHECK(clipCheck.overloaded());
    CHECK_FALSE(clipCheck.silent());
    CHECK(clipCheck.notice(now).has_value());
}
