#include "PitchShifterDsp.h"

namespace
{
    constexpr double twoPi = juce::MathConstants<double>::twoPi;

    double princarg (double phase) { return phase - twoPi * std::floor (phase / twoPi + 0.5); }
}

//==============================================================================
// SpectralShifter

void SpectralShifter::prepare (double sr, int numChannels)
{
    sampleRate = sr;
    channels = juce::jlimit (1, 2, numChannels);
    size = sizeFor (sr);
    hop = size / 8;
    bins = size / 2 + 1;
    fft = std::make_unique<juce::dsp::FFT> (juce::roundToInt (std::log2 (size)));

    window.resize ((size_t) size);
    for (int n = 0; n < size; ++n)
        window[(size_t) n] = (float) (0.5 - 0.5 * std::cos (twoPi * n / size));   // periodisches Hann

    for (int ch = 0; ch < 2; ++ch)
    {
        input[ch].assign ((size_t) size, 0.0f);
        accum[ch].assign ((size_t) size, 0.0f);
        output[ch].assign ((size_t) hop, 0.0f);
        old[ch].assign ((size_t) hop, 0.0f);
        spectrum[ch].assign ((size_t) bins, {});
        previous[ch].assign ((size_t) bins, {});
        shifted[ch].assign ((size_t) bins, {});
    }
    work.assign ((size_t) size * 2, 0.0f);
    cepstrumWork.assign ((size_t) size, {});
    cepstrumOut.assign ((size_t) size, {});
    magnitude.assign ((size_t) bins, 0.0f);
    previousMagnitude.assign ((size_t) bins, 0.0f);
    logEnvelope.assign ((size_t) bins, 0.0f);
    for (int ch = 0; ch < 2; ++ch)
    {
        theta[ch].assign ((size_t) bins, 0.0f);
        previousTheta[ch].assign ((size_t) bins, 0.0f);
        previousShift[ch].assign ((size_t) bins, 0);
        currentShift[ch].assign ((size_t) bins, 0);
    }
    peaks.reserve ((size_t) bins);
    hull.reserve ((size_t) bins);
    powerCoef = 1.0 - std::exp (-1.0 / (0.08 * sr));
    gainCoef = 1.0 - std::exp (-1.0 / (0.05 * sr));
    reset();
}

void SpectralShifter::reset()
{
    for (int ch = 0; ch < 2; ++ch)
    {
        std::fill (input[ch].begin(), input[ch].end(), 0.0f);
        std::fill (accum[ch].begin(), accum[ch].end(), 0.0f);
        std::fill (output[ch].begin(), output[ch].end(), 0.0f);
        std::fill (previous[ch].begin(), previous[ch].end(), Complex {});
    }
    for (auto& o : old)
        std::fill (o.begin(), o.end(), 0.0f);
    std::fill (previousMagnitude.begin(), previousMagnitude.end(), 0.0f);
    for (int ch = 0; ch < 2; ++ch)
    {
        std::fill (previousTheta[ch].begin(), previousTheta[ch].end(), 0.0f);
        std::fill (previousShift[ch].begin(), previousShift[ch].end(), 0);
    }
    holdOff = 0;
    frameEnergyRatio = 1.0;
    unityRatio = true;
    inPower = outPower = 0.0;
    levelGain = 1.0;
    fill = 0;
    drift = driftTarget = 0.0;
    driftFrames = 0;
}

void SpectralShifter::processSample (float* io, double ratio, double formantFactor, double spreadCents, float jitter)
{
    // Pegelausgleich: Phasen-Vocoder überlagern geräuschhafte Anteile nur teilweise phasenrichtig (Rauschen würde
    // bis zu 6 dB leiser). Langsamer Vergleich Ausgang <-> zeitgleiches Original (mal Energieverhältnis des
    // Rahmens), nur anheben (0 .. +6 dB): Töne bleiben unberührt (Verhältnis 1), Rauschen behält seinen Pegel.
    const int writeAt = size - hop + fill;
    double pin = 0.0, pout = 0.0;
    for (int ch = 0; ch < channels; ++ch)
    {
        const float o = output[ch][(size_t) fill], d = old[ch][(size_t) fill];
        pin += (double) d * d;
        pout += (double) o * o;
    }
    inPower += (pin * frameEnergyRatio - inPower) * powerCoef;
    outPower += (pout - outPower) * powerCoef;
    double target = 1.0;
    if (! unityRatio && inPower > 1.0e-12 && outPower > 1.0e-12)
        target = juce::jlimit (1.0, 2.0, std::sqrt (inPower / outPower));
    levelGain += (target - levelGain) * gainCoef;

    for (int ch = 0; ch < channels; ++ch)
    {
        input[ch][(size_t) writeAt] = io[ch];
        io[ch] = output[ch][(size_t) fill] * (float) levelGain;
    }

    if (++fill == hop)
    {
        processFrame (ratio, formantFactor, spreadCents, jitter);
        fill = 0;
    }
}

