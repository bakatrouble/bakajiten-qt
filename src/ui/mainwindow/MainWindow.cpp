#include "ui/mainwindow/MainWindow.h"

#include "ui_MainWindow.h"

#include "dev/UiForm.h"
#include "widgets/tooltip/KanjiHover.h"

#include <QApplication>
#include <QFileSystemWatcher>
#include <QLabel>
#include <QMessageBox>
#include <QTimer>

#include "core/data/DataPaths.h"
#include "core/recognizer/ModelPack.h"
#include "core/recognizer/Recognizer.h"
#include "core/settings/MemorizedState.h"
#include "core/settings/Settings.h"
#include "core/state/SettingsStore.h"
#include "dev/UiDev.h"
#include "ui/data/DictionaryManagerDialog.h"
#include "ui/dictionary/DictionaryWidget.h"
#include "ui/recognizer/RecognizerWidget.h"
#include "ui/settings/SettingsDialog.h"
#include "ui/update/UpdateChecker.h"
#include "ui/update/UpdateInstaller.h"
#include "ui/update/UpdateProgress.h"
#include "ui/update/UpdatePrompt.h"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QDialog>
#include <QFile>
#include <QFileSystemWatcher>
#include <QKeySequence>
#include <QLabel>
#include <QMainWindow>
#include <QMessageBox>
#include <QPoint>
#include <QProcess>
#include <QStringList>
#include <QStyle>
#include <QStyleFactory>
#include <QTimer>
#include <Qt>
#include <QtGlobal>

namespace {
// In-process restart flag for scale changes (main() consumes it).
bool recreateRequested = false;
} // namespace

