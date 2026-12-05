#pragma once

#include <cmath>
#include <cstddef>

namespace ttb
{
inline float dbToGain(double db)
{
    return static_cast<float>(std::pow(10.0, db / 20.0));
}

inline double gainToDb(double gain)
{
    return gain <= 1e-6 ? -120.0 : 20.0 * std::log10(gain);
}

// Soft clip for the return mix: unity below ±0.5, then a tanh knee that never passes ±1.
inline float softClip(float x)
{
    float const a = std::fabs(x);
    if (a <= 0.5F)
    {
        return x;
    }
    float const y = 0.5F + 0.5F * std::tanh((a - 0.5F) / 0.5F);
    return x < 0 ? -y : y;
}

struct Level
{
    double rmsDb = -120;
    double peakDb = -120;
};

// RMS and peak of interleaved samples, in dBFS.
inline Level measure(float const* samples, std::size_t count)
{
    double sum = 0;
    float peak = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        sum += static_cast<double>(samples[i]) * samples[i];
        peak = std::fmax(peak, std::fabs(samples[i]));
    }
    Level l;
    if (count > 0)
    {
        l.rmsDb = gainToDb(std::sqrt(sum / static_cast<double>(count)));
        l.peakDb = gainToDb(peak);
    }
    return l;
}

// A sine test tone (TalkToMe's per-port test tone, 400 or 1000 Hz at −18 dBFS).
class ToneGenerator
{
public:
    // Fills `frames` interleaved stereo samples.
    void fill(int hz, float* out, int frames)
    {
        double const step = 2.0 * M_PI * hz / 48000.0;
        float const amp = dbToGain(-18.0);
        for (int i = 0; i < frames; ++i)
        {
            float const v = amp * static_cast<float>(std::sin(phase_));
            out[2 * i] = v;
            out[2 * i + 1] = v;
            phase_ += step;
            if (phase_ > 2.0 * M_PI)
            {
                phase_ -= 2.0 * M_PI;
            }
        }
    }

private:
    double phase_ = 0;
};
} // namespace ttb
