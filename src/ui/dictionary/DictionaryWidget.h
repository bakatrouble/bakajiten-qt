#pragma once

#include "dict.hpp"

#include "core/state/SearchStore.h"

#include <QString>
#include <QVector>
#include <QWidget>

namespace Ui {
class DictionaryWidget;
}
class DictionaryModel;
class DictionaryTableDelegate;
class KanaInput;
class KanjiDialog;
class KanjiInfo;
class KanjiTooltip;
class QLineEdit;
class QToolButton;
struct ArticleDisplay;
struct ElementDisplay;
struct SenseDisplay;

/// Dictionary view: the main window's central widget, backed by the
/// `libdict` artifacts (`DictionaryModel` over the UniFFI bindings).
/// Layout comes from `DictionaryWidget.ui` — compiled uic in release,
/// QUiLoader in dev builds (same `Ui::` struct either way, see
/// `dev/UiForm.h`). Japanese text renders through the system
/// fontconfig fonts, so no bundled-font work is needed here.
class DictionaryWidget : public QWidget {
    Q_OBJECT
public:
    explicit DictionaryWidget(QWidget *parent = nullptr);
    ~DictionaryWidget() override;

    /// Drop the form and rebuild it from the .ui file on disk,
    /// keeping the current query (re-searched after rebuild).
    /// Dev builds only; no-op otherwise.
    void reloadUi();

    /// Whether a global point hits the handwriting open button.
    bool isOnRecognizerButton(const QPoint &global) const;
    /// Whether a global point hits the search field (clicks there
    /// only move the cursor while the panel is open).
    bool isOnSearchInput(const QPoint &global) const;
    /// Focus for panel-open: the query field keeps keyboard focus so
    /// typing continues while drawing; candidates insert at its
    /// cursor.
    void focusSearchInput();
    /// The query field itself (window-wide type-to-search
    /// redirection targets it).
    QLineEdit *searchField();
    /// Bottom-left of the open button, in this widget's coords
    /// (this is the panel's parent: the panel's top-left goes here).
    QPoint recognizerButtonAnchor() const;
    /// Kanji lookup for hover cards (the main window's shared
    /// KanjiHover reads through here; stable for the widget's life).
    KanjiInfo *kanjiData() const { return kanjiInfo; }
    /// Candidate pick from the panel: insert at the query cursor
    /// and search.
    void submit(const QString &query);
    /// Panel query row: step the query cursor (field keeps focus
    /// so typing continues).
    void moveCursorLeft();
    void moveCursorRight();
    /// Panel query row: delete the character before the query
    /// cursor and search.
    void backspaceAtCursor();
    /// Double-clicked kanji anywhere (table, article, candidates):
    /// show the information dialog (silently ignores kana — the
    /// emitters pass raw characters).
    void openKanjiInfo(const QString &ch);
    /// Copy the results-table / article selection when the query
    /// field holds keyboard focus (Ctrl+C lands here with the field
    /// empty of its own selection).
    bool copyViewSelection();
    /// Track which result surface was last pressed (table cell or
    /// article text) so Ctrl+C routes to that live selection.
    void noteViewPress(QWidget *watched);

    /// Re-resolve artifacts from the data dir and reload the
    /// current scope (called on first run and after dictionary
    /// downloads land).
    void refreshArtifacts();

    /// Re-render readings under the current script setting (called
    /// live when the setting changes — no research needed).
    void refreshReadings();

