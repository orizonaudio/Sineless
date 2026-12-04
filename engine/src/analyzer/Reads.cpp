#include "analyzer/Reads.h"

#include "engine/ChannelViews.h"

namespace orizon::engine::analysis {

bool Reads::readSamples(const SampleSource& source, int inputChannels, protocol::ChannelView view,
                        std::uint64_t start, std::span<float> destination, std::span<float> working)
{
    work.samplesRead += destination.size();
    return readView(source, inputChannels, view, start, destination, working);
}

bool Reads::readSamplesHeld(const SampleSource& source, int inputChannels,
                            protocol::ChannelView view, std::uint64_t start,
                            std::span<float> destination, std::span<float> working)
{
    work.samplesRead += destination.size();
    return readViewHeld(source, inputChannels, view, start, destination, working);
}

} // namespace orizon::engine::analysis
