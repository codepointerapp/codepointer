/**
 * \file qmdieditor
 * \brief Definition of the main editor for the IDE
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <memory>

#include <QFuture>
#include <QFutureWatcher>
#include <QMap>
#include <QStyledItemDelegate>
#include <QToolButton>

// needed only for CommandArgs
#include <pluginmanager.h>
#include <qmdiclient.h>

#include "codeeditorinterface.h"
#include "endlinestyle.h"

class QFileSystemWatcher;
class QPushButton;
class QComboBox;
class QLineEdit;

class TextPreview;
class TextOperationsWidget;
class SharedHistoryModel;
class CodeEditorFactory;

namespace Ui {
class BannerMessage;
}

/**
A source editor with MDI interface.
This class will be a very rich text editor which will also have a set of toolbars and menus
available for the qmdiHost.

@author Diego Iastrubni <diegoiast@gmail.com>
*/
class qmdiEditor : public QWidget, public qmdiClient {
    Q_OBJECT

  public:
    qmdiEditor(QWidget *p, CodeEditorFactory *factory);
    ~qmdiEditor();

    virtual bool saveClientContent() override;
    virtual bool reloadClientContent() override;
    virtual bool canCloseClient(CloseReason reason = CloseReason::CloseTab) override;
    virtual QString mdiClientFileName() override;
    virtual std::optional<std::tuple<int, int, int>> get_coordinates() const override;
    virtual qmdiClientState getState() const override;
    virtual void setState(const qmdiClientState &state) override;
    virtual void on_client_merged(qmdiHost *host) override;
    virtual void on_client_unmerged(qmdiHost *host) override;

    void setupActions();
    inline bool getModificationsLookupEnabled() const { return fileModifications; }
    void setModificationsLookupEnabled(bool);
    void setEditorFont(const QFont &newFont);
    void setEditorHighlighter(QString id);
    void setEditorThemeFile(const QString &themeFile);
    QString editorThemeFile() const;
    QStringList themes() const { return textEditor->themes(); }
    QString themeDisplayName(const QString &themeFile) const {
        return textEditor->themeDisplayName(themeFile);
    }
    inline void setEditorMarkWord(bool b) { textEditor->setMarkCurrentWord(b); }

    bool isLocalToolbarVisible() const;
    void setLocalToolbarVisible(bool state) const;

    void setPreviewEnabled(bool enabled);
    void setPreviewVisible(bool enabled);
    bool isPreviewRequested();
    bool isPreviewVisible() const;

    void setHistoryModel(SharedHistoryModel *model);

    inline const QString &getSyntaxID() const { return this->syntaxLangID; }
    inline const QString &getIndentatorID() const { return this->indentationID; }

    bool isMarkDownDocument() const;
    bool isXPMDocument() const;
    bool isSVGDocument() const;
    bool isXMLDocument() const;
    bool isJSONDocument() const;
    bool isQtUiDocument() const;
    inline bool hasPreview() const {
        return isMarkDownDocument() || isXPMDocument() || isSVGDocument() || isXMLDocument() ||
               isJSONDocument() || isQtUiDocument();
    }

    QString getSelectedText() const;
    /// Full buffer contents - what the user sees, not what is on disk.
    QString getContent() const;
    /// Cursor position, or the selection when there is one. All values 0-based,
    /// matching LSP ranges.
    using Range = CodeEditor::TextRange;
    Range selectionRange() const;
    /// A replacement within this document. 0-based, matching LSP ranges.
    using TextEdit = CodeEditor::TextEdit;
    /// Applies replacements as one undoable action. The caller must have sorted
    /// them bottom-up; ranges are stated against the current document.
    ///
    /// No diagnostic bookkeeping is needed here: diagnostics are attributed to
    /// their owner and cleared by owner, so nothing has to remember which line
    /// each one was on and an edit that shifts the lines cannot strand them.
    ///
    /// When expectedOldName is non-empty the edits are treated as a rename: each
    /// range must still cover exactly that identifier, and if any does not, none
    /// are applied and a message is shown. That makes a reply computed against a
    /// stale revision harmless instead of half-applying it. Pass it only for
    /// renames - ordinary edits use the plain path.
    bool applyTextEdits(const QList<TextEdit> &edits, const QString &expectedOldName = {});

