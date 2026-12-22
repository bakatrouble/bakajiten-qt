#include "ui/update/UpdateInstaller.h"

#include "util/Archive.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#include <format>
#include <string>

UpdateInstaller::Payload UpdateInstaller::payloadKind(const QString &assetPath) {
    const QString lower = assetPath.toLower();
    if (lower.endsWith(QStringLiteral(".zip"))) {
        return Payload::Zip;
    }
    if (lower.endsWith(QStringLiteral(".tar.gz")) || lower.endsWith(QStringLiteral(".tgz"))) {
        return Payload::Tarball;
    }
    return Payload::Executable;
}

QString UpdateInstaller::swapScript(const QString &stagedDir, const QString &appDir, qint64 pid) {
    // Waits for our own exit (the exe is locked until then), moves
    // every staged file but itself over the install, relaunches,
    // deletes itself. All output lands in a stable log (the staging
    // dir is disposable and the script removes itself), so a failed
    // swap stays diagnosable. Plain cmd: tasklist/timeout/move
    // exist on every Win10+ host.
    // Built with std::format on purpose: batch for-variables are
    // written literally as %%f, and {0} placeholders cannot be
    // confused with cmd.exe's % syntax (QString::arg() only
    // substitutes %1..%99 and passes the rest through untouched,
    // which is how %%%% once reached cmd.exe verbatim and failed
    // with "%%f was unexpected at this time").
    const std::string staged = QDir::toNativeSeparators(stagedDir).toStdString();
    const std::string dest = QDir::toNativeSeparators(appDir).toStdString();
    const std::string text =
        std::format("@echo off\r\n"
                    "echo [%date% %time%] bakajiten update start (pid {0}, staged {1}) "
                    ">> \"%TEMP%\\bakajiten-update.log\" 2>&1\r\n"
                    "call :swap >> \"%TEMP%\\bakajiten-update.log\" 2>&1\r\n"
                    "set swaperr=%errorlevel%\r\n"
                    "echo [%date% %time%] bakajiten update finished (swap exit %swaperr%) "
                    ">> \"%TEMP%\\bakajiten-update.log\" 2>&1\r\n"
                    /* Self-delete and exit on ONE line: cmd.exe reads
                       batch files incrementally, so a del followed by
                       more lines loses them (verified under Wine: the
                       trailing exit never runs, exit code degrades to
                       0). A single &-joined line is parsed before the
                       delete executes. */
                    "del \"%~f0\" & exit /b %swaperr%\r\n"
                    ":swap\r\n"
                    ":wait\r\n"
                    "tasklist /FI \"PID eq {0}\" 2>nul | find \"{0}\" >nul\r\n"
                    "if not errorlevel 1 (timeout /t 1 /nobreak >nul & goto wait)\r\n"
                    "set tries=0\r\n"
                    ":move\r\n"
                    "for %%f in (\"{1}\\*\") do if /i not \"%%~nxf\"==\"update.cmd\" "
                    "move /y \"%%f\" \"{2}\\\"\r\n"
                    "if not errorlevel 1 goto moved\r\n"
                    "set /a tries+=1\r\n"
                    "echo [%date% %time%] move failed (try %tries%), retrying\r\n"
                    "if %tries% lss 5 (timeout /t 1 /nobreak >nul & goto move)\r\n"
                    "echo [%date% %time%] move failed after %tries% tries, giving up\r\n"
                    "exit /b 1\r\n"
                    ":moved\r\n"
                    "start \"\" \"{2}\\bakajiten.exe\"\r\n"
                    "exit /b 0\r\n",
                    pid, staged, dest);
    return QString::fromStdString(text);
}

