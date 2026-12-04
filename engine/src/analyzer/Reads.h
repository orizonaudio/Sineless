#pragma once

#include "engine/Analyzer.h"
#include "engine/SampleSource.h"

#include <cstdint>
#include <span>

namespace orizon::engine::analysis {

// The analysis's work, counted (AnalysisWork), and the reads that count themselves in it: every
// component reads the capture, held audio and sweep images through these.
struct Reads
{
    AnalysisWork work;

    // readView and readViewHeld (ChannelViews.h), counted in AnalysisWork::samplesRead.
    [[nodiscard]] bool readSamples(const SampleSource& source, int inputChannels,
                                   protocol::ChannelView view, std::uint64_t start,
                                   std::span<float> destination, std::span<float> working);
    bool readSamplesHeld(const SampleSource& source, int inputChannels, protocol::ChannelView view,
                         std::uint64_t start, std::span<float> destination,
                         std::span<float> working);
};

} // namespace orizon::engine::analysis
