#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

#include <lsp/json/json.h>
#include <lsp/uri.h>

#include "LspClientImpl.hpp"

namespace {

/// LSP file URIs must use forward slashes. Uri::fileUriFromPath keeps the
/// native separators, which on Windows percent-encodes backslashes to %5C and
/// yields a URI the server can't resolve. Build the URI from a forward-slash
/// path instead; identical to the framework function on non-Windows.
auto fileUriFromPath(const std::string &path) -> lsp::Uri {
    auto nativePath = std::filesystem::absolute(path).u8string();
#ifdef _WIN32
    std::replace(nativePath.begin(), nativePath.end(), u8'\\', u8'/');
    if (!nativePath.starts_with(u8'/')) {
        nativePath.insert(nativePath.begin(), u8'/');
    }
#endif
    auto uri = lsp::Uri();
    uri.setScheme(lsp::Uri::FileScheme);
    uri.setAuthority({});
    uri.setPath(
        std::string_view(reinterpret_cast<const char *>(nativePath.data()), nativePath.size()));
    return uri;
}

auto filePathFromUri(const lsp::Uri &uri) -> std::string {
    if (uri.isFileUri()) {
        return uri.fsPath();
    }
    return std::string(uri.path());
}

auto markedStringToText(const lsp::MarkedString &marked) -> std::string {
    if (std::holds_alternative<lsp::String>(marked)) {
        return std::get<lsp::String>(marked);
    }
    return std::get<lsp::MarkedStringWithLanguage>(marked).value;
}

auto hoverToPlainText(const lsp::Hover &hover) -> std::string {
    // Hover::contents is OneOf<...>, i.e. a plain std::variant.
    if (std::holds_alternative<lsp::MarkupContent>(hover.contents)) {
        return std::get<lsp::MarkupContent>(hover.contents).value;
    }
    if (std::holds_alternative<lsp::MarkedString>(hover.contents)) {
        return markedStringToText(std::get<lsp::MarkedString>(hover.contents));
    }
    auto text = std::string();
    for (auto const &marked : std::get<lsp::Array<lsp::MarkedString>>(hover.contents)) {
        if (!text.empty()) {
            text += "\n";
        }
        text += markedStringToText(marked);
    }
    return text;
}

/// One-line rendering of a capability value: booleans as-is, option objects
/// summarised by their interesting keys, everything else as compact JSON.
auto describeCapability(const lsp::json::Value &value) -> std::string {
    if (value.isBoolean()) {
        return value.boolean() ? "true" : "false";
    }
    if (value.isNull()) {
        return "null";
    }
    if (value.isObject()) {
        auto const &object = value.object();
        if (object.isEmpty()) {
            return "yes";
        }
        auto keys = std::string();
        for (const auto &[k, v] : object) {
            (void)v;
            keys += keys.empty() ? "" : ", ";
            keys += k;
        }
        return "yes {" + keys + "}";
    }
    return lsp::json::stringify(value);
}

} // namespace

/// What we tell the server we can do. Split out so the serialised form can be
/// asserted in a test: a capability that fails to reach the wire leaves every
/// server answering as if we had never asked.
auto clientCapabilities() -> lsp::ClientCapabilities {
    // Only the kinds a caller actually asks for; advertising a kind we never
    // request is a promise we would not keep. The empty string is the wildcard
    // every kind matches under.
    auto supportedKinds = lsp::Array<lsp::CodeActionKindEnum>();
    for (auto const &kind : {"", "quickfix", "refactor", "source"}) {
        auto value = lsp::CodeActionKindEnum();
        value = std::string(kind);
        supportedKinds.push_back(value);
    }

    return lsp::ClientCapabilities{
        .textDocument =
            lsp::TextDocumentClientCapabilities{
                .synchronization = lsp::TextDocumentSyncClientCapabilities{},
                .completion = lsp::CompletionClientCapabilities{},
                .hover =
                    lsp::HoverClientCapabilities{
                        .contentFormat = {{lsp::MarkupKind::PlainText}},
                    },
                // Without this a server may only answer with Command literals,
                // which carry no edit and would leave every fix unrunnable.
                .codeAction =
                    lsp::CodeActionClientCapabilities{
                        .codeActionLiteralSupport =
                            lsp::ClientCodeActionLiteralOptions{
                                .codeActionKind =
                                    lsp::ClientCodeActionKindOptions{.valueSet = supportedKinds},
                            },
                        // Both are honoured now: the menu greys out
                        // disabled actions with the server's reason, and
                        // sorts the preferred one to the top.
                        .isPreferredSupport = true,
                        .disabledSupport = true,
                        // Licenses echoing a diagnostic's `data` back in
                        // context.diagnostics, which is how clangd
                        // recognises the diagnostic it handed us.
                        .dataSupport = true,
                    },
            },
        // Without this clangd never reports indexing progress at all.
        .window =
            lsp::WindowClientCapabilities{
                .workDoneProgress = true,
            },
    };
}