bool UpdateInstaller::replaceFile(const QString &from, const QString &to, QString &reason) {
    if (QFileInfo(from).absoluteFilePath() == QFileInfo(to).absoluteFilePath()) {
        return true; // Downloaded straight over the running file.
    }
    QFile::remove(to);
    if (!QFile::rename(from, to)) {
        // Cross-volume: rename cannot do it; copy instead.
        if (!QFile::copy(from, to)) {
            reason = QStringLiteral("Cannot replace %1").arg(to);
            return false;
        }
        QFile::remove(from);
    }
    return true;
}

bool UpdateInstaller::plan(const QString &assetPath, Plan &out, QString &reason) {
    const QString appFile = QCoreApplication::applicationFilePath();
    const QString appDir = QCoreApplication::applicationDirPath();
    const bool writable = QFileInfo(appDir).isWritable();
    QDir staging(QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                     .filePath(QStringLiteral("bakajiten-update")));
    // Fresh stage every run: a crashed previous attempt must not
    // linger (and nothing else uses this directory).
    if (staging.exists() && !staging.removeRecursively()) {
        reason = QStringLiteral("Cannot clear %1").arg(staging.path());
        return false;
    }
    if (!QDir().mkpath(staging.path())) {
        reason = QStringLiteral("Cannot create %1").arg(staging.path());
        return false;
    }

    QFile asset(assetPath);
    if (!asset.open(QIODevice::ReadOnly)) {
        reason = QStringLiteral("Cannot read %1").arg(assetPath);
        return false;
    }
    const QByteArray blob = asset.readAll();

    switch (payloadKind(assetPath)) {
    case Payload::Tarball: {
        // linux-static ships one binary at the archive top level.
        QVector<Archive::Entry> entries;
        if (!Archive::readTarGz(blob, entries, reason)) {
            return false;
        }
        if (!Archive::unpackTo(entries, staging.path(), reason)) {
            return false;
        }
        const QString staged = staging.filePath(QFileInfo(appFile).fileName());
        if (!QFileInfo(staged).isFile()) {
            reason = QStringLiteral("Update archive has no %1").arg(QFileInfo(appFile).fileName());
            return false;
        }
        if (writable) {
            if (!replaceFile(staged, appFile, reason)) {
                return false;
            }
            out = {appFile, {}, appFile, true};
            return true;
        }
        out = {staged, {}, staged, false};
        return true;
    }
    case Payload::Zip: {
        QVector<Archive::Entry> entries;
        if (!Archive::readZip(blob, entries, reason)) {
            return false;
        }
        if (!Archive::unpackTo(entries, staging.path(), reason)) {
            return false;
        }
#ifdef Q_OS_WIN
        // The running exe is locked: stage, then swap after exit.
        // A non-writable install dir (per-machine without admin)
        // would fail in the helper with "Access is denied", where
        // the reason only lands in a log file — fail here instead,
        // where it reaches the user.
        if (!writable) {
            reason = QStringLiteral("Cannot write to %1 (rerun as administrator?)").arg(appDir);
            return false;
        }
        const QString script = staging.filePath(QStringLiteral("update.cmd"));
        QFile out_script(script);
        if (!out_script.open(QIODevice::WriteOnly | QIODevice::Text)) {
            reason = QStringLiteral("Cannot write %1").arg(script);
            return false;
        }
        out_script.write(
            swapScript(staging.path(), appDir, QCoreApplication::applicationPid()).toUtf8());
        out_script.close();
        out = {QStringLiteral("cmd.exe"), {QStringLiteral("/c"), script}, appDir, false};
        return true;
#elif defined(Q_OS_MACOS)
        // The zip carries the bundle at its top level.
        const QFileInfoList bundles =
            QDir(staging.path()).entryInfoList({QStringLiteral("*.app")}, QDir::Dirs);
        if (bundles.isEmpty()) {
            reason = QStringLiteral("Update archive has no .app bundle");
            return false;
        }
        const QString staged = bundles.first().absoluteFilePath();
        const QString bundle = QDir(appDir + QStringLiteral("/../..")).absolutePath();
        if (writable) {
            const QString backup = bundle + QStringLiteral(".bakajiten-prev");
            // Swap atomically enough: old aside, new in, old dropped.
            if (QFileInfo::exists(backup)) {
                QDir(backup).removeRecursively();
            }
            if (!QDir().rename(bundle, backup) || !QDir().rename(staged, bundle)) {
                // Roll back: put the old bundle back if it moved.
                if (!QFileInfo::exists(bundle) && QFileInfo::exists(backup)) {
                    QDir().rename(backup, bundle);
                }
                reason = QStringLiteral("Cannot replace %1").arg(bundle);
                return false;
            }
            QDir(backup).removeRecursively();
            const QString packageExe = QDir(bundle).filePath(QStringLiteral("Contents/MacOS/") +
                                                             QFileInfo(appFile).fileName());
            QFile::setPermissions(packageExe, QFile::permissions(packageExe) | QFile::ExeOwner |
                                                  QFile::ExeGroup | QFile::ExeOther);
            out = {QStringLiteral("/usr/bin/open"), {bundle}, bundle, true};
            return true;
        }
        // Not writable (e.g. /Applications): run the staged bundle.
        out = {QStringLiteral("/usr/bin/open"), {staged}, staged, false};
        return true;
#else
        Q_UNUSED(writable);
        reason = QStringLiteral("Zip updates are for the Windows and macOS builds");
        return false;
#endif
    }
    case Payload::Executable:
        break;
    }

    // Bare executable (AppImage and friends): replace when the
    // install dir allows it, else run the downloaded copy in place.
    if (writable) {
        if (!replaceFile(assetPath, appFile, reason)) {
            return false;
        }
#ifndef Q_OS_WIN
        QFile::setPermissions(appFile, QFile::permissions(appFile) | QFile::ExeOwner |
                                           QFile::ExeGroup | QFile::ExeOther);
#endif
        out = {appFile, {}, appFile, true};
        return true;
    }
    out = {assetPath, {}, assetPath, false};
    return true;
}