void SpectralShifter::spectralEnvelope (const std::vector<float>& mag, std::vector<float>& logEnv)
{
    // Hülle über die markanten Spitzen (Maximum in ±~70 Hz): bei Stimmen genau die Beträge der Harmonischen, ohne
    // die Täler dazwischen. Log-linear verbunden, dann per Cepstrum geglättet (nur niedrige Quefrenzen).
    // Für reelle, gerade Folgen ist die Vorwärts-FFT zugleich ihre eigene Umkehrung (bis auf 1/N).
    float peakMag = 0.0f;
    for (int k = 0; k < bins; ++k)
        peakMag = juce::jmax (peakMag, mag[(size_t) k]);
    const float floor = 1.0e-9f + peakMag * 1.0e-5f;

    const int reach = juce::jmax (3, size / 680);
    hull.clear();
    for (int k = 1; k < bins - 1; ++k)
    {
        bool top = mag[(size_t) k] > floor;
        for (int d = -reach; top && d <= reach; ++d)
            if (d != 0 && k + d >= 0 && k + d < bins && mag[(size_t) (k + d)] > mag[(size_t) k])
                top = false;
        if (top)
            hull.push_back (k);
    }

    for (int k = 0; k < bins; ++k)
        logEnv[(size_t) k] = std::log (mag[(size_t) k] + floor);
    if (! hull.empty())
    {
        for (int k = 0; k < bins; ++k)
        {
            float v;
            const auto it = std::lower_bound (hull.begin(), hull.end(), k);
            if (it == hull.begin())
                v = std::log (mag[(size_t) hull.front()] + floor);
            else if (it == hull.end())
                v = std::log (mag[(size_t) hull.back()] + floor);
            else
            {
                const int b = *it, a = *(it - 1);
                const float la = std::log (mag[(size_t) a] + floor), lb = std::log (mag[(size_t) b] + floor);
                v = la + (lb - la) * (float) (k - a) / (float) (b - a);
            }
            logEnv[(size_t) k] = v;
        }
    }

    for (int k = 0; k < size; ++k)
        cepstrumWork[(size_t) k] = Complex (logEnv[(size_t) (k < bins ? k : size - k)], 0.0f);
    fft->perform (cepstrumWork.data(), cepstrumOut.data(), false);

    const int cutoff = juce::jmax (8, juce::roundToInt (0.002 * sampleRate));   // 2 ms: glättet die Ecken der Hülle
    const int taper = cutoff / 4;
    for (int q = 0; q < size; ++q)
    {
        const int d = q <= size / 2 ? q : size - q;
        float w = 0.0f;
        if (d <= cutoff - taper)
            w = 1.0f;
        else if (d < cutoff)
            w = 0.5f + 0.5f * (float) std::cos (juce::MathConstants<double>::pi * (d - (cutoff - taper)) / taper);
        cepstrumWork[(size_t) q] = Complex (cepstrumOut[(size_t) q].real() * w, 0.0f);
    }
    fft->perform (cepstrumWork.data(), cepstrumOut.data(), false);

    const float scale = 1.0f / (float) size;
    for (int k = 0; k < bins; ++k)
        logEnv[(size_t) k] = cepstrumOut[(size_t) k].real() * scale;
}

