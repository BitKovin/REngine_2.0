// RainDensity - one optical-depth model every rain band uses (RAIN_DESIGN.md 6.2, Part F): the near drops' own
// numbers give the rain's optical depth per metre of view ray, and the distant bands match it over the slab of
// rain they stand for, so the hand-over blends in density instead of fading alpha.

#pragma once

#include "RainProfile.h"
#include "RainWeather.h"

#include <string>

class RainDensity
{
public:
    // The near-drop / distant hand-over zone (m): drops thin by rank over it, the distant sheets thicken by
    // 1 - w over the same hashed-edge curve, so the total rain density stays the same through the zone.
    static constexpr float kHandoverWidth = 4.0f;

    // Distance strength (art): physically matched rain can hardly be seen, so all falling rain is strengthened by one
    // curve of horizontal distance - the profile's nearGain up to kGainStart, its distGain from kGainFull.
    static constexpr float kGainStart = 8.0f;
    static constexpr float kGainFull = 35.0f;
    static float DistanceGain(const RainProfile& p, float distance);
    // How much of the close rain's own look (strength, width) is left at this distance: 1 up to kGainStart, 0 from kGainFull.
    static float CloseShare(float distance);

    // Calibration constant on tau (Part F). TauPerMetre is built from the near drops' own numbers, so it already
    // IS the drops' optical depth per metre; k = 1 uses it directly for the distant sheets. Checked against the
    // drops-only reference (nr 45, ca 0, fa 0) per floor distance on G1: from 28 to 44 m the default (drops to
    // 30 m, then sheets) stays within 10% of it at dg 1 and 3. This is the single place to rescale the distant density.
    static constexpr float kTauCalibration = 1.0f;

    // Mean alpha of the nested density textures (Part G), measured once per look with pngio_rgba.py.
    // Level 0 = rain_dist_d1 (sparse base), 1 = rain_dist_e2, 2 = rain_dist_e3 (extra streaks only).
    static float TexAlpha(const std::string& look, int level);

    // Optical depth per metre of view ray at density sheet S: visible drops per m^3 (from the near emitter's
    // slot density and rank threshold) x the mean streak area (length x core width) x dropAlpha x visibility.
    // The near band's drop trains have this density per m^3 at every distance and height: members of a train
    // stand slabAbove + slabBelow + the slot's rest apart.
    static float TauPerMetre(const RainWeather& weather, const RainProfile& p, float sheet);
    // The same without the profile's visibility: how much rain there is, however strongly it is drawn.
    static float FullTauPerMetre(const RainWeather& weather, const RainProfile& p, float sheet);

    // Target coverage of a distant element standing for rain in a slab of `depth` metres.
    static float Coverage(float tau, float depth);
};
