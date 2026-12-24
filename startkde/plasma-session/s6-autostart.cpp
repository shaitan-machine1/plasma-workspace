// SPDX-License-Identifier: GPL-3.0-only
// Startup phases only. The s6 graph, not this process, owns all core services.
#include "autostart.h"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDebug>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>
#include <KIO/ApplicationLauncherJob>
#include <KService>
#include <unistd.h>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (!qEnvironmentVariableIsSet("SGLOGIN_SESSION_CONTROL")) return 1;
    // Defence in depth: never put capability descriptors in activation/jobs.
    bool valid = false;
    const int fd = qEnvironmentVariableIntValue("SEAT_CONTEXTD_AUTHORITY_FD", &valid);
    if (valid && fd >= 3) close(fd);
    qunsetenv("SEAT_CONTEXTD_AUTHORITY_FD");
    AutoStart autostart;
    QTimer ready;
    QTimer next;
    next.setSingleShot(true);
    int phase = 0;
    int pending = 0;
    bool launching = false;
    const auto phaseDone = [&] {
        if (launching || pending != 0) return;
        autostart.setPhaseDone();
        if (phase == 1) {
            QDBusInterface session(QStringLiteral("org.kde.ksmserver"), QStringLiteral("/KSMServer"),
                                   QStringLiteral("org.kde.KSMServerInterface"), QDBusConnection::sessionBus());
            session.call(QStringLiteral("restoreSession"));
        }
        if (++phase > 2) {
            app.quit();
        } else {
            next.start(0);
        }
    };
    QObject::connect(&next, &QTimer::timeout, &app, [&] {
        autostart.setPhase(phase);
        launching = true;
        while (true) {
            const QString file = autostart.startService();
            if (file.isEmpty()) break;
            const auto name = QFileInfo(file).baseName();
            // These have dedicated graph ownership; never start duplicates.
            if (name == QLatin1String("org.kde.plasmashell") || name == QLatin1String("org.kde.powerdevil")
                || name == QLatin1String("powerdevil") || name == QLatin1String("polkit-kde-authentication-agent-1")
                || name == QLatin1String("org.kde.polkit-kde-authentication-agent-1")) continue;
            auto job = new KIO::ApplicationLauncherJob(KService::Ptr(new KService(file)), &app);
            ++pending;
            QObject::connect(job, &KJob::result, &app, [&](KJob *finished) {
                if (finished->error()) qWarning() << "Autostart application failed:" << finished->errorString();
                --pending;
                phaseDone();
            });
            job->start();
        }
        launching = false;
        phaseDone();
    });
    ready.setInterval(100);
    QObject::connect(&ready, &QTimer::timeout, &app, [&] {
        auto bus = QDBusConnection::sessionBus();
        for (const auto name : {"org.kde.ksmserver", "org.kde.kded6", "org.kde.plasmashell"}) {
            if (!bus.interface()->isServiceRegistered(QString::fromLatin1(name))) return;
        }
        ready.stop();
        QProcess::execute(QStringLiteral("kcminit_startup"), {});
        next.start(0);
    });
    ready.start();
    // An ordinary oneshot dispatcher exits after jobs finish. It neither owns
    // their lifetime nor implies an intentional logout when it exits.
    return app.exec();
}