void SpectralShifter::processFrame (double ratio, double formantFactor, double spreadCents, float jitter)
{
    // Jitter: langsame, zufällige Verstimmung (bis ±15 Cent) - lebendiger, ohne Körnung
    if (--driftFrames <= 0)
    {
        driftTarget = (double) jitter * 15.0 * (2.0 * random.nextDouble() - 1.0);
        driftFrames = 6 + random.nextInt (10);
    }
    drift += (driftTarget - drift) * 0.15;
    const double r = ratio * std::pow (2.0, drift / 1200.0);

    // Analyse
    for (int ch = 0; ch < channels; ++ch)
    {
        for (int n = 0; n < size; ++n)
            work[(size_t) n] = input[ch][(size_t) n] * window[(size_t) n];
        std::fill (work.begin() + size, work.end(), 0.0f);
        fft->performRealOnlyForwardTransform (work.data(), true);
        for (int k = 0; k < bins; ++k)
            spectrum[ch][(size_t) k] = Complex (work[(size_t) (2 * k)], work[(size_t) (2 * k + 1)]);
    }

    float peakMag = 0.0f;
    for (int k = 0; k < bins; ++k)
    {
        float m = 0.0f;
        for (int ch = 0; ch < channels; ++ch)
            m += std::abs (spectrum[ch][(size_t) k]);
        magnitude[(size_t) k] = m;
        peakMag = juce::jmax (peakMag, m);
    }

    // Transient (Anschlag): mehr als die Hälfte der hörbaren Bins steigt gegenüber dem letzten Rahmen um mehr als
    // 6 dB und die Energie insgesamt um mehr als 6 dB. Langsame Hüllkurven (Silben, Crescendo) lösen nicht aus.
    int considered = 0, rising = 0;
    double energy = 0.0, previousEnergy = 0.0;
    const float audible = peakMag * 1.0e-3f;
    for (int k = 1; k < bins; ++k)
    {
        const float m = magnitude[(size_t) k], pm = previousMagnitude[(size_t) k];
        energy += (double) m * m;
        previousEnergy += (double) pm * pm;
        if (m > audible || pm > audible)
        {
            ++considered;
            rising += m > 2.0f * pm ? 1 : 0;
        }
    }
    const bool transient = holdOff <= 0 && considered > 8 && rising > considered / 2 && energy > 4.0 * previousEnergy;
    holdOff = transient ? 4 : holdOff - 1;

    // Spitzen (lokale Maxima über ±2 Bins)
    peaks.clear();
    const float threshold = juce::jmax (peakMag * 1.0e-5f, 1.0e-9f);
    for (int k = 1; k < bins - 1; ++k)
    {
        const float m = magnitude[(size_t) k];
        if (m > threshold && m > magnitude[(size_t) (k - 1)] && m >= magnitude[(size_t) (k + 1)]
            && (k < 2 || m > magnitude[(size_t) (k - 2)]) && (k + 2 >= bins || m >= magnitude[(size_t) (k + 2)]))
            peaks.push_back (k);
    }

    for (int ch = 0; ch < channels; ++ch)
        std::fill (shifted[ch].begin(), shifted[ch].end(), Complex {});

    // Gebiete schieben: jedes Gebiet (Spitze bis zum Minimum zum Nachbarn) als Ganzes, mit einer Phasendrehung.
    // Jeder Kanal hat sein eigenes Verhältnis (Stereo-Verstimmung), die Analyse ist gemeinsam.
    double rc[2] = { r, r };
    if (channels > 1)
    {
        rc[0] = r * std::pow (2.0, -spreadCents / 1200.0);
        rc[1] = r * std::pow (2.0, spreadCents / 1200.0);
    }
    constexpr double pi = juce::MathConstants<double>::pi;
    const double expected = twoPi * hop / size;
    int regionStart = 0;
    for (size_t i = 0; i < peaks.size(); ++i)
    {
        const int p = peaks[i];
        int regionEnd = bins - 1;
        if (i + 1 < peaks.size())
        {
            regionEnd = p;
            for (int k = p + 1; k < peaks[i + 1]; ++k)
                if (magnitude[(size_t) k] < magnitude[(size_t) regionEnd])
                    regionEnd = k;
        }

        // Momentanfrequenz der Spitze (in Bins) aus dem Phasenfortschritt des lauteren Kanals
        int loud = 0;
        if (channels > 1 && std::abs (spectrum[1][(size_t) p]) > std::abs (spectrum[0][(size_t) p]))
            loud = 1;
        const Complex advance = spectrum[loud][(size_t) p] * std::conj (previous[loud][(size_t) p]);
        const double deviation = princarg ((double) std::arg (advance) - expected * p);
        const double freqBins = p + deviation / expected;

        for (int ch = 0; ch < channels; ++ch)
        {
            // Versatz in ganzen Bins, mit Hysterese (springt nicht hin und her, wenn das Ziel nahe x,5 liegt)
            const double exact = freqBins * (rc[ch] - 1.0);
            int shift = (int) std::lround (exact);
            const int before = previousShift[ch][(size_t) p];
            if (std::abs (exact - before) < 0.75)
                shift = before;

            // alpha = Phasenabstand Ziel - Original in Rahmenmitte, wächst um (Zielfrequenz - Frequenz) * Hop.
            // Die Drehung richtet die Rahmenmitte aus: theta = alpha - pi * Versatz (der Versatz um k Bins dreht die
            // Mitte um pi * k). Transient: theta = 0, das Original bleibt an seiner Stelle (knackig).
            double alpha = transient ? pi * shift
                                     : (double) previousTheta[ch][(size_t) p] + twoPi * freqBins / size * hop * (rc[ch] - 1.0);
            alpha = princarg (alpha);
            const Complex rotation = std::polar (1.0f, (float) (alpha - pi * shift));

            auto& th = theta[ch];
            auto& cs = currentShift[ch];
            auto& out = shifted[ch];
            const auto& in = spectrum[ch];
            for (int k = regionStart; k <= regionEnd; ++k)
            {
                th[(size_t) k] = (float) alpha;
                cs[(size_t) k] = shift;
                const int j = k + shift;
                if (j >= 0 && j < bins)
                    out[(size_t) j] += in[(size_t) k] * rotation;
            }
        }
        regionStart = regionEnd + 1;
    }
    if (peaks.empty())
        for (int ch = 0; ch < 2; ++ch)
        {
            std::fill (theta[ch].begin(), theta[ch].end(), 0.0f);
            std::fill (currentShift[ch].begin(), currentShift[ch].end(), 0);
        }

    // Formanten: Hüllkurve des Originals, um 'formantFactor' gestreckt, an der Zielstelle aufprägen
    // (Faktor 1 = Formanten bleiben stehen; Faktor = Verhältnis: wandern mit, nichts zu tun)
    bool envelopeReady = false;
    for (int ch = 0; ch < channels && ! peaks.empty(); ++ch)
    {
        if (std::abs (formantFactor - rc[ch]) < 1.0e-4)
            continue;
        if (! envelopeReady)
        {
            spectralEnvelope (magnitude, logEnvelope);
            envelopeReady = true;
        }
        auto envelopeAt = [this] (double bin)
        {
            const int b0 = juce::jlimit (0, bins - 2, (int) bin);
            const float f = (float) juce::jlimit (0.0, 1.0, bin - b0);
            return logEnvelope[(size_t) b0] + f * (logEnvelope[(size_t) (b0 + 1)] - logEnvelope[(size_t) b0]);
        };
        for (int j = 1; j < bins; ++j)
        {
            const double moved = j / rc[ch], wanted = j / formantFactor;
            if (moved >= bins - 1)
                continue;
            const float gain = std::exp (juce::jlimit (-3.45f, 2.3f, envelopeAt (wanted) - envelopeAt (moved)));   // -30 .. +20 dB
            shifted[ch][(size_t) j] *= gain;
        }
    }

    // Pegelausgleich: Energie des verschobenen Spektrums zu der des Originals (Bandgrenze, Formanten)
    {
        double ein = 0.0, eout = 0.0;
        for (int k = 0; k < bins; ++k)
        {
            const double c = (k == 0 || k == bins - 1) ? 1.0 : 2.0;
            for (int ch = 0; ch < channels; ++ch)
            {
                ein += c * std::norm (spectrum[ch][(size_t) k]);
                eout += c * std::norm (shifted[ch][(size_t) k]);
            }
        }
        frameEnergyRatio = ein > 1.0e-20 ? juce::jlimit (0.0, 4.0, eout / ein) : 1.0;
        unityRatio = std::abs (r - 1.0) < 1.0e-6 && std::abs (spreadCents) < 1.0e-6 && std::abs (formantFactor - 1.0) < 1.0e-6;
    }

    // Synthese: IFFT, Synthesefenster, Überlappen (Hann² bei 1/8-Hop summiert sich zu 3)
    const float scale = 1.0f / 3.0f;
    for (int ch = 0; ch < channels; ++ch)
    {
        for (int k = 0; k < bins; ++k)
        {
            work[(size_t) (2 * k)] = shifted[ch][(size_t) k].real();
            work[(size_t) (2 * k + 1)] = (k == 0 || k == bins - 1) ? 0.0f : shifted[ch][(size_t) k].imag();
        }
        std::fill (work.begin() + 2 * bins, work.end(), 0.0f);
        fft->performRealOnlyInverseTransform (work.data());

        auto& acc = accum[ch];
        for (int n = 0; n < size; ++n)
            acc[(size_t) n] += work[(size_t) n] * window[(size_t) n] * scale;

        std::copy (acc.begin(), acc.begin() + hop, output[ch].begin());
        std::move (acc.begin() + hop, acc.end(), acc.begin());
        std::fill (acc.end() - hop, acc.end(), 0.0f);

        std::copy (input[ch].begin(), input[ch].begin() + hop, old[ch].begin());   // passt zeitlich zu output
        std::move (input[ch].begin() + hop, input[ch].end(), input[ch].begin());
        std::swap (previous[ch], spectrum[ch]);
    }

    std::swap (previousMagnitude, magnitude);
    for (int ch = 0; ch < 2; ++ch)
    {
        std::swap (previousTheta[ch], theta[ch]);
        std::swap (previousShift[ch], currentShift[ch]);
    }
}