LspClientImpl::LspClientImpl(const std::string &executable,
                             const std::vector<std::string> &arguments,
                             const std::string &documentRoot)
    : m_documentRoot(documentRoot) {
    startServer(executable, arguments);
    initializeLspServer();
}

LspClientImpl::~LspClientImpl() {
    shutdownLspServer();
    stopServer();
}

void LspClientImpl::setDiagnosticsCallback(DiagnosticsCallback callback) {
    m_diagnosticsCallback = std::move(callback);
}

void LspClientImpl::setTraceCallback(TraceCallback callback) {
    m_traceCallback = std::move(callback);
}

void LspClientImpl::setProgressCallback(ProgressCallback callback) {
    m_progressCallback = std::move(callback);
}

void LspClientImpl::trace(const std::string &message) const {
    if (m_traceCallback) {
        m_traceCallback(message);
    }
}

std::vector<std::pair<std::string, std::string>> LspClientImpl::capabilities() const {
    auto lock = std::lock_guard(m_nameMutex);
    return m_capabilities;
}

bool LspClientImpl::hasCapability(const std::string &name) const {
    auto lock = std::lock_guard(m_nameMutex);
    for (auto const &[key, value] : m_capabilities) {
        if (key == name) {
            return value != "false" && value != "null";
        }
    }
    return false;
}

std::string LspClientImpl::serverName() const {
    auto lock = std::lock_guard(m_nameMutex);
    return m_serverName;
}

std::vector<std::pair<std::string, int>> LspClientImpl::documents() const {
    auto lock = std::lock_guard(m_documentsMutex);
    auto out = std::vector<std::pair<std::string, int>>();
    out.reserve(m_documentVersions.size());
    for (auto const &[file, version] : m_documentVersions) {
        out.emplace_back(file, version);
    }
    return out;
}

