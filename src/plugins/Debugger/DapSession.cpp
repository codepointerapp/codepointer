/**
 * \file DapSession.cpp
 * \brief Debugs one program, using a debug adapter
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTimer>

#include "DapSession.hpp"

using namespace std::chrono_literals;

DapSession::DapSession(const DebugAdapter &adapter, const DebugTarget &target,
                       const BreakpointStore &breakpoints, QObject *parent)
    : QObject(parent), adapter(adapter), target(target), breakpoints(breakpoints),
      client([this](std::string_view bytes) {
          process.write(bytes.data(), static_cast<qint64>(bytes.size()));
      }) {
    connectClient();

    connect(&process, &QProcess::started, this, &DapSession::initialize);
    connect(&process, &QProcess::finished, this, &DapSession::adapterExited);
    connect(&process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        // The only error which is not followed by finished()
        if (error == QProcess::FailedToStart) {
            startupErrors = process.errorString();
            adapterExited();
        }
    });
    connect(&process, &QProcess::readyReadStandardOutput, this, [this]() {
        auto bytes = process.readAllStandardOutput();
        client.receive({bytes.constData(), static_cast<size_t>(bytes.size())});
    });
    connect(&process, &QProcess::readyReadStandardError, this, [this]() {
        auto text = QString::fromLocal8Bit(process.readAllStandardError());
        if (initialized) {
            emit output(text);
        } else {
            startupErrors += text;
        }
    });
}

DapSession::~DapSession() {
    process.disconnect(this);
    disconnect();
    if (process.state() == QProcess::NotRunning) {
        return;
    }
    // Let the adapter stop the program, otherwise it may stay
    disconnectAdapter();
    process.closeWriteChannel();
    if (!process.waitForFinished(2000)) {
        process.kill();
        process.waitForFinished(1000);
    }
}

void DapSession::connectClient() {
    client.on<dap::InitializedEvent>([this](const auto &) {
        for (auto const &fileName : breakpoints.files()) {
            sendBreakpoints(fileName);
        }
        configured = true;
        if (capabilities.supportsConfigurationDoneRequest.value_or(false)) {
            client.send(dap::ConfigurationDoneRequest{});
        }
        if (currentState == State::Starting) {
            setState(State::Running);
        }
        // They become active when the program is loaded, so it is too early to check now
        QTimer::singleShot(3s, this, &DapSession::reportInactiveBreakpoints);
    });
    client.on<dap::StoppedEvent>([this](const dap::StoppedEvent &event) {
        if (disconnecting) {
            return;
        }
        if (event.reason == "exception") {
            auto text = event.text.value_or(event.description.value_or(event.reason));
            emit output(tr("Stopped: %1").arg(QString::fromStdString(text)) + "\n");
        }
        setState(State::Stopped);
        if (event.threadId) {
            selectThread(*event.threadId);
        }
        client.send(dap::ThreadsRequest{}, [this, threadId = event.threadId](const auto &result) {
            if (!result || currentState != State::Stopped) {
                return;
            }
            knownThreads = result->threads;
            if (!threadId && !knownThreads.empty()) {
                selectThread(knownThreads.front().id);
            }
            emit threadsChanged();
        });
    });
    client.on<dap::ContinuedEvent>([this](const auto &) {
        if (currentState == State::Stopped) {
            setState(State::Running);
        }
    });
    client.on<dap::BreakpointEvent>(
        [this](const dap::BreakpointEvent &event) { updateBreakpoint(event.breakpoint); });
    client.on<dap::OutputEvent>([this](const dap::OutputEvent &event) {
        if (event.category != "telemetry") {
            emit output(QString::fromStdString(event.output));
        }
    });
    client.on<dap::ExitedEvent>([this](const dap::ExitedEvent &event) {
        // When the user stops the program, this is not its real exit code
        if (!disconnecting) {
            emit output(tr("The program exited with code %1").arg(event.exitCode) + "\n");
        }
    });
    client.on<dap::TerminatedEvent>([this](const auto &) { disconnectAdapter(); });
    client.onText([this](const std::string &text) {
        if (!initialized) {
            startupText += QString::fromStdString(text);
        } else if (!disconnecting) {
            emit output(QString::fromStdString(text));
        }
    });
    client.onProtocolError([](const std::string &message) {
        qWarning() << "DapSession:" << QString::fromStdString(message);
    });
}

void DapSession::start() {
    // The adapters we ship are next to the IDE
    auto binary =
        QStandardPaths::findExecutable(adapter.binary, {QCoreApplication::applicationDirPath()});
    if (binary.isEmpty()) {
        binary = adapter.binary;
    }

    process.setWorkingDirectory(target.runDirectory);
    if (target.kit.isEmpty()) {
        process.start(binary, adapter.arguments);
        return;
    }

    // The kit runs the adapter, so the program gets the same environment as in "Run"
    auto task = QDir::toNativeSeparators(binary);
    if (task.contains(' ')) {
        task = '"' + task + '"';
    }
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("run_directory", target.runDirectory);
    env.insert("build_directory", target.buildDirectory);
    env.insert("source_directory", target.sourceDirectory);
    env.insert("task", (QStringList(task) + adapter.arguments).join(' '));
    process.setProcessEnvironment(env);
    process.start(target.kit, {});
}

void DapSession::initialize() {
    auto request = dap::InitializeRequest();
    request.clientID = "codepointer";
    request.clientName = "CodePointer";
    request.adapterID = adapter.name.toStdString();
    client.send(request, [this](const auto &result) {
        if (!result) {
            if (result.error().kind != dap::Error::Kind::Closed) {
                startupErrors = QString::fromStdString(result.error().message);
                disconnectAdapter();
            }
            return;
        }
        initialized = true;
        capabilities = *result;

        // gdb answers to this only after "configurationDone"
        client.send(dap::LaunchRequest{adapter.launchArguments(target)},
                    [this](const auto &launch) {
                        if (!launch && launch.error().kind == dap::Error::Kind::Rejected) {
                            emit output(tr("The program did not start: %1")
                                            .arg(QString::fromStdString(launch.error().message)) +
                                        "\n");
                            disconnectAdapter();
                        }
                    });
    });
}

void DapSession::stop() {
    if (initialized) {
        disconnectAdapter();
    } else {
        // Not a failure of the adapter
        initialized = true;
        disconnecting = true;
        process.closeWriteChannel();
        process.kill();
    }
}

void DapSession::resume() { run<dap::ContinueRequest>(); }

void DapSession::stepOver() { run<dap::NextRequest>(); }

void DapSession::stepInto() { run<dap::StepInRequest>(); }

void DapSession::stepOut() { run<dap::StepOutRequest>(); }

void DapSession::setBreakpoints(const QString &fileName, const QList<int> &lines) {
    if (breakpoints.lines(fileName) == lines) {
        return;
    }
    breakpoints.setLines(fileName, lines);
    if (configured && !disconnecting) {
        sendBreakpoints(fileName);
    }
}

void DapSession::evaluate(const QString &expression, std::function<void(const QString &)> handler) {
    if (currentState != State::Stopped || frameIndex < 0 ||
        !capabilities.supportsEvaluateForHovers.value_or(false)) {
        handler({});
        return;
    }
    auto request = dap::EvaluateRequest();
    request.expression = expression.toStdString();
    request.frameId = stackFrames[frameIndex].id;
    request.context = "hover";
    client.send(request, [handler = std::move(handler)](const auto &result) {
        // Structures without a description are "{...}"
        if (!result || result->result.empty() || result->result == "{...}") {
            handler({});
            return;
        }
        auto value = QString::fromStdString(result->result);
        if (result->type && !result->type->empty()) {
            value += " (" + QString::fromStdString(*result->type) + ")";
        }
        handler(value);
    });
}

void DapSession::sendBreakpoints(const QString &fileName) {
    auto const lines = breakpoints.lines(fileName);
    auto request = dap::SetBreakpointsRequest();
    request.source.name = QFileInfo(fileName).fileName().toStdString();
    request.source.path = QDir::toNativeSeparators(fileName).toStdString();
    for (auto line : lines) {
        request.breakpoints.push_back({.line = line + 1});
    }
    inactive.removeIf([&](auto it) { return it.value().fileName == fileName; });
    client.send(request, [this, fileName, lines](const auto &result) {
        if (!result) {
            if (result.error().kind == dap::Error::Kind::Rejected) {
                emit output(QString::fromStdString(result.error().message) + "\n");
            }
            return;
        }
        auto count = std::min(lines.size(), static_cast<qsizetype>(result->breakpoints.size()));
        for (auto i = 0; i < count; ++i) {
            auto const &breakpoint = result->breakpoints[i];
            if (breakpoint.id && !breakpoint.verified) {
                inactive[*breakpoint.id] = {fileName, lines[i], {}};
                updateBreakpoint(breakpoint);
            }
        }
    });
}

void DapSession::updateBreakpoint(const dap::Breakpoint &breakpoint) {
    if (!breakpoint.id || !inactive.contains(*breakpoint.id)) {
        return;
    }
    if (breakpoint.verified) {
        inactive.remove(*breakpoint.id);
    } else if (breakpoint.message) {
        inactive[*breakpoint.id].message = QString::fromStdString(*breakpoint.message);
    }
}

void DapSession::reportInactiveBreakpoints() {
    if (reportedInactive || !configured) {
        return;
    }
    reportedInactive = true;
    if (inactive.isEmpty()) {
        return;
    }
    auto text =
        tr("The debugger found no code for these breakpoints. If there should be, build the "
           "program with debug information:") +
        "\n";
    for (auto const &breakpoint : std::as_const(inactive)) {
        text += QString("    %1:%2")
                    .arg(QDir::toNativeSeparators(breakpoint.fileName))
                    .arg(breakpoint.line + 1);
        if (!breakpoint.message.isEmpty()) {
            text += " (" + breakpoint.message + ")";
        }
        text += "\n";
    }
    emit output(text);
}

/// The file of a frame, if it exists on this computer.
static QString sourceOf(const dap::StackFrame &frame) {
    if (!frame.source || !frame.source->path) {
        return {};
    }
    auto fileName = QDir::fromNativeSeparators(QString::fromStdString(*frame.source->path));
    return QFileInfo(fileName).isFile() ? fileName : QString();
}

void DapSession::selectThread(dap::Integer threadId) {
    if (currentState != State::Stopped) {
        return;
    }
    stoppedThread = threadId;
    stackFrames.clear();
    frameIndex = -1;
    auto request = dap::StackTraceRequest{.threadId = threadId, .startFrame = 0, .levels = 100};
    client.send(request, [this, threadId](const auto &result) {
        if (!result || currentState != State::Stopped || stoppedThread != threadId) {
            return;
        }
        stackFrames = result->stackFrames;
        emit framesChanged();
        // A crash is usually inside a system library. Show who called it.
        auto hasSource = [](const auto &frame) { return !sourceOf(frame).isEmpty(); };
        auto found = std::find_if(stackFrames.begin(), stackFrames.end(), hasSource);
        selectFrame(found == stackFrames.end() ? 0 : int(found - stackFrames.begin()));
    });
}

void DapSession::selectFrame(int index) {
    if (currentState != State::Stopped || index < 0 || index >= int(stackFrames.size())) {
        return;
    }
    frameIndex = index;
    auto const &frame = stackFrames[index];
    emit frameSelected();
    emit stoppedAt(sourceOf(frame), static_cast<int>(frame.line) - 1);
}

void DapSession::requestScopes(std::function<void(const std::vector<dap::Scope> &)> handler) {
    if (currentState != State::Stopped || frameIndex < 0) {
        handler({});
        return;
    }
    client.send(dap::ScopesRequest{.frameId = stackFrames[frameIndex].id},
                [handler = std::move(handler)](const auto &result) {
                    handler(result ? result->scopes : std::vector<dap::Scope>());
                });
}

void DapSession::requestVariables(dap::Integer reference, int count,
                                  std::function<void(const std::vector<dap::Variable> &)> handler) {
    if (currentState != State::Stopped) {
        handler({});
        return;
    }
    auto request = dap::VariablesRequest{.variablesReference = reference};
    if (count > 0) {
        request.start = 0;
        request.count = count;
    }
    client.send(request, [handler = std::move(handler)](const auto &result) {
        handler(result ? result->variables : std::vector<dap::Variable>());
    });
}

void DapSession::disconnectAdapter() {
    if (disconnecting) {
        return;
    }
    disconnecting = true;
    auto request = dap::DisconnectRequest();
    if (capabilities.supportTerminateDebuggee.value_or(false)) {
        request.terminateDebuggee = true;
    }
    client.send(request);

    // Also when the adapter hangs. Closing its input stops it when it is run by a kit, as then
    // kill() stops only the script.
    QTimer::singleShot(3s, &process, [this]() {
        process.closeWriteChannel();
        process.kill();
    });
}

void DapSession::adapterExited() {
    if (currentState == State::Ended) {
        return;
    }
    client.close();
    if (!initialized) {
        auto text = startupErrors.trimmed().isEmpty() ? startupText : startupErrors;
        // The last lines are the reason, before them is the output of the kit
        emit adapterFailed(text.trimmed().section('\n', -2).simplified());
    } else {
        if (!disconnecting) {
            emit output(tr("%1 stopped working").arg(adapter.name) + "\n");
        }
        reportInactiveBreakpoints();
    }
    setState(State::Ended);
    emit ended();
}

void DapSession::setState(State newState) {
    if (currentState != newState) {
        currentState = newState;
        emit stateChanged();
    }
}