//==============================================================================
// PitchShifterDsp

int PitchShifterDsp::latencyFor (float grainMs, double sr)
{
    const double ms = 0.5 * juce::jlimit (minGrainMs, maxGrainMs, grainMs) + searchMs;
    return (int) std::round (ms * sr / 1000.0);
}

void PitchShifterDsp::prepare (double sr, int, int numChannels)
{
    sampleRate = sr;
    search = juce::jmax (1, (int) std::round (searchMs * sr / 1000.0));
    compare = juce::jmax (8, (int) std::round (compareMs * sr / 1000.0));

    spectralShifter.prepare (sr, numChannels);

    // Platz für Grain + Jitter + Suche bzw. die Latenz des Spektral-Verfahrens
    const int needed = juce::jmax ((int) std::ceil ((maxGrainMs + 4.0f * searchMs + compareMs) * sr / 1000.0),
                                   spectralShifter.getLatency()) + 16;
    const int size = juce::nextPowerOfTwo (needed);
    mask = size - 1;
    for (auto& h : history)
        h.assign ((size_t) size, 0.0f);
    mono.assign ((size_t) size, 0.0f);

    grainCoef = 1.0 - std::exp (-1.0 / (0.2 * sr));   // Grain-Änderung gleitet mit ~200 ms
    shifted.reset (sr, 0.03);
    mix.reset (sr, 0.02);
    compensation.reset (sr, 0.02);
    compensation.setCurrentAndTargetValue (compensate ? 1.0f : 0.0f);
    engineFade.reset (sr, 0.01);
    engineFade.setCurrentAndTargetValue (1.0f);

    for (auto* v : { &doubler, &bassVoice })
    {
        v->shifter.prepare (sr, numChannels);
        v->level.reset (sr, 0.05);
    }
    doubleDelaySamples = juce::roundToInt (doubleDelayMs * sr / 1000.0);
    const int dsize = juce::nextPowerOfTwo (doubleDelaySamples + 2);
    doubleMask = dsize - 1;
    for (auto& d : doubleDelay)
        d.assign ((size_t) dsize, 0.0f);

    // Tiefpass für den Bass (Butterworth 2. Ordnung)
    {
        const double w0 = juce::MathConstants<double>::twoPi * bassCutoffHz / sr, alpha = std::sin (w0) / (2.0 * std::sqrt (0.5));
        const double c = std::cos (w0), a0 = 1.0 + alpha;
        lowpassB0 = lowpassB2 = (float) ((1.0 - c) / 2.0 / a0);
        lowpassB1 = (float) ((1.0 - c) / a0);
        lowpassA1 = (float) (-2.0 * c / a0);
        lowpassA2 = (float) ((1.0 - alpha) / a0);
    }
    feedbackHpCoef = (float) std::exp (-juce::MathConstants<double>::twoPi * 30.0 / sr);
    feedbackRelease = (float) (1.0 - std::exp (-1.0 / (0.15 * sr)));
    feedbackAmount.reset (sr, 0.05);
    reset();
}

