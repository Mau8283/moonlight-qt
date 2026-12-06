#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>

// Adaptive bitrate for hosts that advertise LI_FF_ADAPTIVE_BITRATE.
//
// Fed once per statistics window (about a second) with what the client already measures:
// frames the network lost and the control stream's round trip. It cuts the bitrate quickly
// when the path shows congestion (losses, or a round trip well above its recent minimum) and
// climbs back slowly while the path stays clean. It never asks for more than the bitrate the
// session was negotiated with.
class AdaptiveBitrateController
{
public:
    // Loss share (per mille) that counts as congestion, and the minimum number of lost frames.
    static constexpr uint32_t k_LossPerMille = 20;
    static constexpr uint32_t k_MinLostFrames = 2;
    // A round trip this far above the recent minimum counts as a growing queue.
    static constexpr uint32_t k_RttRiseMinMs = 30;
    // Windows of history for the round-trip baseline.
    static constexpr size_t k_RttHistory = 10;
    // Clean windows needed before climbing, and between two climbs.
    static constexpr int k_CleanWindowsToRise = 5;
    // Windows to wait after a cut before another cut.
    static constexpr int k_CutCooldownWindows = 2;

    explicit AdaptiveBitrateController(int maxKbps = 0)
    {
        reset(maxKbps);
    }

    void reset(int maxKbps)
    {
        m_MaxKbps = std::max(maxKbps, 0);
        m_MinKbps = std::max(1000, m_MaxKbps * 15 / 100);
        if (m_MinKbps > m_MaxKbps) {
            m_MinKbps = m_MaxKbps;
        }
        m_CurrentKbps = m_MaxKbps;
        m_CleanWindows = 0;
        m_CongestedWindows = 0;
        m_CooldownWindows = 0;
        m_RttHistory.clear();
    }

    int currentKbps() const
    {
        return m_CurrentKbps;
    }

    int maxKbps() const
    {
        return m_MaxKbps;
    }

    // One statistics window. Returns the bitrate to ask the host for, or 0 for no change.
    int onWindow(uint32_t totalFrames, uint32_t lostFrames, uint32_t rttMs)
    {
        if (m_MaxKbps <= 0 || totalFrames == 0) {
            return 0;
        }

        // Baseline: the lowest round trip of the recent windows (before adding this one, so a
        // sudden rise is measured against the calm before it)
        uint32_t baseline = rttMs;
        for (uint32_t rtt : m_RttHistory) {
            baseline = std::min(baseline, rtt);
        }
        if (rttMs != 0) {
            m_RttHistory.push_back(rttMs);
            if (m_RttHistory.size() > k_RttHistory) {
                m_RttHistory.pop_front();
            }
        }

        const bool lossy = lostFrames >= k_MinLostFrames &&
                           (uint64_t)lostFrames * 1000 >= (uint64_t)totalFrames * k_LossPerMille;
        const bool queued = rttMs != 0 && baseline != 0 &&
                            rttMs > baseline + std::max(k_RttRiseMinMs, baseline / 2);
        // A round trip spike alone has to last two windows; losses act at once
        m_CongestedWindows = queued ? m_CongestedWindows + 1 : 0;
        const bool congested = lossy || m_CongestedWindows >= 2;

        if (m_CooldownWindows > 0) {
            m_CooldownWindows--;
        }

        if (congested) {
            m_CleanWindows = 0;
            if (m_CooldownWindows > 0 || m_CurrentKbps <= m_MinKbps) {
                return 0;
            }
            // Heavier losses cut deeper
            const bool heavy = (uint64_t)lostFrames * 1000 >= (uint64_t)totalFrames * 100;
            int next = (int)((int64_t)m_CurrentKbps * (heavy ? 50 : 70) / 100);
            next = std::max(next, m_MinKbps);
            m_CooldownWindows = k_CutCooldownWindows;
            return change(next);
        }

        if (++m_CleanWindows < k_CleanWindowsToRise || m_CurrentKbps >= m_MaxKbps) {
            return 0;
        }
        m_CleanWindows = 0;
        int next = m_CurrentKbps + std::max(250, m_CurrentKbps / 10);
        next = std::min(next, m_MaxKbps);
        return change(next);
    }

private:
    int change(int next)
    {
        if (next == m_CurrentKbps) {
            return 0;
        }
        m_CurrentKbps = next;
        return next;
    }

    int m_MaxKbps;
    int m_MinKbps;
    int m_CurrentKbps;
    int m_CleanWindows;
    int m_CongestedWindows;
    int m_CooldownWindows;
    std::deque<uint32_t> m_RttHistory;
};
