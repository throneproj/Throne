#pragma once

#include "include/database/entities/Profile.h"

// The profile table's latency bands, shared with the data view's test bar.
enum class LatencyGrade { None, Good, Fair, Slow, Stalled, Failed, ConnectOnly };

inline LatencyGrade latencyGradeOf(int latencyMs) {
    if (latencyMs == Configs::kLatencyConnectOnly) return LatencyGrade::ConnectOnly;
    if (latencyMs == Configs::kLatencyStalled) return LatencyGrade::Stalled;
    if (latencyMs < 0) return LatencyGrade::Failed; // failed or inconclusive
    if (latencyMs == 0) return LatencyGrade::None;
    if (latencyMs <= 100) return LatencyGrade::Good;
    if (latencyMs <= 300) return LatencyGrade::Fair;
    return LatencyGrade::Slow;
}
