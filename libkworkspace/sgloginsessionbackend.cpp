// SPDX-License-Identifier: GPL-3.0-only
#include "sgloginsessionbackend.h"
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QDBusServiceWatcher>
#include <QDebug>

static constexpr auto service = "org.kde.Solid.PowerManagement";
static constexpr auto path = "/org/kde/Solid/PowerManagement/Native";
static constexpr auto interface = "org.kde.Solid.PowerManagement.Native";

SGLoginSessionBackend::SGLoginSessionBackend()
{
    auto watcher = new QDBusServiceWatcher(QString::fromLatin1(service), QDBusConnection::sessionBus(),
                                          QDBusServiceWatcher::WatchForOwnerChange, this);
    const auto changed = [this] {
        Q_EMIT stateChanged();
        Q_EMIT canSuspendChanged();
        Q_EMIT canShutdownChanged();
        Q_EMIT canRebootChanged();
    };
    connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, changed);
    QDBusConnection::sessionBus().connect(QString::fromLatin1(service), QString::fromLatin1(path), QString::fromLatin1(interface),
                                         QStringLiteral("CapabilitiesChanged"), this, SIGNAL(canSuspendChanged()));
    QDBusConnection::systemBus().connect(QStringLiteral("org.SGLogin.SeatPowerd"), QStringLiteral("/org/SGLogin/SeatPowerd"),
                                        QStringLiteral("org.SGLogin.SeatPowerd.Observer"), QStringLiteral("PrepareForSleep"),
                                        this, SLOT(sleepChanged(bool)));
}

SessionManagement::State SGLoginSessionBackend::state() const
{
    QDBusInterface proxy(QString::fromLatin1(service), QString::fromLatin1(path), QString::fromLatin1(interface), QDBusConnection::sessionBus());
    return proxy.isValid() ? SessionManagement::State::Ready : SessionManagement::State::Error;
}

bool SGLoginSessionBackend::capability(int operation) const
{
    QDBusInterface proxy(QString::fromLatin1(service), QString::fromLatin1(path), QString::fromLatin1(interface), QDBusConnection::sessionBus());
    QDBusReply<bool> reply = proxy.call(QStringLiteral("CanRequest"), operation);
    return reply.isValid() && reply.value();
}

void SGLoginSessionBackend::request(int operation)
{
    QDBusInterface proxy(QString::fromLatin1(service), QString::fromLatin1(path), QString::fromLatin1(interface), QDBusConnection::sessionBus());
    QDBusReply<bool> reply = proxy.call(QStringLiteral("Request"), operation);
    if (!reply.isValid() || !reply.value()) {
        qWarning() << "Native power operation rejected" << reply.error();
    }
}

bool SGLoginSessionBackend::canSuspend() const { return capability(0); }
bool SGLoginSessionBackend::canShutdown() const { return capability(1); }
bool SGLoginSessionBackend::canReboot() const { return capability(2); }
void SGLoginSessionBackend::suspend() { request(0); }
void SGLoginSessionBackend::shutdown() { request(1); }
void SGLoginSessionBackend::reboot() { request(2); }
void SGLoginSessionBackend::hybridSuspend() { qWarning() << "Hybrid sleep unsupported"; }
void SGLoginSessionBackend::hibernate() { qWarning() << "Hibernate unsupported"; }
void SGLoginSessionBackend::suspendThenHibernate() { qWarning() << "Suspend-then-hibernate unsupported"; }
void SGLoginSessionBackend::sleepChanged(bool preparing)
{
    if (preparing) {
        Q_EMIT aboutToSuspend();
    } else {
        Q_EMIT resumingFromSuspend();
    }
}

#include "moc_sgloginsessionbackend.cpp"
