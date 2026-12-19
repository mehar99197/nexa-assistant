#include "voice/tts/CloudSynthesizer.h"

#include "core/net/HttpClient.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QStringView>
#include <QUrl>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kRequestTimeoutMs = 30'000;
constexpr qsizetype kOrpheusMaxChars = 200;

bool isOrpheus(const QString &model) {
    return model.contains(u"orpheus"_s, Qt::CaseInsensitive)
           || model.compare(u"nexa-tts"_s, Qt::CaseInsensitive) == 0;
}

} // namespace

CloudSynthesizer::CloudSynthesizer(HttpClient *http, Settings settings, QObject *parent)
    : ISpeechSynthesizer(parent), http_(http), settings_(std::move(settings)) {}

CloudSynthesizer::~CloudSynthesizer() {
    cancel();
}

QString CloudSynthesizer::name() const {
    return u"%1 %2"_s.arg(settings_.providerName, settings_.model);
}

QByteArray CloudSynthesizer::requestBody(const Settings &settings, const QString &text) {
    QJsonObject body{
        {u"model"_s, settings.model},
        {u"input"_s, text},
        {u"response_format"_s, u"wav"_s},
    };
    if (!settings.voice.isEmpty()) body.insert(u"voice"_s, settings.voice);
    // OpenAI's speed runs 0.25 … 4; the slider's ±1 maps to half … double speed. Orpheus rejects `speed`.
    if (settings.rate != 0.0 && !isOrpheus(settings.model)) {
        body.insert(u"speed"_s, std::round(std::pow(2.0, settings.rate) * 100.0) / 100.0);
    }
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

QStringList CloudSynthesizer::splitInput(const Settings &settings, const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return {};
    if (!isOrpheus(settings.model) || trimmed.size() <= kOrpheusMaxChars) return {trimmed};

    QStringList parts;
    QString remaining = trimmed;
    while (remaining.size() > kOrpheusMaxChars) {
        const QStringView window = QStringView(remaining).first(kOrpheusMaxChars);
        qsizetype cut = -1;
        for (const QStringView sep : {QStringView(u". "), QStringView(u"! "), QStringView(u"? ")}) {
            if (const qsizetype at = window.lastIndexOf(sep); at >= 60) cut = std::max(cut, at + 1);
        }
        if (cut < 0) {
            for (const QStringView sep : {QStringView(u", "), QStringView(u"; "), QStringView(u": "),
                                          QStringView(u" — "), QStringView(u" – ")}) {
                if (const qsizetype at = window.lastIndexOf(sep); at >= 60) cut = std::max(cut, at + 1);
            }
        }
        if (cut < 0) {
            if (const qsizetype space = window.lastIndexOf(u' '); space >= 40) cut = space;
        }
        if (cut <= 0) cut = kOrpheusMaxChars;

        const QString piece = remaining.first(cut).trimmed();
        if (!piece.isEmpty()) parts.append(piece);
        remaining = remaining.sliced(cut).trimmed();
    }
    if (!remaining.isEmpty()) parts.append(remaining);
    return parts;
}

void CloudSynthesizer::synthesize(const QString &text, Done done) {
    QStringList parts = splitInput(settings_, text);
    if (parts.isEmpty()) {
        done(Error{ErrorCode::InvalidArgument, u"Nothing to say."_s});
        return;
    }
    const quint64 id = ++nextId_;
    jobs_.emplace(id, Job{.done = std::move(done), .parts = std::move(parts)});
    sendNext(id);
}

void CloudSynthesizer::sendNext(quint64 id) {
    const auto found = jobs_.find(id);
    if (found == jobs_.end()) return;
    const QString &part = found->second.parts.at(found->second.index);
    const QUrl url(settings_.baseUrl + u"/audio/speech"_s);
    QNetworkRequest request = HttpClient::jsonRequest(url, settings_.apiKey);
    request.setRawHeader("Accept", "audio/wav, audio/*");
    QNetworkReply *reply = http_->post(request, requestBody(settings_, part), kRequestTimeoutMs, this,
                                       [this, id](Result<QByteArray> body) {
        replies_.erase(id);
        if (!jobs_.contains(id)) return;
        if (!body) {
            complete(id, body.error());
            return;
        }
        decoder_.decode(body.value(), [this, id](Result<PcmAudio> audio) {
            const auto it = jobs_.find(id);
            if (it == jobs_.end()) return;
            if (!audio) {
                complete(id, audio.error());
                return;
            }
            Job &job = it->second;
            if (job.index == 0) {
                job.combined = std::move(audio).value();
            } else if (!job.combined.sameFormat(audio.value())) {
                complete(id, Error{ErrorCode::Io, u"Speech chunks had different audio formats."_s});
                return;
            } else {
                job.combined.samples.append(audio.value().samples);
            }
            ++job.index;
            if (job.index < job.parts.size()) {
                sendNext(id);
            } else {
                complete(id, std::move(job).combined);
            }
        });
    });
    if (jobs_.contains(id)) replies_.emplace(id, reply);
}

void CloudSynthesizer::cancel() {
    auto jobs = std::exchange(jobs_, {});
    auto replies = std::exchange(replies_, {});
    for (auto &[id, reply] : replies) {
        if (reply) reply->abort();
    }
    for (auto &[id, job] : jobs) job.done(Error{ErrorCode::Cancelled, u"Cancelled"_s});
}

void CloudSynthesizer::complete(quint64 id, Result<PcmAudio> result) {
    const auto found = jobs_.find(id);
    if (found == jobs_.end()) return;    // cancelled meanwhile
    Done done = std::move(found->second.done);
    jobs_.erase(found);
    done(std::move(result));
}

} // namespace nexa
