#pragma once

#include <QList>
#include <QString>

#include "include/engine/EngineTypes.h"

namespace libcore { struct SpeedTestResult; }   // struct in the generated libcore.pb.h

namespace Engine {
    // One profile's answer, as far as the progress view tells them apart.
    struct TestOutcome {
        // Stalled takes back the Passed reported for the same profile before.
        enum class Verdict { Passed, Failed, Skipped, Stalled };
        Verdict verdict = Verdict::Passed;
        int latencyMs = 0; // URL tests: what a passed or stalled profile measured
    };

    // View side of a test session. Synchronous, in session order, on the thread noted per method. Never queue the panel
    // calls: a seed could then land after the clear of the previous session.
    class TestObserver {
    public:
        virtual ~TestObserver() = default;

        // Test threads; must be thread-safe. profileIds identify the groups actually being tested.
        virtual void testPanelSeeded(TestKind kind, int totalProfiles, const QList<int> &profileIds) = 0;
        virtual void testProgressed(const TestOutcome &outcome) = 0;
        // interactive: a person started the run; scheduled and ranking runs are not.
        virtual void testPanelsCleared(bool interactive) = 0;
        // force false may be throttled away; off the main thread it may block until the main thread has rendered.
        virtual void testViewChanged(bool force) = 0;

        // Main thread.
        virtual void speedTestProgress(const QString &profileName, const libcore::SpeedTestResult &result) = 0;
        virtual void testedProfilesChanged(const QList<int> &profileIds) = 0;
    };
} // namespace Engine