    void setRecognizerVisible(const bool visible) const;

protected:
    /// Article-pane hover: kanji cards under the cursor.
    bool eventFilter(QObject *watched, QEvent *event) override;
    /// Theme switch: baked article hexes outlive the palette they
    /// were rendered from, so re-render the live selection (stale
    /// dark text on a light pane is unreadable, and vice versa).
    /// PaletteChange fans out to every widget (ApplicationPalette-
    /// Change only reaches top-levels); ThemeChange covers platform
    /// switches that repolish without touching palettes.
    void changeEvent(QEvent *event) override;

signals:
    /// The handwriting button was toggled (checked = show panel).
    void toggleRecognizer(bool checked);

private slots:
    /// Immediate search (Enter, candidate pick, reload): runs the
    /// store's current inputs now instead of waiting out the text
    /// debounce.
    void onSearch();
    /// Processed store request: text/flags search, or the scope
    /// file swap. The store owns the inputs (debounce + routing);
    /// this only executes.
    void onRequest(const SearchStore::Request &request);
    /// Japanese/meaning target toggled: radio pair, exactly one on.
    /// Meaning mode disables the edge buttons and kana conversion;
    /// any switch clears the field (queries don't carry across).
    void onSearchTargetChanged();
    /// Dictionary scope switched (English/Names/Kokugo): swaps the
    /// loaded file and re-searches the live query (never clears —
    /// scope refines, it doesn't change the query language).
    void applyScopeRequest(const SearchStore::Request &request);
    /// Run one processed request against the model (shared by the
    /// immediate path and the store stream). True when it searched
    /// or cleared (false when parked behind loading or
    /// mid-composition — the retrigger still owns the search).
    bool executeRequest(const SearchStore::Request &request);
    /// Row selection moved: show and render the article pane, or
    /// hide it when nothing is selected.
    void onSelectionChanged();
    /// Splitter dragged: persist the article width (restored on the
    /// next first show).
    void onSplitMoved();
    /// Article close button: drop the row selection (same path as
    /// Escape — the pane hides with the selection).
    void onArticleClose();
    /// An article meta link was clicked: search its headword.
    void onArticleLinkActivated(const QString &query);
    /// Artifacts settled: show counts or the missing-file text.
    void onDictionariesLoaded(bool ok);
    /// Rows replaced: show hit count and time.
    void onSearchFinished(int hits, double searchMs);

private:
    /// Bind the search inputs to the store (rppqt signal
    /// sources). Runs once per form: initial build and every dev
    /// reload.
    void wireUi();
    /// Sync the target buttons, edge-button enables, and kana
    /// conversion from the store. The store owns the state
    /// (dev reloads rebuild the buttons); runs in wireUi and on
    /// every target toggle.
    void applySearchTarget();
    /// Size the target toggles: text width fits, height matches
    /// the square siblings. Runs after every fitToolButtons.
    void fitTargetButtons();
    /// Sync the scope combo from the store. The store owns the
    /// state (dev reloads rebuild the combo); runs in wireUi.
    void applyScope();
    /// Artifact path for a scope index (empty when that file is
    /// missing — its combo option is disabled then).
    QString scopePath(int index) const;
    /// Scope label for the status line (combo item text).
    QString scopeLabel(int index) const;
    /// Pin the dismiss chip to the article viewport's top-right.
    void placeArticleClose();
    /// Child space in the splitter (frame always; the handle only
    /// while shown — it lags the just-shown pane, when it overlays
    /// instead of taking space).
    int splitterRoom() const;

    Ui::DictionaryWidget *ui = nullptr;
    /// Loader-built form (dev only; null with compiled uic).
    QWidget *devForm = nullptr;
    /// Search inputs (edge mode, target, scope, field text) live in
    /// the SearchStore singleton — fresh widgets reset it below so
    /// every window starts from the defaults, and dev reloads
    /// re-sync the rebuilt controls from it.
    /// Resolved artifact paths (empty when the file is missing;
    /// the combo option is disabled then).
    QString wordsPath;
    QString namesPath;
    QString kokugoPath;
    /// Query typed while artifacts load: run once ready.
    QString pendingQuery;
    /// Last text actually searched or cleared (immediate and
    /// debounced alike): the debounce equivalent of stopping the
    /// old QTimer on Enter — a debounced duplicate of an
    /// already-run query is dropped instead of replacing rows a
    /// second time.
    QString lastImmediate;
    /// Results model (owns its dict thread; outlives the form across
    /// dev reloads).
    DictionaryModel *model = nullptr;
    /// Results-cell styling (installed per form; outlives reloads).
    DictionaryTableDelegate *delegate = nullptr;
    /// IME romaji buffer behind the search field (rebound per form).
    KanaInput *kanaInput = nullptr;
    /// Kanji hover info (optional `kanji.bin`; outlives the form).
    KanjiInfo *kanjiInfo = nullptr;
    /// Kanji information dialog (double-click anywhere; lazy).
    KanjiDialog *kanjiDialog = nullptr;
    /// Article dismiss chip (overlay child of the article viewport;
    /// rebuilt per form like the rest of `ui`).
    QToolButton *articleClose = nullptr;
    /// Query-field selection snapshot across transient focus moves
    /// (menus, combo popups, dialogs): focus-out clears the native
    /// selection, focus-in restores it when the text did not change.
    int savedSelectionStart = -1;
    int savedSelectionLength = 0;
    QString savedSelectionText;
    /// Last result surface pressed (article text vs table cells):
    /// Ctrl+C copies that surface's live selection.
    bool copyFromArticle = false;
};