bool UpdateInstaller::planSelfSwap(Plan &out, QString &reason) {
    // A payload guaranteed to exist and decode: our own binary.
    const QString appFile = QCoreApplication::applicationFilePath();
    const QString appDir = QCoreApplication::applicationDirPath();
    QDir staging(QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                     .filePath(QStringLiteral("bakajiten-selftest")));
    if (staging.exists() && !staging.removeRecursively()) {
        reason = QStringLiteral("Cannot clear %1").arg(staging.path());
        return false;
    }
    if (!QDir().mkpath(staging.path())) {
        reason = QStringLiteral("Cannot create %1").arg(staging.path());
        return false;
    }
    const QString staged = staging.filePath(QFileInfo(appFile).fileName());
    if (!QFile::copy(appFile, staged)) {
        reason = QStringLiteral("Cannot stage %1").arg(staged);
        return false;
    }
#ifdef Q_OS_WIN
    // Same staging the zip branch builds: the swap helper moves the
    // staged exe over the locked install after exit. Non-writable
    // install dir fails here with the reason visible, not in the
    // helper log as "Access is denied".
    if (!QFileInfo(appDir).isWritable()) {
        reason = QStringLiteral("Cannot write to %1 (rerun as administrator?)").arg(appDir);
        return false;
    }
    const QString script = staging.filePath(QStringLiteral("update.cmd"));
    QFile out_script(script);
    if (!out_script.open(QIODevice::WriteOnly | QIODevice::Text)) {
        reason = QStringLiteral("Cannot write %1").arg(script);
        return false;
    }
    out_script.write(
        swapScript(staging.path(), appDir, QCoreApplication::applicationPid()).toUtf8());
    out_script.close();
    out = {QStringLiteral("cmd.exe"), {QStringLiteral("/c"), script}, appDir, false};
    return true;
#else
    // Unix replaces the running image in place, exactly like a
    // bare-executable update would.
    return plan(staged, out, reason);
#endif
}