void PitchShifterDsp::resetExtras()
{
    for (auto* v : { &doubler, &bassVoice })
    {
        v->shifter.reset();
        v->running = false;
        v->warm = 0;
        v->level.setCurrentAndTargetValue (0.0f);
    }
    for (auto& d : doubleDelay)
        std::fill (d.begin(), d.end(), 0.0f);
    doublePos = 0;
    for (int ch = 0; ch < 2; ++ch)
    {
        lowpassState[ch][0] = lowpassState[ch][1] = 0.0f;
        feedbackSignal[ch] = feedbackHpState[ch] = feedbackHpPrev[ch] = 0.0f;
    }
    feedbackEnvelope = 0.0f;
}

void PitchShifterDsp::reset()
{
    for (auto& h : history)
        std::fill (h.begin(), h.end(), 0.0f);
    std::fill (mono.begin(), mono.end(), 0.0f);
    writePos = 0;
    phase = 0.5;
    offsetA = offsetB = 0.0;
    spectralShifter.reset();
    resetExtras();
    warmUp = 0;
    firstBlock = true;
}

void PitchShifterDsp::setInitialGrain (float grainMs)
{
    targetGrainMs = juce::jlimit (minGrainMs, maxGrainMs, grainMs);
    grain = 2.0 * (latencyFor (targetGrainMs, sampleRate) - search);
}

