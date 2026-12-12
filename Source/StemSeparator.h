#pragma once

#include <JuceHeader.h>
#include <array>
#include <functional>

namespace stems
{
using Cancelled = std::function<bool()>;

struct Result
{
    juce::File directory;
    juce::String status;
};

// Folder produced by htdemucs contains the four individual WAVs.
bool writeAlternateMixes (const juce::File& directory, const Cancelled& cancelled);

Result separate (const juce::AudioBuffer<float>& sample, double rate, const juce::String& title,
                 const juce::File& library, const Cancelled& cancelled);
}
