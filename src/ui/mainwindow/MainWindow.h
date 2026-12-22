#pragma once

#include <QMainWindow>

#include "ui/update/UpdateInstaller.h"

class QFileSystemWatcher;
class QTimer;

namespace Ui {
class MainWindow;
}

class AppSettings;
class RecognizerWidget;
class KanjiHover;
class UpdateChecker;

/// Application main window, laid out in `MainWindow.ui`: the
/// dictionary (`DictionaryWidget`, promoted central widget) is the main
/// area; the handwriting recognizer floats over it, hidden by
/// default. It opens under the search row button (panel top-left at
/// the button's bottom-left) from the button itself, and hides on
/// click-away, focus loss, or its own close button.
/// Dev builds also auto-reload both content forms when their .ui
/// files change on disk (same path as the F5 action).
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    /// Recreate pending (scale changed): main() loops and builds a
    /// fresh window instead of exiting. Consumed per event-loop run.
    static bool consumeRecreateRequested();

protected:
    /// Click-away hides the panel, with the same exemptions as focus.
    bool eventFilter(QObject *watched, QEvent *event) override;
    /// First show focuses the query field (typing searches
    /// immediately — the first tab-stop would take it otherwise).
    void showEvent(QShowEvent *event) override;
    /// Interface font changed: the menu bar's hint updates but its
    /// laid-out height does not — relayout keeps scaled text inside.
    void changeEvent(QEvent *event) override;

private slots:
    void toggleRecognizer(bool visible);
    void onRecognizerClosed();
    /// Modal settings (interface scale et al.). A changed scale
    /// persists and recreates the window in-process (fresh
    /// geometries, same as a restart), on OK and on Apply alike.
    void openSettings();
    /// Dictionaries dialog (Help menu): download + update the data
    /// dir artifacts. On first run (required files missing) it
    /// opens so the user can start the download — nothing fetches
    /// without a click.
    void openDictionaries();
    /// First-run check: required artifacts missing means the
    /// dialog opens with their download already running.
    void checkData();
    /// Dev entry point for the F5 action (no-op in release: both
    /// reloads return false immediately).
    void reloadDevUi();
    /// A watched .ui file changed: re-arm if an atomic-save editor
    /// replaced it, then debounce the reload.
    void onUiFileChanged(const QString &path);
    /// Focus left for good: hide unless it landed in the panel, on
    /// its open button, or in a menu.
    void onFocusChanged(QWidget *old, QWidget *now);
    /// Update check answered with a downloadable build.
    void onUpdateFound(const QString &version, const QString &notes, const QString &asset,
                       const QString &url, qint64 size);
    /// Update check answered with a version but no build here.
    void onUpdateNoArtifact(const QString &version, const QString &notes);
    /// Manual check states (automatic checks stay silent).
    void onUpdateUpToDate();
    void onUpdateFailed(const QString &reason);
    /// Finished download location: offer the restart.
    void onDownloadFinished(const QString &path);
    void onDownloadFailed(const QString &reason);
    /// Shared restart offer after any install plan (real download
    /// or self-swap test): confirm, hand off, quit.
    bool confirmRestartAndRelaunch(const QString &title, const QString &body,
                                   const UpdateInstaller::Plan &install);
    /// Debug hook (Help menu): copy the running binary and run the
    /// same replacement a real update would, so the
    /// restart-with-replacement path runs against a payload that is
    /// guaranteed to exist. The Windows swap log lands in
    /// %TEMP%\\bakajiten-update.log either way.
    void onActionTestUpdateReplace();

private:
    /// Single visibility writer: panel + open-button check state,
    /// no loops (the check change is blocked from re-firing).
    void setRecognizerVisible(bool visible);
    /// Re-assert query-field keyboard focus after a dialog, menu,
    /// or popup closes (activates a window left inactive by a
    /// modal on platforms/test plugins that do not auto-activate).
    void restoreSearchFocus();
    /// Persist changed appearance; true when the scale changed and
    /// the window is closing for recreation (everything else
    /// applies live). Unchanged is a no-op (false).
    bool applyAppearance(const AppSettings &selected);
    /// Re-pin the menu bar to the application palette (Breeze
    /// paints the bar from its own theme colors, ignoring forced
    /// modes).
    void syncMenuBarPalette();

private:
    /// Watch both content .ui files; changes funnel into reloadDevUi.
    /// Dev builds only (no-op otherwise).
    void watchDevUi();

    Ui::MainWindow *ui;
    RecognizerWidget *recognizer;
    /// First show already focused the query field (restores and
    /// re-shows leave focus alone).
    bool shownOnce = false;
    /// Window-level kanji hover (shared card for the results
    /// table, the article, and the recognizer strip).
    KanjiHover *kanjiHover = nullptr;
    /// Update checks: shortly after startup, then hourly while the
    /// opt-out stays off. Manual checks run on demand instead.
    UpdateChecker *updateChecker = nullptr;
    QTimer *updateTimer = nullptr;
    /// "Later"/Close without the skip box silences that version
    /// until relaunch (never persisted, unlike the skip box).
    QString updateLaterVersion;
    /// Dev-only (null in release): .ui watcher + reload debounce.
    QFileSystemWatcher *uiWatcher = nullptr;
    QTimer *uiReloadTimer = nullptr;
};
