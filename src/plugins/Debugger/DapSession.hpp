/**
 * \file DapSession.hpp
 * \brief Debugs one program, using a debug adapter
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <QObject>
#include <QProcess>
#include <QSet>

#include <dap/client.h>

#include "BreakpointStore.hpp"
#include "DebugAdapters.hpp"

/// Lines are 0-based, as in the editor. In DAP they start at 1, and are converted only here.
class DapSession : public QObject {
    Q_OBJECT

  public:
    enum class State { Starting, Running, Stopped, Ended };

    DapSession(const DebugAdapter &adapter, const DebugTarget &target,
               const BreakpointStore &breakpoints, QObject *parent = nullptr);
    ~DapSession();

    State state() const { return currentState; }

    // These are valid when the program is stopped
    const std::vector<dap::Thread> &threads() const { return knownThreads; }
    dap::Integer currentThread() const { return stoppedThread; }
    const std::vector<dap::StackFrame> &frames() const { return stackFrames; }
    int currentFrame() const { return frameIndex; }

    void start();
    void stop();
    void resume();
    void stepOver();
    void stepInto();
    void stepOut();
    void setBreakpoints(const QString &fileName, const QList<int> &lines);
    /// Gets the value where the program stopped, for example "3 (int)". It is empty if there is
    /// nothing to display.
    void evaluate(const QString &expression, std::function<void(const QString &)> handler);

    /// Steps are done in this thread.
    void selectThread(dap::Integer threadId);
    void selectFrame(int index);
    /// Variables of the selected frame. The handlers get an empty list if there is an error.
    void requestScopes(std::function<void(const std::vector<dap::Scope> &)> handler);
    /// @param count of children to get, 0 gets all of them
    void requestVariables(dap::Integer reference, int count,
                          std::function<void(const std::vector<dap::Variable> &)> handler);

  signals:
    void stateChanged();
    void threadsChanged();
    void framesChanged();
    void frameSelected();
    /// The place of the selected frame. The file is empty if it has no source.
    void stoppedAt(const QString &fileName, int line);
    void output(const QString &text);
    /// The adapter does not work on this computer, another one may work. Then the session ended.
    void adapterFailed(const QString &reason);
    void ended();

  private:
    struct SentBreakpoint {
        QString fileName;
        int line = 0;
        QString message;
    };

    void connectClient();
    void initialize();
    void sendBreakpoints(const QString &fileName);
    void updateBreakpoint(const dap::Breakpoint &breakpoint);
    void reportInactiveBreakpoints();
    void disconnectAdapter();
    void adapterExited();
    void setState(State newState);

    /// Continue and step: the program runs, unless the adapter refuses.
    template <typename Request> void run() {
        if (currentState != State::Stopped) {
            return;
        }
        setState(State::Running);
        client.send(Request{.threadId = stoppedThread}, [this](const auto &result) {
            if (!result && result.error().kind == dap::Error::Kind::Rejected) {
                emit output(QString::fromStdString(result.error().message) + "\n");
                setState(State::Stopped);
            }
        });
    }

    DebugAdapter adapter;
    DebugTarget target;
    BreakpointStore breakpoints;

    QProcess process;
    dap::Client client;
    dap::Capabilities capabilities;
    State currentState = State::Starting;
    dap::Integer stoppedThread = 0;
    std::vector<dap::Thread> knownThreads;
    std::vector<dap::StackFrame> stackFrames;
    int frameIndex = -1;
    bool initialized = false;
    bool configured = false;
    bool disconnecting = false;
    /// What was written before the adapter started. Explains why it did not.
    QString startupText;
    QString startupErrors;
    /// Breakpoints which the adapter did not find in the program, by their id.
    QMap<dap::Integer, SentBreakpoint> inactive;
    bool reportedInactive = false;
};