    // Attributed diagnostics, forwarded to qutepart. `owner` is a logical name -
    // "clangd", "clang-tidy" - so a server that restarts keeps its identity and
    // cannot strand the marks of the run it replaced.
    using Diagnostic = CodeEditor::Diagnostic;
    using DiagnosticSeverity = CodeEditor::DiagnosticSeverity;
    inline void setDiagnostic(int line, const Diagnostic &diagnostic) {
        textEditor->setDiagnostic(line, diagnostic);
    }
    inline void clearDiagnostics(const QString &owner) { textEditor->clearDiagnostics(owner); }
    /// Drops every attributed diagnostic, leaving the unowned setLineError marks
    /// that ProjectManager paints onto the same editor untouched.
    inline void clearAllDiagnostics() { textEditor->clearAllDiagnostics(); }
    inline QList<Diagnostic> diagnosticsOn(int line) const {
        return textEditor->diagnosticsOn(line);
    }

    /// When set, the completion provider is the only source of suggestions -
    /// keywords and words scraped from the buffer are suppressed.
    inline void setCompletionExclusive(bool exclusive) {
        textEditor->setCompletionExclusive(exclusive);
    }

  signals:
    /// The buffer changed. Emitted on every keystroke, so consumers that do
    /// expensive work (LSP document sync) must debounce.
    void contentChanged();
    /// The file was read from the disk, also when reloading it.
    void contentLoaded();
    /// Emitted after every successful save.
    void contentSaved();
    void markAreaClicked(int line);
    /// Emitted after a successful save that changed the file name.
    void fileNameChanged(const QString &newName);
    /// The user clicked the reopen link in a backend-advice banner.
    void reopenRequested();

  public slots:
    void on_fileChanged(const QString &filename);
    void displayBannerMessage(QString message, int time);
    void hideBannerMessage();

    void newDocument();
    void setPlainText(const QString &plainText);
    void reload();
    bool doSave(bool forceNoFormat = false);
    bool doSaveAs(bool forceNoFormat = false);
    bool loadFile(const QString &fileName);
    bool saveFile(const QString &fileName, bool makeExecutable, bool forceNoFormat = false);
    void doSaveNoFormat();
    void transformBlockToUpper();
    void transformBlockToLower();
    void transformBlockCase();
    void toggleHeaderImpl();
    void loadContent(bool useBackup);
    QFuture<void> reformatContent();
    QFuture<bool> isFileInProject();
    QFuture<CommandArgs> getProjectDetails();

    void chooseHighliter(const QString &newText);
    void chooseIndenter(const QAction *action);
    void findText(const QString &text);
    void updateInternalMappings(const QString &baseDir);
    void mapAllLinesToFile(const QString &fileName);

  private slots:
    void updateFileDetails();
    void updateIndenterMenu();
    void updateHighlighterMenu();
    void updatePreview();

    void fileMessage_clicked(const QString &s);
    void hideTimer_timeout();
    void updateClientName();
    void onTextModified();
    void autoSave();

  public:
    struct StateConstants {
        static constexpr const char *LINE = "line";
        static constexpr const char *COLUMN = "column";
        static constexpr const char *OLD_LINE = "row";
        static constexpr const char *OLD_COLUMN = "col";
        static constexpr const char *ZOOM = "zoom";
        static constexpr const char *SEL_ANCHOR = "sel-anchor";
        static constexpr const char *SEL_POSITION = "sel-position";
        static constexpr const char *UUID = "uuid";
        static constexpr const char *READ_ONLY = "read-only";
        static constexpr const char *BASE_DIR = "basedir";
        static constexpr const char *SCROLL = "scroll";
        static constexpr const char *TEXT = "scroll";
    };

    QString originalLineEnding = "\n";
    EndLineStyle endLineStyle = EndLineStyle::KeepOriginalEndline;
    FormatCodeOnSave formatOnSave = FormatCodeOnSave::Never;

    bool trimSpacesOnSave = false;
    bool autoPreview = true;