bool MainWindow::consumeRecreateRequested() {
    const bool pending = recreateRequested;
    recreateRequested = false;
    return pending;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent), ui(new Ui::MainWindow), recognizer(nullptr) {
    ui->setupUi(this);

    // Tooltip popup parented to the .ui's central widget (the
    // transient parent Wayland positions it against).
    recognizer = new RecognizerWidget(ui->centralwidget);

    // Tooltip popup: positioned on every open (top-left at the
    // open button's bottom-left, clamped into the screen).
    // (Parent comes from the .ui's central widget.) It sizes itself:
    // persisted size if any, else the default. Hidden by default:
    // the search button opens it.
    // Explicit hide: a never-shown popup would implicitly show with
    // its parent, defeating hidden-by-default.
    recognizer->hide();

    connect(ui->actionQuit, &QAction::triggered, qApp, &QApplication::quit);
    connect(ui->actionSettings, &QAction::triggered, this, &MainWindow::openSettings);
    connect(ui->actionAbout, &QAction::triggered, this, [this] {
        // Manual box (not the static helper) so source links open
        // externally.
        QMessageBox box(QMessageBox::NoIcon, tr("About bakajiten"), QString(), QMessageBox::Ok,
                        this);
        box.setTextFormat(Qt::RichText);
        box.setText(
            tr("bakajiten %1 by <a href=\"https://github.com/bakatrouble/\">bakatrouble</a>"
               "<br>Japanese dictionary lookup with handwriting recognition.")
                .arg(QCoreApplication::applicationVersion()) +
            tr("<br><br>Dictionaries: <a href=\"http://www.edrdg.org/\">JMdict</a>, "
               "<a href=\"http://www.edrdg.org/\">JMnedict</a> and <a "
               "href=\"http://www.edrdg.org/\">KANJIDIC2</a> (Electronic Dictionary Research and "
               "Development Group, CC-BY-SA); kokugo entries from <a "
               "href=\"https://kaikki.org/jawiktionary/rawdata.html\">Japanese Wiktionary</a> "
               "(CC-BY-SA 4.0) and the <a href=\"https://bond-lab.github.io/wnja/\">Japanese "
               "WordNet</a> (CC-BY 4.0); JLPT levels by Jonathan Waller (<a "
               "href=\"http://www.tanos.co.uk/jlpt/\">Tanos</a>, CC-BY).") +
            tr("<br><br>Kanji: stroke data from <a "
               "href=\"https://kanjivg.tagaini.net/\">KanjiVG</a> (CC-BY-SA 3.0).") +
            tr("<br><br>Japanese font fallback (Windows): <a "
               "href=\"https://github.com/google/fonts\">Noto Sans JP</a> (SIL Open Font "
               "License 1.1, bundled).") +
            tr("<br><br>Inspiration: handwriting recognition, deinflection, relevance ranking — "
               "and the interface itself — follow <a "
               "href=\"https://github.com/z1dev/zkanji\">zkanji</a> by Sólyom Zoltán (see the "
               "<a "
               "href=\"https://zkanji.wordpress.com/2011/01/09/"
               "zkanji-under-the-hood-handwriting-recognition/\">under-the-hood "
               "writeup</a>)."));
        for (auto *label : box.findChildren<QLabel *>()) {
            label->setOpenExternalLinks(true);
        }
        box.exec();
        restoreSearchFocus();
    });
    connect(ui->actionAboutQt, &QAction::triggered, this, [this] {
        QMessageBox::aboutQt(this);
        restoreSearchFocus();
    });
    // Updates: manual check from Help; automatic shortly after
    // startup and hourly while the opt-out stays off. Unset
    // artifact builds (distro packages with their own update flow)
    // never phone home: hide the manual check instead of a dead
    // menu item (the checker itself already no-ops).
    if (QStringLiteral(BAKAJITEN_UPDATE_ARTIFACT).isEmpty()) {
        ui->actionCheckUpdates->setVisible(false);
    }
    updateChecker = new UpdateChecker(this);
    connect(updateChecker, &UpdateChecker::updateFound, this, &MainWindow::onUpdateFound);
    connect(updateChecker, &UpdateChecker::noArtifact, this, &MainWindow::onUpdateNoArtifact);
    connect(updateChecker, &UpdateChecker::upToDate, this, &MainWindow::onUpdateUpToDate);
    connect(updateChecker, &UpdateChecker::checkFailed, this, &MainWindow::onUpdateFailed);
    connect(ui->actionCheckUpdates, &QAction::triggered, this, [this] {
        // Explicit request: re-arm the session dismissal first.
        updateLaterVersion.clear();
        updateChecker->check(true);
    });
    connect(ui->actionTestUpdateReplace, &QAction::triggered, this,
            &MainWindow::onActionTestUpdateReplace);
    connect(ui->actionDictionaries, &QAction::triggered, this, [this] { openDictionaries(); });
    updateTimer = new QTimer(this);
    updateTimer->setInterval(3600 * 1000);
    connect(updateTimer, &QTimer::timeout, this, [this] {
        if (SettingsStore::shared().current().checkUpdates()) {
            updateChecker->check(false);
        }
    });
    if (SettingsStore::shared().current().checkUpdates()) {
        updateTimer->start();
        QTimer::singleShot(30000, this, [this] {
            if (SettingsStore::shared().current().checkUpdates()) {
                updateChecker->check(false);
            }
        });
    }
    connect(recognizer, &RecognizerWidget::panelClosed, this, &MainWindow::onRecognizerClosed);
    connect(recognizer, &RecognizerWidget::candidateAccepted, ui->centralwidget,
            &DictionaryWidget::submit);
    connect(recognizer, &RecognizerWidget::candidateDoubleClicked, ui->centralwidget,
            &DictionaryWidget::openKanjiInfo);
    connect(recognizer, &RecognizerWidget::queryCursorLeft, ui->centralwidget,
            &DictionaryWidget::moveCursorLeft);
    connect(recognizer, &RecognizerWidget::queryCursorRight, ui->centralwidget,
            &DictionaryWidget::moveCursorRight);
    connect(recognizer, &RecognizerWidget::queryBackspace, ui->centralwidget,
            &DictionaryWidget::backspaceAtCursor);
    connect(ui->centralwidget, &DictionaryWidget::toggleRecognizer, this,
            &MainWindow::toggleRecognizer);
    // First-run data: required artifacts missing means the
    // dictionary + handwriting views sit empty, so offer the
    // download immediately (deferred past show, like the update
    // check below).
    QTimer::singleShot(0, this, &MainWindow::checkData);
    connect(qApp, &QApplication::focusChanged, this, &MainWindow::onFocusChanged);
    qApp->installEventFilter(this);
    // Window-level kanji hover (one shared card; recreated with
    // the forms on dev reload).
    kanjiHover = new KanjiHover(this, ui->centralwidget->kanjiData());

    // Dev only (discarded in release): rebuild both content forms
    // from the .ui files on disk. Recognizer/search state survives;
    // geometry does too (only the forms are swapped).
    if constexpr (kDevUiLoader) {
        QAction *reloadUi = ui->menuFile->addAction(tr("Reload UI (dev)"));
        reloadUi->setShortcut(QKeySequence(Qt::Key_F5));
        connect(reloadUi, &QAction::triggered, this, &MainWindow::reloadDevUi);
    }
    watchDevUi();
}