float PitchShifterDsp::read (const std::vector<float>& b, double delay) const
{
    const int whole = (int) delay;
    const float f = (float) (delay - whole);
    const int i0 = (writePos - whole) & mask;
    const float x0 = b[(size_t) i0];
    if (f == 0.0f)
        return x0;

    const float x1 = b[(size_t) ((i0 - 1) & mask)];
    if (whole < 1)
        return x0 + f * (x1 - x0);   // ganz vorne: linear (keine "Zukunft" lesen)

    const float xm = b[(size_t) ((i0 + 1) & mask)], x2 = b[(size_t) ((i0 - 2) & mask)];
    const float c1 = 0.5f * (x1 - xm);
    const float c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}

double PitchShifterDsp::bestDelay (double base, double otherDelay) const
{
    // Vergleich rückwärts ab der Leseposition (nur Vergangenheit, immer vorhanden)
    const int other = (int) std::round (otherDelay);
    const int lo = juce::jmax (0, (int) std::round (base) - search), hi = (int) std::round (base) + search;

    double bestScore = -1.0e30;
    int best = (int) std::round (base);
    for (int d = lo; d <= hi; ++d)
    {
        double cross = 0.0, energy = 1.0e-9;
        for (int k = 0; k < compare; k += 2)
        {
            const float a = mono[(size_t) ((writePos - d - k) & mask)];
            const float b = mono[(size_t) ((writePos - other - k) & mask)];
            cross += (double) a * b;
            energy += (double) a * a;
        }
        const double score = cross / std::sqrt (energy);
        if (score > bestScore)
        {
            bestScore = score;
            best = d;
        }
    }
    return (double) (best - (int) std::round (base));   // ganzzahliger Versatz zur Basis
}

