#pragma once

#include "remote/RemoteClient.h"

#include <QSettings>
#include <QString>

namespace nexa {

// What the phone remembers between runs: where Nexa is, the token pairing handed out, the
// certificate fingerprint the user trusted, and the name this phone gave itself (Repository over
// QSettings — on Android that is the app's private storage; nothing in it leaves the phone).
class PhoneSettings {
public:
    // The app's own store, or a file of its own (the tests').
    explicit PhoneSettings(const QString &file = {});

    RemoteEndpoint endpoint() const;
    QString token() const;
    QString fingerprint() const;
    bool isPaired() const { return endpoint().isValid() && !token().isEmpty(); }
    // The name the PC lists this phone under: the model, unless the user chose one.
    QString deviceName() const;

    void save(const RemoteEndpoint &endpoint, const QString &token, const QString &fingerprint);
    // The other ways the PC told about (Tailscale, the tunnels), for when the phone is away from home.
    QList<RemoteRoute> routes() const;
    void setRoutes(const QList<RemoteRoute> &routes);
    void setFingerprint(const QString &fingerprint);
    void setDeviceName(const QString &name);
    // Unpaired: the token goes, the address stays for the next time.
    void forgetToken();

    // Preferred transport route: "auto" | "lan" | "adb" | "tailscale" | "cloudflare" | "ngrok".
    QString preferredRoute() const;
    void setPreferredRoute(const QString &route);

    // Optional user-entered route URLs saved directly on the phone so switching never requires re-pairing.
    QString customTailscaleUrl() const;
    void setCustomTailscaleUrl(const QString &url);
    QString customDomainUrl() const;
    void setCustomDomainUrl(const QString &url);
    QString customNgrokUrl() const;
    void setCustomNgrokUrl(const QString &url);
    QString callPhoneNumber() const;
    void setCallPhoneNumber(const QString &number);

    // Live call behavior toggles.
    bool callContinuousListen() const;
    void setCallContinuousListen(bool on);
    bool callParallelWork() const;
    void setCallParallelWork(bool on);
    bool callAutoSummary() const;
    void setCallAutoSummary(bool on);

    // Most recent structured call summary kept locally for offline viewing.
    QString lastCallSummary() const;
    void setLastCallSummary(const QString &summary);

private:
    QSettings settings_;
};

} // namespace nexa