    // No longer inheriting Qutepart, instead use "static inheritance"
    void goTo(int line, int column);
    inline void setLineWrapMode(CodeEditor::WrapMode mode) { textEditor->setLineWrapMode(mode); }
    inline void setDrawAnyWhitespace(bool b) { textEditor->setDrawAnyWhitespace(b); }
    inline void setDrawIndentations(bool b) { textEditor->setDrawIndentations(b); }
    inline void setBracketHighlightingEnabled(bool b) {
        textEditor->setBracketHighlightingEnabled(b);
    }
    inline void setSoftLineWrapping(bool value) { textEditor->setSoftLineWrapping(value); }
    inline void setLineNumbersVisible(bool b) { textEditor->setLineNumbersVisible(b); }
    inline void setSmartHomeEnd(bool b) { textEditor->setSmartHomeEnd(b); }
    inline void setDrawSolidEdge(bool b) { textEditor->setDrawSolidEdge(b); }
    inline void setLineLengthEdge(int l) { textEditor->setLineLengthEdge(l); }
    inline void removeMetaData() { textEditor->removeMetaData(); }
    inline void setMetaDataMessage(int lineNumber, const QString &message) {
        textEditor->setLineMessage(lineNumber, message);
    }
    inline void setLineBookmark(int lineNumber, bool value) {
        textEditor->setLineBookmark(lineNumber, value);
    }
    inline void setLineWarning(int lineNumber, bool value) {
        textEditor->setLineWarning(lineNumber, value);
    }
    inline void setLineError(int lineNumber, bool value) {
        textEditor->setLineError(lineNumber, value);
    }
    inline void setLineInfo(int lineNumber, bool value) {
        textEditor->setLineInfo(lineNumber, value);
    }
    inline void setLineBreakpoint(int lineNumber, bool value) {
        textEditor->setLineBreakpoint(lineNumber, value);
    }
    /// Empty optional if the editor cannot show breakpoints, or the file is not loaded yet.
    std::optional<QList<int>> breakpoints() const;
    inline void setLineExecuting(int lineNumber, bool value) {
        textEditor->setLineExecuting(lineNumber, value);
    }
    inline void clearLineExecuting() { textEditor->clearLineExecuting(); }
    inline bool isEmpty() const { return textEditor->isEmpty(); }
    inline void foldTopLevel() const { textEditor->foldTopLevel(); }
    inline void setMarkAreaVisible(bool value) const { textEditor->setMarkAreaVisible(value); }
    inline void setFoldingAreaVisible(bool value) const {
        textEditor->setFoldingAreaVisible(value);
    }
    inline void setMinimapVisible(bool value) const { textEditor->setMinimapVisible(value); }
    void setReadOnly(bool b);
    inline CodeEditorInterface *getCodeEditor() const { return textEditor.get(); }
    inline CodeEditorFactory *factory() const { return editorFactory; }
    inline void setHighlighter(const QString &languageId) {
        textEditor->setHighlighter(languageId);
    }
    inline void setIndentAlgorithm(CodeEditor::IndentAlgorithm alg) {
        textEditor->setIndentAlgorithm(alg);
    }

  protected:
    virtual void focusInEvent(QFocusEvent *event) override;
    virtual bool eventFilter(QObject *watched, QEvent *event) override;

    void handleTabSelected();
    void handleTabDeselected();
    void handleWordTooltip(const QPoint &localPosition, const QPoint &globalPosition);
    QFuture<CommandArgs> getCommandForLocation(const QPoint &localPosition, const QString &cmd);
    QFuture<CommandArgs> getSuggestionsForCurrentWord(const QPoint &localPosition);
    QFuture<CommandArgs> getReferencesForCurrentWord(const QPoint &localPosition);
    QFuture<CommandArgs> getTooltipsForPosition(const QPoint &localPosition);
    QFuture<QSet<CodeEditor::CompletionItem>>
    getTagCompletions(const QString &prefix, const QString &previousWord, const QString &separator);