MainWindow::~MainWindow() {
    // Unhook app-level delivery first: teardown moves focus, which
    // would otherwise invoke slots on a half-destroyed object.
    qApp->removeEventFilter(this);
    disconnect(qApp, &QApplication::focusChanged, this, &MainWindow::onFocusChanged);
    delete ui;
}

void MainWindow::restoreSearchFocus() {
    if (!isVisible() || QApplication::activeModalWidget() != nullptr) {
        return;
    }
    if (!isActiveWindow()) {
        activateWindow();
    }
    ui->centralwidget->focusSearchInput();
    QTimer::singleShot(0, this, [this] {
        if (!isVisible() || QApplication::activeModalWidget() != nullptr) {
            return;
        }
        if (!isActiveWindow()) {
            activateWindow();
        }
        ui->centralwidget->focusSearchInput();
    });
}

void MainWindow::toggleRecognizer(bool visible) {
    setRecognizerVisible(visible);
    // The toggle button keeps keyboard access, but focus belongs in
    // the field: leaving it on the button drops the query selection
    // on the next strip click (same replacement guarantee as the
    // strip NoFocus fix).
    ui->centralwidget->focusSearchInput();
}

void MainWindow::openDictionaries() {
    // Modeless: downloads run in the background while the views
    // keep working; landed files reload both views at once.
    auto *dialog = new DictionaryManagerDialog(this);
    connect(dialog, &DictionaryManagerDialog::dataChanged, this, [this] {
        ui->centralwidget->refreshArtifacts();
        recognizer->reloadModel();
    });
    connect(dialog, &QObject::destroyed, this, [this] { restoreSearchFocus(); });
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::checkData() {
    for (const QString &file : DataPaths::requiredFiles()) {
        if (!QFile::exists(DataPaths::filePath(file))) {
            openDictionaries();
            return;
        }
    }
    // The handwriting pack is required too (panel and kanji
    // hover cards need it); the dialog is its only download
    // surface.
    if (!ModelPacks::isCached()) {
        openDictionaries();
    }
}

void MainWindow::openSettings() {
    // The dialog only reports: theme, readings, and updates apply
    // on change; OK additionally commits a staged scale (closing
    // the window for in-process recreation), Cancel drops it.
    SettingsDialog dialog(this);
    connect(&dialog, &SettingsDialog::settingsChanged, this,
            [this, &dialog] { (void)applyAppearance(dialog.currentSettings()); });
    if (dialog.exec() == QDialog::Accepted) {
        (void)applyAppearance(dialog.currentSettings());
    }
    // Back from the modal: keyboard focus returns to the query field
    // (the scale-change path is already closing for recreation).
    if (!recreateRequested) {
        restoreSearchFocus();
    }
}

void MainWindow::syncMenuBarPalette() {
    // Breeze paints the menu bar from its own theme colors and
    // ignores even an explicitly set widget palette, so a forced
    // Light/Dark mode would leave the bar behind: give the bar a
    // palette-driven style (Fusion) while a mode is forced,
    // native styling otherwise. (Kvantum never reaches this
    // branch: forced modes already divert it to Breeze/Fusion in
    // applyStyle.) Runs at construction, first show (a per-widget
    // style set before first show does not take effect on
    // painting), and every appearance apply.
    auto *bar = ui->menubar;
    const bool forced = SettingsStore::shared().current().mode() != ThemeMode::System;
    const bool breeze = QApplication::style() != nullptr &&
                        QApplication::style()->objectName().startsWith(QStringLiteral("breeze"),
                                                                       Qt::CaseInsensitive);
    if (forced && breeze) {
        if (!bar->property("menuBarStyleOverride").toBool()) {
            if (QStyle *fusion = QStyleFactory::create(QStringLiteral("fusion"))) {
                fusion->setParent(bar);
                bar->setStyle(fusion);
                bar->setProperty("menuBarStyleOverride", true);
            }
        }
    } else if (bar->property("menuBarStyleOverride").toBool()) {
        bar->setStyle(QApplication::style());
        bar->setProperty("menuBarStyleOverride", false);
    }
    bar->setPalette(QApplication::palette());
}

/// Persist changed appearance; true when the scale changed and the
/// window is closing for recreation. Unchanged is a no-op (false).
bool MainWindow::applyAppearance(const AppSettings &selected) {
    if (selected == SettingsStore::shared().current()) {
        return false;
    }
    const bool scaleChanged =
        !qFuzzyCompare(selected.scale() + 1.0, SettingsStore::shared().current().scale() + 1.0);
    const double oldScale = SettingsStore::shared().current().scale();
    // Publish first (readings repaint through the subscription),
    // then persist the same value.
    SettingsStore::shared().set(selected);
    AppSettings::shared().save();
    if (scaleChanged) {
        // Memorized widths are old-scale pixels: rescale once so
        // the fresh window keeps their share of the table.
        MemorizedState::rescaleWidths(selected.scale() / oldScale);
    }
    if (!scaleChanged) {
        // Non-scale changes take effect immediately (style +
        // palette + font; the style step can reset the font, so
        // the scaled font below always wins last): persist,
        // repaint, stay open. Readings re-render the same way
        // (no recreation needed).
        selected.apply();
        syncMenuBarPalette();
        recognizer->update();
        return false;
    }
    // Scale moves every geometry: apply the font now and recreate
    // the window in-process (main() loops). The settings warning
    // still says restart: a fresh window is one.
    AppSettings::shared().apply();
    recreateRequested = true;
    close();
    QApplication::quit();
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void MainWindow::onUpdateFound(const QString &version, const QString &notes, const QString &asset,
                               const QString &url, qint64 size) {
    if (!updateLaterVersion.isEmpty() && updateLaterVersion == version) {
        // "Later" this session: nag again only after relaunch.
        return;
    }
    UpdatePrompt prompt(version, notes, true, this);
    if (prompt.exec() != QDialog::Accepted) {
        if (prompt.skipVersion()) {
            MemorizedState::setSkippedUpdateVersion(version);
        } else {
            updateLaterVersion = version;
        }
        restoreSearchFocus();
        return;
    }
    if (prompt.skipVersion()) {
        MemorizedState::setSkippedUpdateVersion(version);
    }
    auto *progress = new UpdateProgress(version, url, asset, size, this);
    connect(progress, &UpdateProgress::downloadFinished, this, &MainWindow::onDownloadFinished);
    connect(progress, &UpdateProgress::downloadFailed, this, &MainWindow::onDownloadFailed);
    progress->start();
}

void MainWindow::onUpdateNoArtifact(const QString &version, const QString &notes) {
    if (!updateLaterVersion.isEmpty() && updateLaterVersion == version) {
        return;
    }
    UpdatePrompt prompt(version, notes, false, this);
    prompt.exec();
    if (prompt.skipVersion()) {
        MemorizedState::setSkippedUpdateVersion(version);
    } else {
        updateLaterVersion = version;
    }
    restoreSearchFocus();
}

void MainWindow::onUpdateUpToDate() {
    QMessageBox::information(
        this, tr("No updates"),
        tr("bakajiten %1 is the latest version.").arg(QCoreApplication::applicationVersion()));
    restoreSearchFocus();
}

void MainWindow::onUpdateFailed(const QString &reason) {
    QMessageBox::warning(this, tr("Update check failed"), reason);
    restoreSearchFocus();
}

void MainWindow::onDownloadFinished(const QString &path) {
    UpdateInstaller::Plan install;
    QString reason;
    if (!UpdateInstaller::plan(path, install, reason)) {
        QMessageBox::warning(this, tr("Update failed"), reason);
        restoreSearchFocus();
        return;
    }
    confirmRestartAndRelaunch(tr("Update downloaded"),
                              install.replacesRunning
                                  ? tr("The update is installed. Restart now to switch to it?")
                                  : tr("The update is ready (%1). Restart now to switch to it?")
                                        .arg(install.installedPath),
                              install);
}

void MainWindow::onActionTestUpdateReplace() {
    // Debug hook: the swap helper runs against a copy of our own
    // binary, so the restart-with-replacement path is exercised
    // without waiting for a release. The Windows helper logs to
    // %TEMP%\bakajiten-update.log either way.
    UpdateInstaller::Plan install;
    QString reason;
    if (!UpdateInstaller::planSelfSwap(install, reason)) {
        QMessageBox::warning(this, tr("Update test failed"), reason);
        restoreSearchFocus();
        return;
    }
    confirmRestartAndRelaunch(
        tr("Test update replacement"),
        tr("Replace %1 with a copy of the running binary and restart? (Windows swap log: "
           "%TEMP%\\bakajiten-update.log)")
            .arg(install.installedPath),
        install);
}

bool MainWindow::confirmRestartAndRelaunch(const QString &title, const QString &body,
                                           const UpdateInstaller::Plan &install) {
    if (QMessageBox::question(this, title, body) != QMessageBox::Yes) {
        restoreSearchFocus();
        return false;
    }
    // Hand off to the installed binary (Unix) or the swap helper
    // (Windows), then quit.
    QProcess::startDetached(install.program, install.arguments);
    QApplication::quit();
    return true;
}

void MainWindow::onDownloadFailed(const QString &reason) {
    QMessageBox::warning(this, tr("Download failed"), reason);
    restoreSearchFocus();
}

void MainWindow::setRecognizerVisible(bool visible) {
    if (visible) {
        // Popover anchor: panel top-left at the button's bottom-left,
        // clamped so the panel stays inside the central widget (small
        // windows, long panels).
        const QPoint anchor = ui->centralwidget->recognizerButtonAnchor();
        const int x =
            qBound(0, anchor.x(), qMax(0, ui->centralwidget->width() - recognizer->width()));
        const int y =
            qBound(0, anchor.y(), qMax(0, ui->centralwidget->height() - recognizer->height()));
        recognizer->move(x, y);
    }
    recognizer->setVisible(visible);
    ui->centralwidget->setRecognizerVisible(visible);
    if (visible) {
        recognizer->raise();
        // Typing continues while drawing: the query field takes
        // focus (the auto-hide policy exempts it, like the panel).
        ui->centralwidget->focusSearchInput();
    }
}

void MainWindow::onRecognizerClosed() { setRecognizerVisible(false); }

void MainWindow::reloadDevUi() {
    ui->centralwidget->reloadUi();
    recognizer->reloadUi();
    // Forms rebuilt: the hover controller's scrollbar connections
    // point at dead widgets — rebuild it over the fresh ones.
    delete kanjiHover;
    kanjiHover = new KanjiHover(this, ui->centralwidget->kanjiData());
    // The rebuilt search form is added last; reassert the popup
    // above it (popups stack over the parent, but the fresh form
    // can still claim the top child slot).
    recognizer->raise();
}

void MainWindow::watchDevUi() {
    if constexpr (!kDevUiLoader) {
        return;
    } else {
        uiWatcher = new QFileSystemWatcher(this);
        const QStringList forms = uiFormFiles();
        uiWatcher->addPaths(forms);
        qCInfo(uiLoaderLog) << "watching" << forms.size() << ".ui file(s)";
        uiReloadTimer = new QTimer(this);
        uiReloadTimer->setSingleShot(true);
        uiReloadTimer->setInterval(300);
        connect(uiWatcher, &QFileSystemWatcher::fileChanged, this, &MainWindow::onUiFileChanged);
        connect(uiReloadTimer, &QTimer::timeout, this, &MainWindow::reloadDevUi);
    }
}

void MainWindow::onUiFileChanged(const QString &path) {
    // Atomic-save editors replace the file: re-add vanished paths so
    // the next save still fires.
    if (!uiWatcher->files().contains(path)) {
        uiWatcher->addPath(path);
    }
    // Coalesce the burst a single save produces.
    uiReloadTimer->start();
}
