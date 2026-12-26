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

  signals:
    void stateChanged();
    /// The file is empty if there is no source for the place where the program stopped.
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
    void findStopLocation(dap::Integer threadId);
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
    /// The function which is displayed. Not the top one, if that one has no source.
    std::optional<dap::Integer> stoppedFrame;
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