    /// Called on text edits and cursor moves. Restarts the debounce timer while
    /// the caret sits inside a function call's argument list, so LSP signature
    /// help keeps the call tip current as arguments are typed. The `textEdited`
    /// flag distinguishes the two sources: typing inside a call always re-asks
    /// (the active parameter may have changed); a plain cursor move only
    /// re-asks while a call tip is already expected, so scrolling or moving the
    /// caret through the argument list with the keyboard does not make the
    /// server re-answer for text it has already seen.
    void maybeScheduleSignatureHelp(bool textEdited);
    /// Sends GlobalCommands::SignatureHelp for the caret position and shows the
    /// returned tooltip as a qutepart call tip.
    void requestSignatureHelp();
    /// True when the caret is directly inside the argument list of a call.
    bool isInsideCall() const;

    /// Sends GlobalCommands::CodeAction for the current selection and, once the
    /// server answers, shows the actions in a popup at the caret. Does nothing
    /// when there is no server for the file or it offers nothing.
    void requestCodeActions();
    /// The quiet half: asks the same question but only moves the marker in the
    /// margin, never opens a menu. Fired on a debounce after the caret moves,
    /// which is what every editor surveyed does.
    void probeCodeActions();
    /// Moves or removes the availability mark. Only ever one line holds it, so
    /// clearing cannot strand a stale mark on a line an edit has moved.
    void setCodeActionMark(int line, bool available);
    /// Turns a {Name, Type, Tags} entry from that reply into menu entries and
    /// applies whichever one is picked.
    void showCodeActionMenu(const CommandArgs &result);
    /// Fire-and-forget dispatch, so an action outlives the menu it was picked from.
    void applyChosenCodeAction(const QVariant &entry);

    /// Opens an inline edit box over the symbol at `position` (the point the
    /// context menu was opened at, since a right-click does not move the caret),
    /// pre-filled with its current name. Accepting it sends
    /// GlobalCommands::RenameSymbol and shows any message the plugin returns in
    /// the banner; Escape or losing focus discards it.
    void requestRename(const QPoint &position);
    /// Sends the rename with the name the inline box collected. `line` and
    /// `column` are the 0-based position of the symbol being renamed.
    void applyInlineRename(const QString &newName, int line, int column, const QString &content);
    /// Takes the name currently in the inline box, takes the box down, and sends
    /// the rename. Driven from the key filter rather than returnPressed() so the
    /// key that commits can also be consumed, and so it cannot reach the editor
    /// underneath as a newline.
    void commitInlineRename();
    /// Re-anchors the inline box clear of the symbol it was opened on - above it
    /// when there is room, below it otherwise - and hides it if the symbol is no
    /// longer in the document.
    void repositionInlineRename();
    /// Takes down the inline box without sending anything.
    void hideInlineRename();

    /// Opens the "Follow symbol" submenu for the symbol under the caret (F12).
    void showFollowSymbolMenu();
    /// Opens the references side panel for the symbol under the caret (Shift+F12).
    void showReferencesMenu();
    /// Opens the inline rename box for the symbol under the caret (F2).
    void showRenameSymbol();

  private:
    QString getShortFileName();
    void showContextMenu(const QPoint &localPosition, const QPoint &globalPosition);
    QString getBackupFileName() const;
    void saveBackup();
    void loadBackup();
    void deleteBackup();

    /// True when this editor's window is active and this is its current tab.
    /// A background tab is treated like an unfocused window: putting a modal
    /// question in front of the user for a file they cannot see is no better
    /// than doing it while the application itself is in the background.
    bool isFocusedEditor() const;
    /// Asks whether to discard the in-memory changes and read the file again.
    /// Uses the modal dialog while focused, and the banner with the same two
    /// choices (reload / keep) otherwise, so an out-of-focus window never grabs
    /// the keyboard. Returns true only when the reload was actually performed.
    bool promptReload(const QString &question);
    /// Freezes the buffer while a reload question is outstanding, remembering
    /// whether it was writable before so the decision can restore that state.
    void lockForReloadPrompt();
    void unlockAfterReloadPrompt();

    CodeEditorFactory *editorFactory = nullptr;
    std::unique_ptr<CodeEditorInterface> textEditor;
    TextOperationsWidget *operationsWidget = nullptr;
    QString syntaxLangID;
    QString indentationID;

