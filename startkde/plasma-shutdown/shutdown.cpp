#include "shutdown.h"
#include "shutdownadaptor.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>

#include <KLocalizedString>
#include <KNotification>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "debug.h"
#include "ksmserver_interface.h"
#include "kwin_interface.h"
#include "sessionmanagementbackend.h"

#include "config.h"

namespace
{
enum class HelperState { Absent, Ready, Invalid };
struct SessionHelper {
    HelperState state;
    QString path;
    QString error;
};

SessionHelper sessionHelper()
{
    const auto runtime = qgetenv("SESSION_RUNTIME_DIR");
    if (!qEnvironmentVariableIsSet("SESSION_RUNTIME_DIR")) {
        return {HelperState::Absent, {}, {}};
    }
    if (!runtime.startsWith('/')) {
        return {HelperState::Invalid, {}, i18n("SESSION_RUNTIME_DIR must be an absolute directory.")};
    }
    const int dir = ::open(runtime.constData(), O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    if (dir < 0) {
        return {HelperState::Invalid, {}, i18n("Cannot open SESSION_RUNTIME_DIR: %1", QString::fromLocal8Bit(std::strerror(errno)))};
    }
    struct stat info;
    if (::fstat(dir, &info) != 0 || info.st_uid != ::geteuid()) {
        ::close(dir);
        return {HelperState::Invalid, {}, i18n("SESSION_RUNTIME_DIR must be owned by the session user.")};
    }
    // Look up the entry relative to the verified directory. A dangling link
    // exists for this check and must not trigger native logout.
    if (::fstatat(dir, "terminate-session", &info, AT_SYMLINK_NOFOLLOW) != 0) {
        const int error = errno;
        ::close(dir);
        if (error == ENOENT) {
            return {HelperState::Absent, {}, {}};
        }
        return {HelperState::Invalid, {}, i18n("Cannot inspect the session shutdown command: %1", QString::fromLocal8Bit(std::strerror(error)))};
    }
    const bool executable =
        ::fstatat(dir, "terminate-session", &info, 0) == 0 && S_ISREG(info.st_mode) && ::faccessat(dir, "terminate-session", X_OK, 0) == 0;
    ::close(dir);
    if (!executable) {
        return {HelperState::Invalid, {}, i18n("The session shutdown command must resolve to an executable file.")};
    }
    return {HelperState::Ready, QFile::decodeName(runtime) + QStringLiteral("/terminate-session"), {}};
}
}

Shutdown::Shutdown(QObject *parent)
    : QObject(parent)
{
    new ShutdownAdaptor(this);
    QDBusConnection::sessionBus().registerObject(QStringLiteral("/Shutdown"), QStringLiteral("org.kde.Shutdown"), this);
    QDBusConnection::sessionBus().registerService(QStringLiteral("org.kde.Shutdown"));
}

void Shutdown::logout()
{
    startLogout(KWorkSpace::ShutdownTypeLogout);
}

void Shutdown::logoutAndShutdown()
{
    startLogout(KWorkSpace::ShutdownTypeHalt);
}

void Shutdown::logoutAndReboot()
{
    startLogout(KWorkSpace::ShutdownTypeReboot);
}

void Shutdown::startLogout(KWorkSpace::ShutdownType shutdownType)
{
    // Ignore a second concurrent request instead of racing a duplicate flow
    // against the first one (BUG: 525911).
    if (m_shutdownType != KWorkSpace::ShutdownTypeNone) {
        qCWarning(PLASMA_SESSION) << "Logout already in progress, ignoring duplicate request";
        return;
    }

    m_shutdownType = shutdownType;

    OrgKdeKSMServerInterfaceInterface ksmserverIface(QStringLiteral("org.kde.ksmserver"), QStringLiteral("/KSMServer"), QDBusConnection::sessionBus());
    ksmserverIface.setTimeout(
        INT32_MAX); // KSMServer closeSession can take a long time to reply, as apps may have prompts.  Value corresponds to DBUS_TIMEOUT_INFINITE

    auto closeSessionReply = ksmserverIface.closeSession();
    auto watcher = new QDBusPendingCallWatcher(closeSessionReply, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [closeSessionReply, watcher, this]() {
        watcher->deleteLater();
        if (closeSessionReply.isError()) {
            if (sessionHelper().state != HelperState::Absent) {
                supervisedLogoutFailed(closeSessionReply.error().message());
                return;
            }
            qCInfo(PLASMA_SESSION) << "ksmserver failed to complete logout with error" << closeSessionReply.error().name() << " continuining with shutdown";
            ksmServerComplete();
            return;
        }
        if (closeSessionReply.value()) {
            ksmServerComplete();
        } else {
            logoutCancelled();
        }
    });
}

void Shutdown::saveSession()
{
    const KConfigGroup c(KSharedConfig::openConfig(QStringLiteral("ksmserverrc")), QStringLiteral("General"));

    if (c.readEntry("loginMode", "restorePreviousLogout") != QLatin1String("restoreSavedSession")) {
        qCWarning(PLASMA_SESSION) << "Manual save requested, but this does not match ksmserverrc settings. Ignoring";
        return;
    }

    OrgKdeKSMServerInterfaceInterface ksmserver(QStringLiteral("org.kde.ksmserver"), QStringLiteral("/KSMServer"), QDBusConnection::sessionBus());
    ksmserver.saveCurrentSession(); // note this is an async call, we just don't need to keep in sync or handle the result

    int ret = QProcess::execute(QStringLiteral(PLASMA_FALLBACK_SESSION_SAVE_BIN));
    if (ret) {
        qCWarning(PLASMA_SESSION) << "plasma-fallback-session-save failed with return code" << ret;
    }
    qApp->quit();
}

void Shutdown::ksmServerComplete()
{
    const KConfigGroup c(KSharedConfig::openConfig(QStringLiteral("ksmserverrc")), QStringLiteral("General"));

    if (c.readEntry("loginMode", "restorePreviousLogout") == QLatin1String("restorePreviousLogout")) {
        // Now record windows that are not session managed
        int ret = QProcess::execute(QStringLiteral(PLASMA_FALLBACK_SESSION_SAVE_BIN));
        if (ret) {
            qCWarning(PLASMA_SESSION) << "plasma-fallback-session-save failed with return code" << ret;
        }
    }

    OrgKdeKWinSessionInterface kwinInterface(QStringLiteral("org.kde.KWin"), QStringLiteral("/Session"), QDBusConnection::sessionBus());
    kwinInterface.setTimeout(INT32_MAX);
    auto reply = kwinInterface.closeWaylandWindows();
    auto watcher = new QDBusPendingCallWatcher(reply, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *watcher) {
        watcher->deleteLater();
        OrgKdeKSMServerInterfaceInterface ksmserverIface(QStringLiteral("org.kde.ksmserver"), QStringLiteral("/KSMServer"), QDBusConnection::sessionBus());
        auto reply = QDBusReply<bool>(*watcher);
        if (!reply.isValid()) {
            qCWarning(PLASMA_SESSION) << "KWin failed to complete logout";
            ksmserverIface.resetLogout();
            logoutCancelled();
            return;
        }
        if (reply.value()) {
            logoutComplete();
        } else {
            ksmserverIface.resetLogout();
            logoutCancelled();
        }
    });
}