void LspClientImpl::startServer(const std::string &executable,
                                const std::vector<std::string> &arguments) {
    // lsp::Process handles fork/exec and CreateProcess, and hands back a single
    // bidirectional stream - which is what lsp::Connection expects.
    m_process = std::make_unique<lsp::Process>(lsp::Process::start(executable, arguments));
    m_connection = std::make_unique<lsp::Connection>(m_process->stdIO());
    m_messageHandler = std::make_unique<lsp::MessageHandler>(std::move(*m_connection));

    m_messageHandler->on<lsp::notifications::TextDocumentPublishDiagnostics>(
        [this](lsp::notifications::TextDocumentPublishDiagnostics::Params &&params) {
            trace("<-- publishDiagnostics " + filePathFromUri(params.uri) + " (" +
                  std::to_string(params.diagnostics.size()) + ")");
            if (m_diagnosticsCallback) {
                m_diagnosticsCallback(filePathFromUri(params.uri), params.diagnostics);
            }
        });

    // clangd asks permission before reporting background work. Refusing to answer
    // (or not advertising window.workDoneProgress) means no indexing progress at all.
    m_messageHandler->on<lsp::requests::WindowWorkDoneProgressCreate>(
        [](lsp::requests::WindowWorkDoneProgressCreate::Params &&) {
            return lsp::requests::WindowWorkDoneProgressCreate::Result{};
        });

    m_messageHandler->on<lsp::notifications::Progress>(
        [this](lsp::notifications::Progress::Params &&params) {
            if (!m_progressCallback || !params.value.isObject()) {
                return;
            }
            auto const &object = params.value.object();
            auto field = [&object](const char *key) -> std::string {
                auto *it = object.find(key);
                return (it && it->isString()) ? it->string() : std::string{};
            };
            auto const kind = field("kind");
            auto percentage = -1;
            if (auto *it = object.find("percentage"); it && it->isNumber()) {
                percentage = static_cast<int>(it->number());
            }
            trace("<-- $/progress " + kind + " " + field("title") + " " + field("message") +
                  (percentage >= 0 ? " " + std::to_string(percentage) + "%" : ""));
            m_progressCallback(field("title"), field("message"), percentage, kind != "end");
        });

    // Responses and notifications only arrive while somebody is reading the
    // stream, so the handler needs a thread of its own.
    m_running = true;
    m_readerThread = std::thread([this]() {
        while (m_running.load()) {
            try {
                m_messageHandler->processNextMessage();
            } catch (const lsp::ConnectionError &) {
                break; // server went away - nothing left to read
            } catch (const std::exception &e) {
                // A single malformed message or a stuck callback must not tear
                // down the whole connection: log it and keep reading so later
                // responses (hover, completion, ...) still reach their callbacks.
                std::cerr << "LspClientImpl: error handling message, skipping: " << e.what()
                          << std::endl;
            }
        }
        m_running = false;
    });

    // Nothing else drains the server's stderr, so it has to happen here or a chatty
    // clangd fills that pipe, blocks on the write, and stops reading stdin - after
    // which the next didChange blocks in WriteFile on the UI thread and the IDE
    // deadlocks. Verified with a hung-process dump: UI thread in Process::Impl::write
    // and clangd simultaneously in its own WriteFile, neither able to proceed.
    // Runs until the process has exited, not until m_running clears: the reader
    // thread clears m_running as soon as the server's stdout closes, which can be
    // before the last stderr lines (usually the reason the server gave for quitting)
    // have been read.
    m_stderrThread = std::thread([this]() {
        constexpr std::size_t kStderrTailBytes = 4096;
        for (;;) {
            try {
                if (!m_process) {
                    break;
                }
                // Checked before reading: anything the server wrote before it exited
                // is then in the pipe for this read, so the final read cannot miss it.
                auto const exited = !m_process->isRunning();
                auto const out = m_process->readAvailableStdErr();
                if (!out.empty()) {
                    trace("[stderr] " + out);
                    std::lock_guard<std::mutex> lock(m_stderrMutex);
                    m_stderrTail += out;
                    if (m_stderrTail.size() > kStderrTailBytes) {
                        m_stderrTail.erase(0, m_stderrTail.size() - kStderrTailBytes);
                    }
                }
                if (exited) {
                    break;
                }
            } catch (const std::exception &) {
                break; // pipe is gone, the server is on its way out
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
}

std::string LspClientImpl::recentStderr() const {
    std::lock_guard<std::mutex> lock(m_stderrMutex);
    return m_stderrTail;
}

void LspClientImpl::stopServer() {
    // shutdownLspServer() has asked the server to exit; give it a moment to do so
    // on its own, otherwise it dies on a signal and logs a transport error.
    if (m_ready.load()) {
        for (auto i = 0; i < 50 && m_process && m_process->isRunning(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    if (m_process && m_process->isRunning()) {
        m_process->terminate();
    }
    m_running = false;
    if (m_readerThread.joinable()) {
        m_readerThread.join();
    }
    // Must join before m_process.reset() below - the drain thread dereferences it.
    if (m_stderrThread.joinable()) {
        m_stderrThread.join();
    }
    m_messageHandler.reset();
    m_connection.reset();
    m_process.reset();
    m_ready = false;
}

void LspClientImpl::initializeLspServer() {
    auto initializeParams = lsp::requests::Initialize::Params{};
    initializeParams.rootUri = fileUriFromPath(m_documentRoot);
    initializeParams.capabilities = clientCapabilities();

    m_messageHandler->sendRequest<lsp::requests::Initialize>(
        std::move(initializeParams),
        [this](lsp::requests::Initialize::Result &&result) {
            // The server only accepts real requests after it has been told the
            // client is ready.
            m_messageHandler->sendNotification<lsp::notifications::Initialized>(
                lsp::notifications::Initialized::Params{});
            m_ready = true;
            {
                auto lock = std::lock_guard(m_nameMutex);
                m_serverName = result.serverInfo.has_value() ? result.serverInfo->name : "unknown";

                // Serialising the whole struct beats reading 36 heterogeneous
                // Opt<OneOf<...>> fields by hand, and keeps working when the
                // protocol gains capabilities this code has never heard of.
                // The framework's Writer buffers internally, so the text is only
                // available via text() after the object writer closes.
                std::string serialized;
                {
                    lsp::json::Writer writer;
                    {
                        auto objectWriter = writer.beginObject();
                        lsp::writeJson(result.capabilities, objectWriter);
                    }
                    serialized = writer.text();
                }
                auto asJson = lsp::json::parse(serialized);
                if (asJson.isObject()) {
                    for (auto const &[key, value] : asJson.object()) {
                        m_capabilities.emplace_back(key, describeCapability(value));
                    }
                    std::sort(m_capabilities.begin(), m_capabilities.end());
                }
            }
            trace("<-- initialize result; --> initialized");
            if (result.serverInfo.has_value()) {
                std::cerr << "LspClientImpl: connected to " << result.serverInfo->name << std::endl;
            }
        },
        [this](const lsp::ResponseError &error) {
            trace(std::string("<-- initialize FAILED: ") + error.what());
            std::cerr << "LspClientImpl: initialize failed: " << error.what() << std::endl;
        });
}

void LspClientImpl::shutdownLspServer() {
    if (!m_messageHandler || !m_ready.load()) {
        return;
    }
    m_messageHandler->sendRequest<lsp::requests::Shutdown>(
        [this](lsp::requests::Shutdown::Result &&) {
            m_messageHandler->sendNotification<lsp::notifications::Exit>();
            m_running = false;
        },
        [this](const lsp::ResponseError &) { m_running = false; });
}

bool LspClientImpl::syncDocument(const std::string &fileName, const std::string &text,
                                 const std::string &languageId) {
    if (!m_ready.load()) {
        return false;
    }

    auto isNew = false;
    auto version = 0;
    {
        auto lock = std::lock_guard(m_documentsMutex);
        auto it = m_documentVersions.find(fileName);
        isNew = it == m_documentVersions.end();
        version = isNew ? 1 : ++it->second;
        if (isNew) {
            m_documentVersions[fileName] = version;
        }
    }

    if (isNew) {
        auto params = lsp::notifications::TextDocumentDidOpen::Params{};
        params.textDocument.uri = fileUriFromPath(fileName);
        params.textDocument.languageId = std::string(languageId);
        params.textDocument.version = version;
        params.textDocument.text = text;
        m_messageHandler->sendNotification<lsp::notifications::TextDocumentDidOpen>(
            std::move(params));
        trace("--> didOpen " + fileName + " v" + std::to_string(version));
        return true;
    }

    // Full-document sync. Incremental sync would need range tracking the editor
    // does not expose yet.
    auto params = lsp::notifications::TextDocumentDidChange::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.textDocument.version = version;
    params.contentChanges = {lsp::TextDocumentContentChangeWholeDocument{.text = text}};
    m_messageHandler->sendNotification<lsp::notifications::TextDocumentDidChange>(
        std::move(params));
    trace("--> didChange " + fileName + " v" + std::to_string(version));
    return true;
}

void LspClientImpl::closeDocument(const std::string &fileName) {
    {
        auto lock = std::lock_guard(m_documentsMutex);
        if (m_documentVersions.erase(fileName) == 0) {
            return;
        }
    }
    if (!m_ready.load()) {
        return;
    }
    auto params = lsp::notifications::TextDocumentDidClose::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    m_messageHandler->sendNotification<lsp::notifications::TextDocumentDidClose>(std::move(params));
    trace("--> didClose " + fileName);
}

void LspClientImpl::requestCompletion(const std::string &fileName, uint line, uint column,
                                      CompletionCallback callback) {
    if (!m_ready.load()) {
        callback({});
        return;
    }

    auto params = lsp::requests::TextDocumentCompletion::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.position = {.line = line, .character = column};

    trace("--> completion " + fileName + ":" + std::to_string(line) + ":" + std::to_string(column));
    m_messageHandler->sendRequest<lsp::requests::TextDocumentCompletion>(
        std::move(params),
        [this, callback](lsp::requests::TextDocumentCompletion::Result &&result) {
            auto items = std::vector<lsp::CompletionItem>();
            if (result.holdsAlternative<lsp::CompletionList>()) {
                items = std::move(result.get<lsp::CompletionList>().items);
            } else if (!result.isNull()) {
                items = std::move(result.get<lsp::Array<lsp::CompletionItem>>());
            }
            trace("<-- completion result (" + std::to_string(items.size()) + " items)");
            callback(std::move(items));
        },
        [callback](const lsp::ResponseError &error) {
            std::cerr << "LspClientImpl: completion failed: " << error.what() << std::endl;
            callback({});
        });
}

void LspClientImpl::requestDefinition(const std::string &fileName, uint line, uint column,
                                      DefinitionCallback callback) {
    if (!m_ready.load()) {
        callback({});
        return;
    }

    auto params = lsp::requests::TextDocumentDefinition::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.position = {.line = line, .character = column};

    trace("--> definition " + fileName + ":" + std::to_string(line) + ":" + std::to_string(column));
    m_messageHandler->sendRequest<lsp::requests::TextDocumentDefinition>(
        std::move(params),
        [this, callback](lsp::requests::TextDocumentDefinition::Result &&result) {
            auto out = std::vector<Location>();
            auto addLocation = [&out](const lsp::Location &location) {
                out.push_back(Location{filePathFromUri(location.uri),
                                       static_cast<int>(location.range.start.line),
                                       static_cast<int>(location.range.start.character)});
            };

            if (!result.isNull()) {
                if (result.holdsAlternative<lsp::Definition>()) {
                    auto const &definition = result.get<lsp::Definition>();
                    if (std::holds_alternative<lsp::Location>(definition)) {
                        addLocation(std::get<lsp::Location>(definition));
                    } else {
                        for (auto const &location :
                             std::get<lsp::Array<lsp::Location>>(definition)) {
                            addLocation(location);
                        }
                    }
                } else {
                    // LocationLink form: the target range is what we want to jump to.
                    for (auto const &link : result.get<lsp::Array<lsp::DefinitionLink>>()) {
                        out.push_back(
                            Location{filePathFromUri(link.targetUri),
                                     static_cast<int>(link.targetSelectionRange.start.line),
                                     static_cast<int>(link.targetSelectionRange.start.character)});
                    }
                }
            }
            trace("<-- definition result (" + std::to_string(out.size()) + " locations)");
            callback(std::move(out));
        },
        [callback](const lsp::ResponseError &error) {
            std::cerr << "LspClientImpl: definition failed: " << error.what() << std::endl;
            callback({});
        });
}

void LspClientImpl::requestReferences(const std::string &fileName, uint line, uint column,
                                      bool includeDeclaration, DefinitionCallback callback) {
    if (!m_ready.load()) {
        callback({});
        return;
    }

    auto params = lsp::requests::TextDocumentReferences::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.position = {.line = line, .character = column};
    params.context.includeDeclaration = includeDeclaration;

    trace("--> references " + fileName + ":" + std::to_string(line) + ":" + std::to_string(column));
    m_messageHandler->sendRequest<lsp::requests::TextDocumentReferences>(
        std::move(params),
        [this, callback](lsp::requests::TextDocumentReferences::Result &&result) {
            auto out = std::vector<Location>();
            if (!result.isNull()) {
                for (auto const &location : result.value()) {
                    out.push_back(Location{filePathFromUri(location.uri),
                                           static_cast<int>(location.range.start.line),
                                           static_cast<int>(location.range.start.character)});
                }
            }
            trace("<-- references result (" + std::to_string(out.size()) + " locations)");
            callback(std::move(out));
        },
        [callback](const lsp::ResponseError &error) {
            std::cerr << "LspClientImpl: references failed: " << error.what() << std::endl;
            callback({});
        });
}

/// WorkspaceEdit has two forms; `changes` is the simple one and the only one
/// handled here. `documentChanges` additionally creates/renames/deletes files,
/// which needs filesystem work the caller does not do yet.
std::vector<LspClientImpl::TextEdit> LspClientImpl::flatten(const lsp::WorkspaceEdit &edit) {
    auto out = std::vector<TextEdit>();

    auto append = [&out](const std::string &path, const lsp::TextEdit &textEdit) {
        out.push_back(TextEdit{path, static_cast<int>(textEdit.range.start.line),
                               static_cast<int>(textEdit.range.start.character),
                               static_cast<int>(textEdit.range.end.line),
                               static_cast<int>(textEdit.range.end.character), textEdit.newText});
    };

    if (edit.changes.has_value()) {
        for (auto const &[uri, edits] : *edit.changes) {
            auto path = filePathFromUri(uri);
            for (auto const &textEdit : edits) {
                append(path, textEdit);
            }
        }
    }

    if (edit.documentChanges.has_value()) {
        for (auto const &change : *edit.documentChanges) {
            if (!std::holds_alternative<lsp::TextDocumentEdit>(change)) {
                continue; // create/rename/delete file - not supported yet
            }
            auto const &documentEdit = std::get<lsp::TextDocumentEdit>(change);
            auto path = filePathFromUri(documentEdit.textDocument.uri);
            for (auto const &one : documentEdit.edits) {
                if (std::holds_alternative<lsp::TextEdit>(one)) {
                    append(path, std::get<lsp::TextEdit>(one));
                } else {
                    auto const &annotated = std::get<lsp::AnnotatedTextEdit>(one);
                    out.push_back(TextEdit{path, static_cast<int>(annotated.range.start.line),
                                           static_cast<int>(annotated.range.start.character),
                                           static_cast<int>(annotated.range.end.line),
                                           static_cast<int>(annotated.range.end.character),
                                           annotated.newText});
                }
            }
        }
    }
    return out;
}

void LspClientImpl::requestCodeActions(const std::string &fileName, uint startLine,
                                       uint startCharacter, uint endLine, uint endCharacter,
                                       const std::vector<lsp::Diagnostic> &diagnostics,
                                       const std::vector<std::string> &kinds,
                                       CodeActionCallback callback) {
    if (!m_ready.load()) {
        callback({});
        return;
    }

    auto params = lsp::requests::TextDocumentCodeAction::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.range = {.start = {.line = startLine, .character = startCharacter},
                    .end = {.line = endLine, .character = endCharacter}};
    // Echoed back verbatim, `data` included: this is how the server recognises
    // which of its own diagnostics it already handed us.
    params.context.diagnostics.assign(diagnostics.begin(), diagnostics.end());
    params.context.triggerKind =
        lsp::CodeActionTriggerKindEnum{lsp::CodeActionTriggerKind::Invoked};
    if (!kinds.empty()) {
        auto only = lsp::Array<lsp::CodeActionKindEnum>();
        for (auto const &kind : kinds) {
            auto value = lsp::CodeActionKindEnum();
            value = std::string(kind);
            only.push_back(value);
        }
        params.context.only = only;
    }

    trace("--> codeAction " + fileName + ":" + std::to_string(startLine));
    m_messageHandler->sendRequest<lsp::requests::TextDocumentCodeAction>(
        std::move(params),
        [this, callback](lsp::requests::TextDocumentCodeAction::Result &&result) {
            auto actions = std::vector<CodeAction>();
            if (!result.isNull()) {
                for (auto const &entry : *result) {
                    if (std::holds_alternative<lsp::CodeAction>(entry)) {
                        auto const &action = std::get<lsp::CodeAction>(entry);
                        auto item = CodeAction{};
                        item.title = action.title;
                        if (action.kind.has_value()) {
                            item.kind = std::string(action.kind->value());
                        }
                        if (action.edit.has_value()) {
                            item.edits = flatten(*action.edit);
                        }
                        if (action.command.has_value()) {
                            item.needsCommand = true;
                            item.commandName = action.command->command;
                            if (action.command->arguments.has_value()) {
                                item.rawArguments =
                                    lsp::json::stringify(*action.command->arguments);
                            }
                        }
                        if (action.data.has_value()) {
                            item.rawData = lsp::json::stringify(*action.data);
                        }
                        if (action.isPreferred.has_value()) {
                            item.isPreferred = *action.isPreferred;
                        }
                        if (action.disabled.has_value()) {
                            item.disabled = true;
                            item.disabledReason = action.disabled->reason;
                        }
                        // Neither shape needs a round trip when the edit is already
                        // there, and the spec runs the command *after* the edit, so
                        // an action carrying both is runnable.
                        if (item.edits.empty() && !item.needsCommand) {
                            // With `data` and no edit, this is an action the server
                            // expects us to resolve rather than run. Guessing
                            // "needsCommand" here is what used to hide these.
                            item.needsResolve = !item.rawData.empty();
                        }
                        actions.push_back(std::move(item));
                    } else {
                        auto const &command = std::get<lsp::Command>(entry);
                        auto item = CodeAction{};
                        item.title = command.title;
                        item.kind = "command";
                        item.needsCommand = true;
                        item.commandName = command.command;
                        if (command.arguments.has_value()) {
                            item.rawArguments = lsp::json::stringify(*command.arguments);
                        }
                        actions.push_back(std::move(item));
                    }
                }
            }
            trace("<-- codeAction result (" + std::to_string(actions.size()) + " actions)");
            callback(std::move(actions));
        },
        [callback](const lsp::ResponseError &error) {
            std::cerr << "LspClientImpl: codeAction failed: " << error.what() << std::endl;
            callback({});
        });
}

void LspClientImpl::requestRename(const std::string &fileName, uint line, uint column,
                                  const std::string &newName, RenameCallback callback) {
    if (!m_ready.load()) {
        callback({}, {});
        return;
    }

    auto params = lsp::requests::TextDocumentRename::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.position = {.line = line, .character = column};
    params.newName = newName;

    trace("--> rename " + fileName + ":" + std::to_string(line) + " -> " + newName);
    m_messageHandler->sendRequest<lsp::requests::TextDocumentRename>(
        std::move(params),
        [this, callback](lsp::requests::TextDocumentRename::Result &&result) {
            auto edits = result.isNull() ? std::vector<TextEdit>() : flatten(*result);
            std::string detail;
            for (auto const &e : edits) {
                detail += "\n    " + e.file + ":" + std::to_string(e.startLine) + ":" +
                          std::to_string(e.startCharacter) + "-" + std::to_string(e.endLine) + ":" +
                          std::to_string(e.endCharacter) + " => [" + e.newText + "]";
            }
            trace("<-- rename result (" + std::to_string(edits.size()) + " edits)" + detail);
            callback(std::move(edits), {});
        },
        [callback](const lsp::ResponseError &error) {
            std::cerr << "LspClientImpl: rename failed: " << error.what() << std::endl;
            callback({}, error.what());
        });
}

void LspClientImpl::requestHover(const std::string &fileName, uint line, uint column,
                                 HoverCallback callback) {
    if (!m_ready.load()) {
        callback({});
        return;
    }

    auto params = lsp::requests::TextDocumentHover::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.position = {.line = line, .character = column};

    trace("--> hover " + fileName + ":" + std::to_string(line) + ":" + std::to_string(column));
    m_messageHandler->sendRequest<lsp::requests::TextDocumentHover>(
        std::move(params),
        [this, callback](lsp::requests::TextDocumentHover::Result &&result) {
            auto text = result.isNull() ? std::string{} : hoverToPlainText(*result);
            trace("<-- hover result (" + std::to_string(text.size()) + " chars)");
            callback(text);
        },
        [callback](const lsp::ResponseError &error) {
            std::cerr << "LspClientImpl: hover failed: " << error.what() << std::endl;
            callback({});
        });
}

void LspClientImpl::requestSignatureHelp(const std::string &fileName, uint line, uint column,
                                         SignatureHelpCallback callback) {
    if (!m_ready.load()) {
        callback({});
        return;
    }

    auto params = lsp::requests::TextDocumentSignatureHelp::Params{};
    params.textDocument.uri = fileUriFromPath(fileName);
    params.position = {.line = line, .character = column};

    trace("--> signatureHelp " + fileName + ":" + std::to_string(line) + ":" +
          std::to_string(column));
    m_messageHandler->sendRequest<lsp::requests::TextDocumentSignatureHelp>(
        std::move(params),
        [this, callback](lsp::requests::TextDocumentSignatureHelp::Result &&result) {
            auto help = lsp::SignatureHelp{};
            if (!result.isNull()) {
                help = *result;
            }
            trace("<-- signatureHelp result (" + std::to_string(help.signatures.size()) +
                  " signatures)");
            callback(std::move(help));
        },
        [callback](const lsp::ResponseError &error) {
            std::cerr << "LspClientImpl: signatureHelp failed: " << error.what() << std::endl;
            callback({});
        });
}
