/*
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 * Copyright (C) 2022-2023 The LineageOS Project
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above
 *       copyright notice, this list of conditions and the following
 *       disclaimer in the documentation and/or other materials provided
 *       with the distribution.
 *     * Neither the name of The Linux Foundation nor the names of its
 *       contributors may be used to endorse or promote products derived
 *       from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
 * OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * Changes from Qualcomm Innovation Center are provided under the following license:
 * Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define LOG_TAG "libqtivibratoreffect.xiaomi"

#include <aidl/android/hardware/vibrator/CompositePrimitive.h>
#include <aidl/android/hardware/vibrator/Effect.h>
#include <android-base/logging.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "effect.h"

using aidl::android::hardware::vibrator::CompositePrimitive;
using aidl::android::hardware::vibrator::Effect;

namespace {

constexpr uint32_t kSampleRateHz = 16000;
constexpr uint32_t kPrimitiveMask = (1U << 15);
constexpr double kPi = 3.14159265358979323846;

constexpr const char* kLraFreqSysfsPath = "/sys/class/qcom-haptics/lra_frequency_hz";
constexpr float kDefaultF0Hz = 170.0f;
constexpr float kMinF0Hz = 160.0f;
constexpr float kMaxF0Hz = 180.0f;

// Custom FIFO mode on HAP530_HV disables hardware closed-loop braking and drives
// up to custom_vmax_mv (8200 mV). Short transients use 180-degree reverse-phase
// active braking; sustained (>30 ms) primitives cap amplitude <= 36 (<= 2.32 V peak).
constexpr double kBrakeRatio = 0.65;
constexpr double kMaxSustainedAmp = 36.0;

std::once_flag sInitOnce;
std::unordered_map<uint32_t, std::vector<int8_t>> sEffectFifoData;
std::unordered_map<uint32_t, effect_stream> sEffectStreams;

inline int8_t clampSample(double value) {
    long rounded = std::lround(value);
    return static_cast<int8_t>(std::clamp(rounded, -127L, 127L));
}

float readCalibratedF0Hz() {
    std::ifstream file(kLraFreqSysfsPath);
    if (!file.is_open()) {
        LOG(WARNING) << "Unable to open " << kLraFreqSysfsPath << ", using default "
                     << kDefaultF0Hz << " Hz";
        return kDefaultF0Hz;
    }

    std::string line;
    if (!std::getline(file, line) || line.empty()) {
        return kDefaultF0Hz;
    }

    char* end = nullptr;
    long deciHz = std::strtol(line.c_str(), &end, 10);
    if (end == line.c_str() || deciHz <= 0) {
        return kDefaultF0Hz;
    }

    // Kernel exports cl_f_lra in 0.1 Hz units (e.g. "1699 Hz" -> 169.9 Hz).
    float freqHz = static_cast<float>(deciHz) / 10.0f;
    if (freqHz < kMinF0Hz || freqHz > kMaxF0Hz) {
        LOG(WARNING) << "Calibrated f0 " << freqHz << " Hz out of range, clamping";
        freqHz = std::clamp(freqHz, kMinF0Hz, kMaxF0Hz);
    }

    LOG(INFO) << "Calibrated LRA f0 = " << freqHz << " Hz";
    return freqHz;
}

std::vector<int8_t> synthesizeImpulse(double fStartHz, double fEndHz, double driveCycles,
                                      double brakeCycles, double peakAmp, double brakeRatio,
                                      bool softEnvelope, size_t fixedTotalSamples = 0) {
    const double fAvgHz = 0.5 * (fStartHz + fEndHz);
    const size_t driveSamples =
            std::max<size_t>(1, static_cast<size_t>(std::lround(driveCycles * kSampleRateHz / fAvgHz)));
    const size_t brakeSamples =
            (fixedTotalSamples > driveSamples)
                    ? (fixedTotalSamples - driveSamples)
                    : std::max<size_t>(
                              1, static_cast<size_t>(std::lround(brakeCycles * kSampleRateHz / fEndHz)));

    std::vector<int8_t> pcm;
    pcm.reserve(driveSamples + brakeSamples);

    const double totalDrivePhase = 2.0 * kPi * driveCycles;
    for (size_t i = 0; i < driveSamples; ++i) {
        const double u = (static_cast<double>(i) + 0.5) / static_cast<double>(driveSamples);
        const double phase =
                totalDrivePhase * (fStartHz * u + 0.5 * (fEndHz - fStartHz) * u * u) / fAvgHz;
        double env = 1.0;
        if (softEnvelope) {
            env = 0.70 + 0.30 * std::sin(kPi * u);
        }
        pcm.push_back(clampSample(peakAmp * env * std::sin(phase)));
    }

    const double brakeAmp = peakAmp * brakeRatio;
    for (size_t j = 0; j < brakeSamples; ++j) {
        const double u = (static_cast<double>(j) + 0.5) / static_cast<double>(brakeSamples);
        const double bPhase =
                totalDrivePhase + 2.0 * kPi * fEndHz * (static_cast<double>(j) + 0.5) / kSampleRateHz;
        double taper = 1.0;
        if (u > 0.75) {
            taper = 0.5 * (1.0 + std::cos(kPi * (u - 0.75) / 0.25));
        }
        pcm.push_back(clampSample(-brakeAmp * taper * std::sin(bPhase)));
    }

    return pcm;
}

std::vector<int8_t> synthesizeDoublePulse(const std::vector<int8_t>& firstPulse, uint32_t gapMs,
                                          const std::vector<int8_t>& secondPulse) {
    const size_t gapSamples = (static_cast<size_t>(gapMs) * kSampleRateHz) / 1000;
    std::vector<int8_t> pcm;
    pcm.reserve(firstPulse.size() + gapSamples + secondPulse.size());
    pcm.insert(pcm.end(), firstPulse.begin(), firstPulse.end());
    pcm.insert(pcm.end(), gapSamples, 0);
    pcm.insert(pcm.end(), secondPulse.begin(), secondPulse.end());
    return pcm;
}

std::vector<int8_t> synthesizeSustainedRamp(double fStartHz, double fEndHz, uint32_t totalMs,
                                            double startAmp, double endAmp, bool rising) {
    const size_t totalSamples = (static_cast<size_t>(totalMs) * kSampleRateHz) / 1000;
    const size_t brakeSamples =
            std::max<size_t>(1, static_cast<size_t>(std::lround(0.45 * kSampleRateHz / fEndHz)));
    const size_t targetDrive = (totalSamples > brakeSamples) ? (totalSamples - brakeSamples) : 1;

    const double fAvgHz = 0.5 * (fStartHz + fEndHz);
    const double rawCycles = static_cast<double>(targetDrive) * fAvgHz / kSampleRateHz;
    const double alignedHalfCycles = std::max(1.0, std::round(rawCycles * 2.0));
    const double driveCycles = alignedHalfCycles * 0.5;
    const size_t driveSamples =
            std::max<size_t>(1, static_cast<size_t>(std::lround(driveCycles * kSampleRateHz / fAvgHz)));

    std::vector<int8_t> pcm;
    pcm.reserve(driveSamples + brakeSamples);

    const double totalDrivePhase = 2.0 * kPi * driveCycles;
    const double clampedStart = std::min(startAmp, kMaxSustainedAmp);
    const double clampedEnd = std::min(endAmp, kMaxSustainedAmp);

    for (size_t i = 0; i < driveSamples; ++i) {
        const double u = (static_cast<double>(i) + 0.5) / static_cast<double>(driveSamples);
        const double phase =
                totalDrivePhase * (fStartHz * u + 0.5 * (fEndHz - fStartHz) * u * u) / fAvgHz;
        double amp;
        if (rising) {
            amp = clampedStart + (clampedEnd - clampedStart) * std::pow(u, 1.45);
        } else {
            const double inv = 1.0 - u;
            amp = clampedEnd + (clampedStart - clampedEnd) * std::pow(inv, 1.45);
            if (u < 0.04) {
                amp *= (u / 0.04);
            }
        }
        amp = std::min(amp, kMaxSustainedAmp);
        pcm.push_back(clampSample(amp * std::sin(phase)));
    }

    const double brakeAmp = std::min(clampedEnd * kBrakeRatio, kMaxSustainedAmp);
    for (size_t j = 0; j < brakeSamples; ++j) {
        const double u = (static_cast<double>(j) + 0.5) / static_cast<double>(brakeSamples);
        const double bPhase =
                totalDrivePhase + 2.0 * kPi * fEndHz * (static_cast<double>(j) + 0.5) / kSampleRateHz;
        double taper = (u > 0.75) ? 0.5 * (1.0 + std::cos(kPi * (u - 0.75) / 0.25)) : 1.0;
        pcm.push_back(clampSample(-brakeAmp * taper * std::sin(bPhase)));
    }

    return pcm;
}

std::vector<int8_t> synthesizeSpin(double fHz, uint32_t totalMs, double peakAmp) {
    const size_t totalSamples = (static_cast<size_t>(totalMs) * kSampleRateHz) / 1000;
    const double clampedPeak = std::min(peakAmp, kMaxSustainedAmp);

    std::vector<int8_t> pcm;
    pcm.reserve(totalSamples);

    for (size_t i = 0; i < totalSamples; ++i) {
        const double u = (static_cast<double>(i) + 0.5) / static_cast<double>(totalSamples);
        const double s = std::sin(2.0 * kPi * u);
        const double env = s * s;
        const double phase = 2.0 * kPi * fHz * (static_cast<double>(i) + 0.5) / kSampleRateHz;
        pcm.push_back(clampSample(clampedPeak * env * std::sin(phase)));
    }

    return pcm;
}

void registerWaveform(uint32_t uniqueId, std::vector<int8_t> pcm) {
    const uint32_t effectId = uniqueId & ~kPrimitiveMask;
    auto [it, inserted] = sEffectFifoData.emplace(uniqueId, std::move(pcm));
    if (!inserted) {
        return;
    }
    sEffectStreams.emplace(
            uniqueId,
            effect_stream(effectId, static_cast<uint32_t>(it->second.size()), kSampleRateHz,
                          it->second.data()));
}

void initEffects() {
    const double f0 = static_cast<double>(readCalibratedF0Hz());

    // Short HV transients (<= 22 ms): Pixel-tight duration with 180-degree active braking.
    const auto clickPcm = synthesizeImpulse(f0, f0, 1.15, 0.45, 114.0, kBrakeRatio, false);
    const auto softClickPcm = synthesizeImpulse(f0, f0, 1.15, 0.45, 82.0, kBrakeRatio, false);
    const auto heavyClickPcm =
            synthesizeImpulse(0.95 * f0, 0.95 * f0, 1.5, 0.50, 122.0, kBrakeRatio, false);
    const auto doubleClickPcm = synthesizeDoublePulse(softClickPcm, 85, heavyClickPcm);
    const auto tickPcm = synthesizeImpulse(f0, f0, 0.85, 0.45, 90.0, kBrakeRatio, false);
    const auto lightTickPcm = synthesizeImpulse(f0, f0, 0.65, 0.42, 90.0, kBrakeRatio, false);
    const auto textureTickPcm = synthesizeImpulse(f0, f0, 0.65, 0.42, 68.0, kBrakeRatio, false);
    const auto lowTickPcm =
            synthesizeImpulse(0.89 * f0, 0.89 * f0, 0.95, 0.42, 98.0, kBrakeRatio, false, 144);
    const auto popPcm =
            synthesizeImpulse(0.92 * f0, 1.12 * f0, 1.25, 0.45, 108.0, kBrakeRatio, false);
    const auto thudPcm =
            synthesizeImpulse(0.86 * f0, 0.86 * f0, 2.25, 0.50, 96.0, kBrakeRatio, true);

    // Sustained expressive primitives (> 30 ms): hard-capped <= +/-36 (<= 2.32 V peak).
    const auto spinPcm = synthesizeSpin(0.96 * f0, 60, 36.0);
    const auto quickRisePcm =
            synthesizeSustainedRamp(0.94 * f0, 1.03 * f0, 80, 11.0, 36.0, true);
    const auto slowRisePcm =
            synthesizeSustainedRamp(0.95 * f0, 1.00 * f0, 180, 10.0, 35.0, true);
    const auto quickFallPcm =
            synthesizeSustainedRamp(1.02 * f0, 0.90 * f0, 65, 36.0, 10.0, false);

    registerWaveform(static_cast<uint32_t>(Effect::CLICK), clickPcm);
    registerWaveform(static_cast<uint32_t>(Effect::DOUBLE_CLICK), doubleClickPcm);
    registerWaveform(static_cast<uint32_t>(Effect::TICK), tickPcm);
    registerWaveform(static_cast<uint32_t>(Effect::THUD), thudPcm);
    registerWaveform(static_cast<uint32_t>(Effect::POP), popPcm);
    registerWaveform(static_cast<uint32_t>(Effect::HEAVY_CLICK), heavyClickPcm);
    registerWaveform(static_cast<uint32_t>(Effect::TEXTURE_TICK), textureTickPcm);

    registerWaveform(static_cast<uint32_t>(CompositePrimitive::CLICK) | kPrimitiveMask, clickPcm);
    registerWaveform(static_cast<uint32_t>(CompositePrimitive::THUD) | kPrimitiveMask, thudPcm);
    registerWaveform(static_cast<uint32_t>(CompositePrimitive::SPIN) | kPrimitiveMask, spinPcm);
    registerWaveform(static_cast<uint32_t>(CompositePrimitive::QUICK_RISE) | kPrimitiveMask,
                     quickRisePcm);
    registerWaveform(static_cast<uint32_t>(CompositePrimitive::SLOW_RISE) | kPrimitiveMask,
                     slowRisePcm);
    registerWaveform(static_cast<uint32_t>(CompositePrimitive::QUICK_FALL) | kPrimitiveMask,
                     quickFallPcm);
    registerWaveform(static_cast<uint32_t>(CompositePrimitive::LIGHT_TICK) | kPrimitiveMask,
                     lightTickPcm);
    registerWaveform(static_cast<uint32_t>(CompositePrimitive::LOW_TICK) | kPrimitiveMask,
                     lowTickPcm);
}

}  // namespace

const struct effect_stream* get_effect_stream(uint32_t effectId) {
    std::call_once(sInitOnce, initEffects);
    const auto it = sEffectStreams.find(effectId);
    return (it != sEffectStreams.end()) ? &it->second : nullptr;
}