void Shutdown::logoutCancelled()
{
    m_shutdownType = KWorkSpace::ShutdownTypeNone;
    qApp->quit();
}

bool Shutdown::usingSystemdManagedSession()
{
    auto msg = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.systemd1"),
                                              QStringLiteral("/org/freedesktop/systemd1"),
                                              QStringLiteral("org.freedesktop.systemd1.Manager"),
                                              QStringLiteral("GetUnit"));
    msg << QStringLiteral("plasma-workspace.target");

    QDBusReply<QDBusObjectPath> reply = QDBusConnection::sessionBus().call(msg);
    if (!reply.isValid()) {
        return false;
    } else {
        msg = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.systemd1"),
                                             reply.value().path(),
                                             QStringLiteral("org.freedesktop.DBus.Properties"),
                                             QStringLiteral("Get"));
        msg << QStringLiteral("org.freedesktop.systemd1.Unit") << QStringLiteral("ActiveState");

        QDBusReply<QVariant> reply = QDBusConnection::sessionBus().call(msg);
        return reply.isValid() && reply.value().toString() == QLatin1String("active");
    }
}

void Shutdown::logoutComplete()
{
    runShutdownScripts();

    const auto helper = sessionHelper();
    if (helper.state == HelperState::Invalid) {
        supervisedLogoutFailed(helper.error);
        return;
    }

    if (helper.state == HelperState::Ready) {
        if (m_shutdownType == KWorkSpace::ShutdownTypeLogout) {
            launchEndSession(helper.path);
        } else {
            // Let login1 accept or reject the request before stopping the
            // session, as for the existing supervised power path.
            const auto method = m_shutdownType == KWorkSpace::ShutdownTypeHalt ? QStringLiteral("PowerOff") : QStringLiteral("Reboot");
            auto call = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.login1"),
                                                       QStringLiteral("/org/freedesktop/login1"),
                                                       QStringLiteral("org.freedesktop.login1.Manager"),
                                                       method);
            call << true;
            auto watcher = new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(call, 125'000), this);
            connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, path = helper.path]() {
                const QDBusPendingReply<> reply = *watcher;
                watcher->deleteLater();
                if (reply.isError()) {
                    supervisedLogoutFailed(reply.error().message());
                    return;
                }
                launchEndSession(path);
            });
        }
        return;
    }

    if (usingSystemdManagedSession()) {
        auto msg = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.systemd1"),
                                                  QStringLiteral("/org/freedesktop/systemd1"),
                                                  QStringLiteral("org.freedesktop.systemd1.Manager"),
                                                  QStringLiteral("StopUnit"));
        msg << QStringLiteral("graphical-session.target") << QStringLiteral("fail");
        QDBusConnection::sessionBus().call(msg);
    } else {
        auto msg = QDBusMessage::createMethodCall(QStringLiteral("org.kde.ksmserver"),
                                                  QStringLiteral("/MainApplication"),
                                                  QStringLiteral("org.qtproject.Qt.QCoreApplication"),
                                                  QStringLiteral("quit"));
        QDBusConnection::sessionBus().call(msg);

        OrgKdeKWinSessionInterface kwinInterface(QStringLiteral("org.kde.KWin"), QStringLiteral("/Session"), QDBusConnection::sessionBus());
        QDBusPendingReply<> reply = kwinInterface.quit();
        reply.waitForFinished();
    }

    if (m_shutdownType == KWorkSpace::ShutdownTypeHalt) {
        SessionBackend::self()->shutdown();
    } else if (m_shutdownType == KWorkSpace::ShutdownTypeReboot) {
        SessionBackend::self()->reboot();
    } else { // logout
        qApp->quit();
    }
}