void PitchShifterDsp::process (juce::AudioBuffer<float>& buffer, const Settings& s)
{
    targetGrainMs = juce::jlimit (minGrainMs, maxGrainMs, s.grainMs);
    const double targetGrain = 2.0 * (latencyFor (targetGrainMs, sampleRate) - search);   // gerade: Latenz ganzzahlig
    const double r = ratio (s);
    const bool wantSpectral = s.algorithm == spectral;

    // Extras (nur Spektral)
    const double spread = stereoMaxCents * juce::jlimit (0.0f, 1.0f, s.stereo);
    const double mainFormant = formantFactor (s, r);
    const double doubleRatio = r * std::pow (2.0, doubleDetuneCents / 1200.0);
    const double doubleFormant = formantFactor (s, doubleRatio);
    const float doubleTarget = wantSpectral ? juce::jlimit (0.0f, 1.0f, s.doubling) : 0.0f;
    const float bassTarget = wantSpectral ? juce::jlimit (0.0f, 1.0f, s.bass) : 0.0f;
    feedbackAmount.setTargetValue (wantSpectral ? maxFeedback * juce::jlimit (0.0f, 1.0f, s.feedback) : 0.0f);

    // Hauptstimme unverändert -> reine Verzögerung
    bool unity = std::abs (r - 1.0) < 1.0e-6;
    if (wantSpectral)
        unity = unity && spread < 1.0e-6 && std::abs (mainFormant - r) < 1.0e-6 && s.feedback <= 0.0f;

    shifted.setTargetValue (unity ? 0.0f : 1.0f);
    mix.setTargetValue (juce::jlimit (0.0f, 1.0f, s.mix));
    compensate = s.compensate;
    compensation.setTargetValue (compensate ? 1.0f : 0.0f);
    const float jitter = juce::jlimit (0.0f, 1.0f, s.jitter);
    const bool correlated = s.algorithm == 0;

    if (firstBlock)
    {
        grain = targetGrain;
        spectralActive = wantSpectral;
        engineFade.setCurrentAndTargetValue (1.0f);
        shifted.setCurrentAndTargetValue (shifted.getTargetValue());
        mix.setCurrentAndTargetValue (mix.getTargetValue());
        compensation.setCurrentAndTargetValue (compensation.getTargetValue());
        firstBlock = false;
    }
    if (wantSpectral != spectralActive)
        engineFade.setTargetValue (0.0f);

    const int n = buffer.getNumSamples();
    const int channels = juce::jmin (2, buffer.getNumChannels());
    constexpr double pi = juce::MathConstants<double>::pi;
    const double margin = (double) search;
    const int spectralDelay = spectralShifter.getLatency();

    for (int i = 0; i < n; ++i)
    {
        grain += (targetGrain - grain) * grainCoef;
        if (std::abs (targetGrain - grain) < 1.0e-3)
            grain = targetGrain;

        const float sh = shifted.getNextValue(), m = mix.getNextValue(), comp = compensation.getNextValue();
        const float fade = engineFade.getNextValue();

        float in[2] = { 0.0f, 0.0f };
        float monoIn = 0.0f;
        for (int ch = 0; ch < channels; ++ch)
        {
            in[ch] = buffer.getSample (ch, i);
            history[ch][(size_t) writePos] = in[ch];
            monoIn += in[ch];
        }
        mono[(size_t) writePos] = monoIn / (float) channels;

        float wet[2] = { 0.0f, 0.0f }, delayed[2] = { 0.0f, 0.0f };

        float bassOut[2] = { 0.0f, 0.0f };
        if (spectralActive)
        {
            // Feedback: begrenzter, hochpassgefilterter Ausgang des letzten Samples zurück in den Eingang
            const float fb = feedbackAmount.getNextValue();
            float io[2] = { in[0] + fb * feedbackSignal[0], in[1] + fb * feedbackSignal[1] };
            spectralShifter.processSample (io, r, mainFormant, spread, jitter);

            float loudest = 0.0f;
            for (int ch = 0; ch < channels; ++ch)
            {
                const float hp = feedbackHpCoef * (feedbackHpState[ch] + io[ch] - feedbackHpPrev[ch]);   // ~30 Hz, gegen Gleichanteil
                feedbackHpPrev[ch] = io[ch];
                feedbackHpState[ch] = hp;
                loudest = juce::jmax (loudest, std::abs (hp));
            }
            feedbackEnvelope = loudest > feedbackEnvelope ? loudest : feedbackEnvelope + (loudest - feedbackEnvelope) * feedbackRelease;
            const float limit = feedbackEnvelope > feedbackLimit ? feedbackLimit / feedbackEnvelope : 1.0f;
            for (int ch = 0; ch < channels; ++ch)
                feedbackSignal[ch] = fb > 0.0f ? feedbackHpState[ch] * limit : 0.0f;

            for (int ch = 0; ch < channels; ++ch)
            {
                delayed[ch] = read (history[ch], (double) spectralDelay);
                wet[ch] = delayed[ch] + sh * (io[ch] - delayed[ch]);
            }

            // Doppeln: zweite Stimme, leicht tiefer verstimmt, zum Stereo gegenläufig, verzögert
            if (doubler.advance (doubleTarget))
            {
                float d[2] = { in[0], in[1] };
                doubler.shifter.processSample (d, doubleRatio, doubleFormant, -spread, juce::jmax (jitter, 0.35f));
                const float lvl = doubler.level.getNextValue();
                for (int ch = 0; ch < channels; ++ch)
                {
                    doubleDelay[ch][(size_t) doublePos] = d[ch];
                    wet[ch] += 0.8f * lvl * doubleDelay[ch][(size_t) ((doublePos - doubleDelaySamples) & doubleMask)];
                }
            }

            // Bass: tiefpassgefiltertes Original eine Oktave unter das Verschobene
            if (bassVoice.advance (bassTarget))
            {
                float b[2] = { 0.0f, 0.0f };
                for (int ch = 0; ch < channels; ++ch)
                {
                    auto& z = lowpassState[ch];
                    const float x = in[ch];
                    const float y = lowpassB0 * x + z[0];
                    z[0] = lowpassB1 * x - lowpassA1 * y + z[1];
                    z[1] = lowpassB2 * x - lowpassA2 * y;
                    b[ch] = y;
                }
                bassVoice.shifter.processSample (b, 0.5 * r, 0.5 * r, 0.0, 0.0f);
                const float lvl = bassVoice.level.getNextValue();
                for (int ch = 0; ch < channels; ++ch)
                    bassOut[ch] = lvl * b[ch];
            }
        }
        else
        {
            double phaseB = phase + 0.5;
            phaseB -= std::floor (phaseB);

            // Leseköpfe wandern: Verzögerung ändert sich um (1 - Verhältnis) pro Sample -> Tonhöhe * Verhältnis
            if (sh > 0.0f)
            {
                const double step = (1.0 - r) / grain;
                const double newA = phase + step, newB = phaseB + step;
                const bool wrapA = newA < 0.0 || newA >= 1.0, wrapB = newB < 0.0 || newB >= 1.0;
                phase = newA - std::floor (newA);
                phaseB = newB - std::floor (newB);

                // Neustart (Fenster dort 0): Jitter versetzt die Stelle zufällig; "Korreliert" sucht dann die
                // Stelle, die am besten zum anderen, gerade lauten Lesekopf passt, "Grains" nimmt sie direkt
                auto restart = [&] (double ownPhase, double otherDelay)
                {
                    const double jit = (double) jitter * margin * (2.0 * random.nextDouble() - 1.0);
                    const double base = margin + ownPhase * grain + jit;
                    return correlated ? jit + bestDelay (base, otherDelay) : jit;
                };
                if (wrapA)
                    offsetA = restart (phase, margin + phaseB * grain + offsetB);
                if (wrapB)
                    offsetB = restart (phaseB, margin + phase * grain + offsetA);
            }
            else
            {
                phase = 0.5;   // ganz auf reine Verzögerung überblendet: Leseköpfe unhörbar zurücksetzen
                phaseB = 0.0;
                offsetA = offsetB = 0.0;
            }

            const double delayA = juce::jmax (0.0, margin + phase * grain + offsetA);
            const double delayB = juce::jmax (0.0, margin + phaseB * grain + offsetB);
            const float winA = (float) std::pow (std::sin (pi * phase), 2.0);
            const float winB = 1.0f - winA;   // sin² + cos² = 1
            const double centre = margin + 0.5 * grain;

            for (int ch = 0; ch < channels; ++ch)
            {
                delayed[ch] = read (history[ch], centre);
                wet[ch] = delayed[ch];
                if (sh > 0.0f)
                    wet[ch] = delayed[ch] + sh * (winA * read (history[ch], delayA) + winB * read (history[ch], delayB) - delayed[ch]);
            }
        }

        for (int ch = 0; ch < channels; ++ch)
        {
            // Original: mit Latenzausgleich zeitgleich mit dem Verschobenen, sonst sofort
            const float dry = comp >= 1.0f ? delayed[ch] : in[ch] + comp * (delayed[ch] - in[ch]);
            buffer.setSample (ch, i, fade * (dry + m * (wet[ch] - dry) + bassOut[ch]));
        }

        // Verfahren wechseln, sobald ganz ausgeblendet (Latenz ändert sich dabei)
        // (Spektral startet leer: erst einblenden, wenn es eine Latenz lang Signal bekommen hat - sonst setzt es hart ein)
        if (fade <= 0.0f && engineFade.getTargetValue() <= 0.0f)
        {
            if (spectralActive != wantSpectral)
            {
                spectralActive = wantSpectral;
                spectralShifter.reset();
                resetExtras();
                phase = 0.5;
                offsetA = offsetB = 0.0;
                warmUp = spectralActive ? spectralDelay : 0;
            }
            if (warmUp > 0)
                --warmUp;
            else
                engineFade.setTargetValue (1.0f);
        }

        writePos = (writePos + 1) & mask;
        doublePos = (doublePos + 1) & doubleMask;
    }
}