    QFileSystemWatcher *fileSystemWatcher;
    QWidget *banner;
    Ui::BannerMessage *ui_banner;
    /// Frameless line edit drawn on the viewport over the symbol being renamed,
    /// so the name is typed where the symbol is instead of in a dialog. Null
    /// until the first rename, then kept and reused.
    QLineEdit *renameEdit = nullptr;
    /// The 0-based position of the symbol `renameEdit` was opened on, so a late
    /// commit still names the right place even if the text has not moved.
    int renameLine = -1;
    int renameColumn = -1;
    int m_timerHideout;
    bool readOnlyBeforeReloadPrompt = false;
    bool reloadPromptPending = false;
    /// One countdown for the banner, so replacing a message also replaces its
    /// timer. Chained singleShots could otherwise hide a newer, persistent
    /// message when an older countdown finally ran out.
    QTimer *bannerTimer = nullptr;
    bool fileModifications = true;
    QTimer *loadingTimer = nullptr;
    QTimer *fileChangedTimer = nullptr;
    bool documentHasBeenLoaded = true;

    qmdiClientState savedState;

    QString fileName;
    QMenu *bookmarksMenu;
    QMenu *textOperationsMenu;
    QMenu *codeActionsSubmenu = nullptr;
    QMenu *foldingMenu;

    QComboBox *comboChangeHighlighter = nullptr;
    QToolButton *buttonChangeIndenter = nullptr;
    QPushButton *previewButton = nullptr;
    QWidget *toolbar = nullptr;
    TextPreview *textPreview;

    QAction *actionSave = nullptr;
    QAction *actionSaveAs = nullptr;
    QAction *actionSaveNoFormat = nullptr;
    QAction *actionUndo = nullptr;
    QAction *actionRedo = nullptr;
    QAction *actionCopy = nullptr;
    QAction *actionCut = nullptr;
    QAction *actionPaste = nullptr;
    QAction *actionFind = nullptr;
    QAction *actionFindNext = nullptr;
    QAction *actionFindPrev = nullptr;
    QAction *actionReplace = nullptr;
    QAction *actionGotoLine = nullptr;
    QAction *actionCapitalize = nullptr;
    QAction *actionLowerCase = nullptr;
    QAction *actionChangeCase = nullptr;
    QAction *actionCopyFileName = nullptr;
    QAction *actionCopyFilePath = nullptr;
    QAction *actionToggleHeader = nullptr;
    QAction *actionTogglePreview = nullptr;
    QAction *actionCodeActions = nullptr;
    QAction *actionFollowSymbol = nullptr;
    QAction *actionFindReferences = nullptr;
    QAction *actionRenameSymbol = nullptr;

    struct diffLineNumber {
        QString file;
        int oldLine = -1;
        int newLine = -1;
    };
    // When loading a path/diff file - this maps between lines
    // and the file and offset inside it.
    QMap<int, diffLineNumber> patchMappings;

    struct {
        struct diffLineNumber {
            QString file;
            int oldLine = -1;
            int newLine = -1;
        };
        // When loading a path/diff file - this maps between lines
        // and the file and offset inside it.
        QMap<int, diffLineNumber> mappings;
        QString baseDir;
    } diffMetadata;

    QTimer *autoSaveTimer = nullptr;
    // Debounces signature-help requests while the caret is inside a function call.
    QTimer *signatureHelpTimer = nullptr;
    QFutureWatcher<CommandArgs> signatureHelpWatcher;
    QFutureWatcher<CommandArgs> codeActionWatcher;
    QTimer *codeActionTimer = nullptr;
    /// Distinguishes the debounced probe from a user pressing Alt+Return: the
    /// probe answers with a marker, the shortcut with a menu.
    bool codeActionProbe = false;
    int codeActionProbeLine = -1;
    /// The one line currently marked, or -1. Tracked so clearing does not need
    /// to remember anything about lines that may since have shifted.
    int codeActionMarkLine = -1;
    // True while a call tip is expected: cleared when the caret leaves a call.
    // Plain cursor moves only retrigger while this is set, so moving through an
    // argument list refreshes an open tip without asking the server about text
    // it has already seen.
    bool signatureHelpActive = false;
    QString uid;
};