void Shutdown::launchEndSession(const QString &path)
{
    auto helper = new QProcess(this);
    helper->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(helper, &QProcess::errorOccurred, this, [this, helper](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            supervisedLogoutFailed(helper->errorString());
        }
    });
    connect(helper, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (status != QProcess::NormalExit || code != 0) {
            supervisedLogoutFailed(i18n("The session shutdown command failed."));
        } else {
            qApp->quit();
        }
    });
    helper->start(path, {});
}

void Shutdown::supervisedLogoutFailed(const QString &reason)
{
    qCWarning(PLASMA_SESSION) << "Could not finish supervised logout:" << reason;
    KNotification::event(KNotification::Error, i18n("Unable to end the session"), reason);
    OrgKdeKSMServerInterfaceInterface ksmserverIface(QStringLiteral("org.kde.ksmserver"), QStringLiteral("/KSMServer"), QDBusConnection::sessionBus());
    ksmserverIface.resetLogout();
    logoutCancelled();
}

void Shutdown::runShutdownScripts()
{
    const QStringList shutdownFolders =
        QStandardPaths::locateAll(QStandardPaths::GenericConfigLocation, QStringLiteral("plasma-workspace/shutdown"), QStandardPaths::LocateDirectory);
    for (const QString &shutDownFolder : shutdownFolders) {
        QDir dir(shutDownFolder);

        const QStringList entries = dir.entryList(QDir::Files);
        for (const QString &file : entries) {
            // Don't execute backup files
            if (!file.endsWith(QLatin1Char('~')) && !file.endsWith(QLatin1String(".bak")) && (file[0] != QLatin1Char('%') || !file.endsWith(QLatin1Char('%')))
                && (file[0] != QLatin1Char('#') || !file.endsWith(QLatin1Char('#')))) {
                const QString fullPath = dir.absolutePath() + QLatin1Char('/') + file;

                qCDebug(PLASMA_SESSION) << "running shutdown script" << fullPath;
                QProcess::execute(fullPath, QStringList());
            }
        }
    }
}

#include "moc_shutdown.cpp"
