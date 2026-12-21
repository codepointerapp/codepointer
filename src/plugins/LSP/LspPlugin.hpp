/**
 * \file LspPlugin.hpp
 * \brief LSP plugin for the IDE
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <memory>
#include <string>
#include <vector>

#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QTimer>

#include "iplugin.h"
#include "plugins/LSP/lsp_diagnostic.hpp"
#include "plugins/LSP/lsp_synced_content.h"

class LspClientImpl;
class LspDebugWidget;
class LspReferencesWidget;
struct PendingRequest;

/// Everything a positional request needs, resolved once by the dispatcher.
/// One parameter per handler instead of the same six derived values threaded
/// through every branch.
struct LspRequest {
    QString fileName;
    LspClientImpl *server = nullptr;
    /// Absolute path, 0-based as LSP states it.
    std::string path;
    int line = 0;
    int column = 0;
    /// The requested range. Defaults to the caret when the caller sent no end.
    uint startLine = 0;
    uint startCharacter = 0;
    uint endLine = 0;
    uint endCharacter = 0;
    /// Buffer text as of the request, used to refuse a reply the buffer has
    /// outgrown.
    QString content;
};

/// One language server as configured: which binary, how to launch it, and which
/// file suffixes it serves. Serialised as an array of these, in the shape of
/// `src/plugins/LSP/servers.json`.
///
/// `suffixes` maps a file extension to the LSP languageId sent in didOpen, so a
/// single clangd can serve both "c" and "cpp".
struct LspServerDefinition {
    QString name = {};
    /// Where to get the server. Shown when the binary cannot be found, which is
    /// the only moment the answer is actually useful.
    QString homepage = {};
    QStringList arguments = {};
    QString binary = {};
    QHash<QString, QString> suffixes = {};

    void loadFromFile(const QString &fileName);
};

class QDockWidget;

/// Snapshot of one server, for the debug panel.
/// A replacement to apply, mirrored from LspClientImpl::TextEdit so the plugin
/// header does not have to include the generated lsp types.
struct LspTextEdit {
    QString file;
    QString newText;
    int startLine = 0;
    int startCharacter = 0;
    int endLine = 0;
    int endCharacter = 0;
};

// FIXME: we could merge this with LspServerDefinition
struct LspServerInfo {
    QString root;
    QString id;
    QString binary;
    QString serverName;
    bool ready = false;
    bool running = false;
    int documentCount = 0;
};

class LspPlugin : public IPlugin {
    struct Config {
        CONFIG_DEFINE(ExtraPaths, QStringList);
        qmdiPluginConfig *config = nullptr;
    };
    struct ConstConfig {
        static constexpr auto ServersJsonKey = "ServersJson";
        static constexpr auto ExtraPathsKey = "ExtraPaths";
        QString getServersJson() const { return config->getVariable<QString>(ServersJsonKey); }
        QStringList getExtraPaths() const {
            return config->getVariable<QStringList>(ExtraPathsKey);
        }
        const qmdiPluginConfig *config = nullptr;
    };

    Config getConfig() { return Config{&this->config}; }
    ConstConfig getConstConfig() const { return ConstConfig{&this->config}; }

    Q_OBJECT

  public:
    LspPlugin();
    ~LspPlugin();

    int canHandleAsyncCommand(const QString &command, const CommandArgs &args) const override;
    QFuture<CommandArgs> handleCommandAsync(const QString &command,
                                            const CommandArgs &args) override;
    void configurationHasBeenModified() override;
    void stopAllServers();

    void on_client_merged(qmdiHost *host) override;
    void on_client_unmerged(qmdiHost *host) override;

    // --- used by the debug panel -------------------------------------------
    QList<LspServerInfo> serverInfos() const;

    /// Stops one server (the one for `id` under project `root`) and starts it again
    /// for the files that are open. Other servers are left running.
    void restartServer(const QString &root, const QString &id);
    QList<QPair<QString, int>> documentsFor(const QString &root) const;
    /// Capabilities advertised by one server, as (name, value) pairs.
    QList<QPair<QString, QString>> capabilitiesFor(const QString &root,
                                                   const QString &serverId) const;
    /// Pushes `text` into the server owning `fileName`, as the editor would.
    bool syncDocument(const QString &fileName, const QString &text);

  public slots:
    /// Marks every open editor whose file is owned by a ready server as
    /// LSP-exclusive for completions, and clears the flag on the rest.
    void updateEditorCompletionMode();

    /// Announces every open, LSP-owned document to its server. Diagnostics are
    /// only published for documents the server has been told about, so merely
    /// opening a file has to trigger didOpen - the query path is too late.
    void syncOpenDocuments();

    /// Sends didClose for any document a server still holds that is no longer open
    /// in an editor. Without it clangd keeps every file it ever saw - each with its
    /// own multi-megabyte preamble - and keeps publishing diagnostics for them.
    void reconcileOpenDocuments();

    /// Pushes every document marked dirty by an edit to its server. Called by the
    /// debounce timer, never directly from a keystroke.
    void flushDirtyDocuments();

    /// Paints the cached diagnostics for `fileName` onto its editor, if open.
    void applyDiagnostics(const QString &fileName);
  signals:
    /// Emitted when a server finishes its handshake. Queued: raised on a reader
    /// thread, consumed on the GUI thread.
    void serverReady();

    /// Emitted for every LSP message. Queued when it originates on a reader
    /// thread, so connected widgets are always touched on the GUI thread.
    void traceMessage(const QString &message);

    /// Background work reported by a server (clangd indexing). Queued: raised on
    /// a reader thread.
    void progressChanged(const QString &root, const QString &text, int percentage, bool active);

    /// Raised on a reader thread when a server publishes diagnostics for a file.
    void diagnosticsReady(const QString &fileName);

  public slots:
    void cleanup();

  private:
    /// Returns a ready server owning `fileName`, or nullptr when none applies.
    LspClientImpl *serverForFile(const QString &fileName) const;

    /// Starts the server for this file's language, if the file belongs to a known
    /// project and that server is not already up. Servers are started on demand:
    /// launching every installed server for every project means clangd running on
    /// a Rust project and rust-analyzer being handed a C++ root, which it rejects.
    void ensureServerForFile(const QString &fileName);

    /// Built-in definitions merged with the user's JSON overrides.
    QList<LspServerDefinition> serverDefinitions() const;

    /// The LSP languageId for this file, or empty when no server claims it.
    QString languageForFile(const QString &fileName) const;

    void startOneServer(const LspServerDefinition &definition, const QString &executable,
                        const std::vector<std::string> &arguments, const QString &root);

    /// Resolves a server binary against the configured extra paths first, then
    /// PATH. Returns an empty string when it cannot be found.
    QString resolveServerBinary(const QString &binary) const;

    /// Records that one of the two lsp-servers.json files has been loaded. Once
    /// both have reported in and neither defined a server, offers to download the
    /// copy the project ships and opens it for review. Until both have reported
    /// in, "no definitions" is only a file still to come.
    void onServersDefinitionsLoaded(bool isSystem);

    /// Downloads the shipped lsp-servers.json into the user config directory. The
    /// system-wide copy is left alone - it belongs to the install, and the user's
    /// override is the one they own.
    void downloadServersDefinitions();

    // project source directory -> server id -> client
    QHash<QString, QHash<QString, std::shared_ptr<LspClientImpl>>> servers;

    // project source directory -> build directory, recorded on ProjectLoaded
    QHash<QString, QString> projectRoots;
    mutable QList<LspServerDefinition> cachedDefinitions;

    // Absolute file path -> text last pushed to its server, and whether the
    // server has actually seen it. Document sync is full-text, so identical
    // requests (e.g. repeat signature-help asks on an unchanged buffer) must not
    // re-send a didChange that forces a re-parse - but the record is also what
    // makes positional requests trustworthy. See SyncedContent.
    SyncedContent syncedContent;

    mutable QList<LspServerDefinition> systemDefinitions;
    mutable QList<LspServerDefinition> userDefinitions;
    mutable QMutex serversMutex;

    // Which of the two definition files have reported in at least once.
    bool userDefinitionsLoaded = false;
    bool systemDefinitionsLoaded = false;

    // Written from reader threads, read on the GUI thread.
    //
    // Keyed by server name first, then file: a server republishing replaces only
    // its own findings, and two servers on one file no longer overwrite each
    // other. The outer key is the `owner` the marks are attributed to, so a
    // server that restarts keeps its identity and its old marks can be cleared
    // without remembering which lines they were on.
    mutable QMutex diagnosticsMutex;
    QHash<QString, QHash<QString, QList<lspDiagnostic::Diagnostic>>> diagnostics;

    // Files whose buffer has moved on since these diagnostics were published.
    // The entries stay cached - the gutter still shows them until the server
    // republishes - but they must not be echoed into a codeAction request,
    // because the server would be matching fixes against ranges that describe
    // text it has already been told has changed.
    QSet<QString> staleDiagnostics;

    // Editors we have already hooked destroyed()/contentChanged() on.
    QSet<QObject *> watchedEditors;

    // Typing produces a keystroke-rate stream of changes, and didChange sends the
    // whole document each time. Collect the dirty files and push them once the
    // user pauses. Requests that depend on the buffer (completion, hover,
    // definition, refactor) still sync immediately - a debounced sync there would
    // have the server answering against stale text.
    static constexpr int DocumentSyncDebounceMs = 3000;
    QTimer documentSyncTimer;
    QSet<QString> dirtyDocuments;

    /// Applies a set of server-supplied edits. Returns the number of files changed.
    ///
    /// When expectedOldName is non-empty the edits are a rename and every range
    /// must still cover that identifier, so a reply for a stale revision is
    /// refused rather than half-applied. It is only meaningful for the file the
    /// rename started in; leave it empty for the other files and for ordinary
    /// edits, which have no symbol to check against.
    /// One handler per command. The dispatcher resolves the server, syncs the
    /// buffer and makes the promise; these only talk to it.
    void handleProjectLoaded(const CommandArgs &args);
    void handleProjectConfigChanged(const CommandArgs &args);
    void handleProjectRemoved(const CommandArgs &args);
    void handleShowReferences(const CommandArgs &args);
    void handleApplyCodeAction(const CommandArgs &args);
    void handleDefinition(const LspRequest &ctx, const CommandArgs &args,
                          std::shared_ptr<PendingRequest> pending);
    void handleCompletion(const LspRequest &ctx, std::shared_ptr<PendingRequest> pending);
    void handleCodeActionRequest(const LspRequest &ctx, const CommandArgs &args,
                                 std::shared_ptr<PendingRequest> pending);
    void handleSignatureHelp(const LspRequest &ctx, std::shared_ptr<PendingRequest> pending);
    void handleFindReferences(const LspRequest &ctx, const CommandArgs &args,
                              std::shared_ptr<PendingRequest> pending);
    void handleRename(const LspRequest &ctx, const CommandArgs &args,
                      std::shared_ptr<PendingRequest> pending);
    void handleHover(const LspRequest &ctx, std::shared_ptr<PendingRequest> pending);
    /// Diagnostics on this file intersecting the requested range, for
    /// context.diagnostics. Empty when they describe a revision the buffer has
    /// since left behind.
    auto overlappingDiagnostics(const QString &fileName, uint startLine, uint endLine) const
        -> QList<lspDiagnostic::Diagnostic>;

    int applyTextEdits(const QList<struct LspTextEdit> &edits, const QString &expectedOldName = {},
                       const QString &renameOriginFile = {});

    /// Rewrites a file that has no editor open. Returns true when it was changed.
    /// The edits must be sorted bottom-up, as applyTextEdits() sorts them.
    bool applyEditsToClosedFile(const QString &fileName, const QList<struct LspTextEdit> &edits,
                                const QString &expectedOldName);

    /// Current buffer text for `fileName`, or a null string when the file is not
    /// open. Compares against the text a request was issued for to detect that
    /// the document moved on while the server was working.
    QString editorTextFor(const QString &fileName);

    LspDebugWidget *debugWidget = nullptr;
    QDockWidget *debugDock = nullptr;

    LspReferencesWidget *referencesWidget = nullptr;
    QDockWidget *referencesDock = nullptr;
};
