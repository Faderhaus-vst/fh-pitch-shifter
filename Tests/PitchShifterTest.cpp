// Messprogramm für FH Pitch Shifter - läuft im Release-CI, Release nur wenn alles grün ist.
#include "PitchShifterDsp.h"
#include "PbTest.h"
#include <juce_dsp/juce_dsp.h>

using namespace pbtest;
using juce::String;

namespace
{
    constexpr double sr = 48000.0;
    constexpr int correlated = PitchShifterDsp::correlated, grains = PitchShifterDsp::grains, spectral = PitchShifterDsp::spectral;

    String algoName (int a) { return juce::StringArray { "Korreliert", "Grains", "Spektral" }[a]; }   // Anzeige im Messprotokoll

    void processRange (PitchShifterDsp& dsp, Buffer& b, int start, int length, const PitchShifterDsp::Settings& s)
    {
        for (int pos = start; pos < start + length; pos += 512)
        {
            Buffer view (b.getArrayOfWritePointers(), b.getNumChannels(), pos, juce::jmin (512, start + length - pos));
            dsp.process (view, s);
        }
    }

    PitchShifterDsp make (const PitchShifterDsp::Settings& s, int channels = 2)
    {
        PitchShifterDsp dsp;
        dsp.prepare (sr, 512, channels);
        dsp.setInitialGrain (s.grainMs);
        dsp.setInitialAlgorithm (s.algorithm);
        dsp.setInitialCompensation (s.compensate);
        return dsp;
    }

    void run (Buffer& x, const PitchShifterDsp::Settings& s)
    {
        auto dsp = make (s, x.getNumChannels());
        processRange (dsp, x, 0, x.getNumSamples(), s);
    }

    /** Frequenz aus Nulldurchgängen (mit Teil-Sample-Genauigkeit an erstem und letztem). */
    double frequency (const Buffer& b, int start, int length)
    {
        int first = -1, count = 0;
        double firstPos = 0.0, lastPos = 0.0;
        for (int i = start + 1; i < start + length; ++i)
        {
            const float a = b.getSample (0, i - 1), c = b.getSample (0, i);
            if (a < 0.0f && c >= 0.0f)
            {
                const double pos = (i - 1) + a / (a - c);
                if (first < 0) { first = i; firstPos = pos; }
                lastPos = pos;
                ++count;
            }
        }
        return count > 1 ? (count - 1) * sr / (lastPos - firstPos) : 0.0;
    }

    double shiftedFrequency (int algorithm, double hz, float semitones, float cents)
    {
        PitchShifterDsp::Settings s;
        s.semitones = semitones;
        s.cents = cents;
        s.algorithm = algorithm;
        auto x = sine (hz, 3.0, sr, 0.5f);
        run (x, s);
        // Grain-Überblendung erzeugt leichte Schwebungen: über 2 s mitteln
        return frequency (x, 48000, 96000);
    }

    //--- Artefakt-Messung ---------------------------------------------------------------
    constexpr int fftOrder = 15, fftSize = 1 << fftOrder;   // 0,68 s, 1,46 Hz pro Bin
    constexpr double binHz = sr / fftSize;

    /** Leistungsspektrum mit Blackman-Harris-Fenster (Nebenkeulen -92 dB), Kanal 0 ab 'start'. */
    std::vector<double> powerSpectrum (const Buffer& b, int start)
    {
        juce::dsp::FFT fft (fftOrder);
        std::vector<float> data ((size_t) fftSize * 2, 0.0f);
        for (int n = 0; n < fftSize; ++n)
        {
            const double t = juce::MathConstants<double>::twoPi * n / fftSize;
            const double w = 0.35875 - 0.48829 * std::cos (t) + 0.14128 * std::cos (2 * t) - 0.01168 * std::cos (3 * t);
            data[(size_t) n] = (float) w * b.getSample (0, start + n);
        }
        fft.performRealOnlyForwardTransform (data.data(), true);
        std::vector<double> p ((size_t) fftSize / 2 + 1);
        for (size_t k = 0; k < p.size(); ++k)
            p[k] = (double) data[2 * k] * data[2 * k] + (double) data[2 * k + 1] * data[2 * k + 1];
        return p;
    }

    /** Störabstand in dB: Leistung in ±'width' Bins um die Zielfrequenzen gegen alles andere zwischen lo und hi Hz. */
    double snrDb (const std::vector<double>& p, const std::vector<double>& targets, double loHz = 20.0, double hiHz = 20000.0, int width = 8)
    {
        std::vector<bool> isSignal (p.size(), false);
        for (double t : targets)
        {
            const int c = juce::roundToInt (t / binHz);
            for (int k = juce::jmax (0, c - width); k <= juce::jmin ((int) p.size() - 1, c + width); ++k)
                isSignal[(size_t) k] = true;
        }
        double sig = 1.0e-30, noise = 1.0e-30;
        for (size_t k = 0; k < p.size(); ++k)
        {
            const double hz = (double) k * binHz;
            if (isSignal[k])
                sig += p[k];
            else if (hz >= loHz && hz <= hiHz)
                noise += p[k];
        }
        return 10.0 * std::log10 (sig / noise);
    }

    /** Synthetischer Vokal "a" (Grundton f0, Formanten 700/1220/2600 Hz), optional mit Silben-Hüllkurve (4 Hz). */
    Buffer vowel (double f0, double seconds, bool syllables)
    {
        auto b = silence (seconds, sr);
        juce::Random rng (7);
        const double formants[3][2] = { { 700.0, 110.0 }, { 1220.0, 120.0 }, { 2600.0, 160.0 } };
        for (int k = 1; k * f0 < 9000.0; ++k)
        {
            const double f = k * f0;
            double a = 0.0;
            for (auto& fm : formants)
                a += 1.0 / (1.0 + std::pow ((f - fm[0]) / fm[1], 2.0));
            a = 0.05 * (a + 0.03) / std::sqrt ((double) k);
            const double ph = rng.nextDouble() * juce::MathConstants<double>::twoPi;
            for (int i = 0; i < b.getNumSamples(); ++i)
                b.addSample (0, i, (float) (a * std::sin (juce::MathConstants<double>::twoPi * f * i / sr + ph)));
        }
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            float v = b.getSample (0, i);
            if (syllables)
                v *= (float) (0.55 - 0.45 * std::cos (juce::MathConstants<double>::twoPi * 4.0 * i / sr));
            b.setSample (0, i, v);
            b.setSample (1, i, v);
        }
        return b;
    }

    PitchShifterDsp::Settings shiftSettings (int algorithm, float semitones)
    {
        PitchShifterDsp::Settings s;
        s.algorithm = algorithm;
        s.semitones = semitones;
        return s;
    }

    constexpr int analysisStart = 72000;   // 1,5 s: Latenz und Einschwingen vorbei

    double sineSnr (int algorithm, double hz, float semitones)
    {
        auto x = sine (hz, 2.5, sr, 0.5f);
        run (x, shiftSettings (algorithm, semitones));
        return snrDb (powerSpectrum (x, analysisStart), { hz * std::pow (2.0, semitones / 12.0) });
    }

    double vowelSnr (int algorithm, double f0, float semitones, bool syllables)
    {
        auto x = vowel (f0, 2.5, syllables);
        run (x, shiftSettings (algorithm, semitones));
        const double target = f0 * std::pow (2.0, semitones / 12.0);
        std::vector<double> harmonics;
        for (int k = 1; k * target < 20000.0; ++k)
            harmonics.push_back (k * target);
        return snrDb (powerSpectrum (x, analysisStart), harmonics, 40.0, 12000.0);
    }

    /** Körnung: Schwankung der Amplitude eines verschobenen Sinus über 1 s, max - min in dB. Amplitude per
        Quadratur-Demodulation auf der Zielfrequenz mit 10-ms-Hann-Fenster, alle 2,5 ms. */
    double rippleDb (int algorithm, float semitones)
    {
        auto x = sine (440.0, 2.5, sr, 0.5f);
        run (x, shiftSettings (algorithm, semitones));
        const double w = juce::MathConstants<double>::twoPi * 440.0 * std::pow (2.0, semitones / 12.0) / sr;
        const int len = 480;
        double lo = 1.0e9, hi = 0.0;
        for (int pos = analysisStart; pos + len <= analysisStart + 48000; pos += 120)
        {
            double re = 0.0, im = 0.0, wsum = 0.0;
            for (int n = 0; n < len; ++n)
            {
                const double win = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * (n + 0.5) / len);
                const double v = x.getSample (0, pos + n) * win;
                re += v * std::cos (w * (pos + n));
                im -= v * std::sin (w * (pos + n));
                wsum += win;
            }
            const double a = 2.0 * std::sqrt (re * re + im * im) / wsum;
            lo = juce::jmin (lo, a);
            hi = juce::jmax (hi, a);
        }
        return 20.0 * std::log10 (hi / juce::jmax (lo, 1.0e-9));
    }

    /** Vorecho/Verschmieren eines Klicks: Anteil der Energie, die mehr als 3 ms vor dem Klick-Maximum ankommt (dB). */
    double preEchoDb (int algorithm, float semitones)
    {
        auto x = silence (1.0, sr);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 48; ++i)   // kurzer Klick (1 ms, abklingend)
                x.setSample (ch, 24000 + i, (float) std::exp (-i / 8.0) * (i % 2 == 0 ? 1.0f : -1.0f));
        run (x, shiftSettings (algorithm, semitones));
        const int at = indexOfPeak (x);
        double before = 1.0e-30, total = 1.0e-30;
        for (int i = 0; i < x.getNumSamples(); ++i)
        {
            const double e = (double) x.getSample (0, i) * x.getSample (0, i);
            total += e;
            before += i < at - 144 ? e : 0.0;
        }
        return 10.0 * std::log10 (before / total);
    }

    /** Schwerpunkt der Harmonischen-Beträge (Hz) - zeigt, wo die Formanten liegen. */
    double centroidHz (const Buffer& b, double f0)
    {
        const auto p = powerSpectrum (b, analysisStart);
        double num = 0.0, den = 1.0e-30;
        for (int k = 1; k * f0 < 9000.0; ++k)
        {
            const int c = juce::roundToInt (k * f0 / binHz);
            double e = 0.0;
            for (int j = c - 6; j <= c + 6; ++j)
                e += p[(size_t) j];
            num += k * f0 * std::sqrt (e);
            den += std::sqrt (e);
        }
        return num / den;
    }
}

int main()
{
    Report r ("FH Pitch Shifter");

    // Leseköpfe: Latenz = halbe Grain-Länge + Suche; bei 0 Halbtönen genau das Original, um die Latenz verzögert
    for (int algorithm : { correlated, spectral })
    {
        PitchShifterDsp::Settings s;
        s.algorithm = algorithm;
        s.grainMs = 40.0f;
        auto dsp = make (s);
        auto x = impulse (12000, 1000);
        processRange (dsp, x, 0, x.getNumSamples(), s);
        const int latency = dsp.getLatencySamples();
        const int expected = algorithm == spectral ? 4096 : 1344;
        r.check (latency == expected, algoName (algorithm) + ": gemeldete Latenz " + String (latency) + " Samples (soll " + String (expected) + ")");
        r.check (indexOfPeak (x) == 1000 + latency && near (x.getSample (0, 1000 + latency), 1.0f, 1.0e-6f)
                     && peak (x, 1000 + latency + 1) < 1.0e-6f,
                 algoName (algorithm) + ", 0 Halbtöne: Impuls genau um die Latenz verzögert, sonst unverändert");
    }

    // Spektral, Verhältnis 1 (ohne Abkürzung über die Verzögerung): Analyse + Synthese geben das Original zurück
    {
        SpectralShifter shifter;
        shifter.prepare (sr, 2);
        auto x = noise (1.0, sr, 0.5f);
        const auto in = x;
        double err = 0.0, ref = 1.0e-30;
        const int lat = shifter.getLatency();
        for (int i = 0; i < x.getNumSamples(); ++i)
        {
            float io[2] = { x.getSample (0, i), x.getSample (1, i) };
            shifter.processSample (io, 1.0, 1.0, 0.0, 0.0f);
            if (i >= lat + 4096)
                for (int ch = 0; ch < 2; ++ch)
                {
                    const double d = io[ch] - in.getSample (ch, i - lat);
                    err += d * d;
                    ref += (double) in.getSample (ch, i - lat) * in.getSample (ch, i - lat);
                }
        }
        const double db = 10.0 * std::log10 (err / ref + 1.0e-30);
        r.check (db < -80.0, "Spektral, Verhältnis 1: Rekonstruktionsfehler " + fmt ((float) db, 1) + " dB (Fenster und FFT-Skalierung stimmen)");
    }

    // Tonhöhe: +12, -7, +7 Halbtöne und +50 Cent
    for (int algorithm : { correlated, spectral })
        for (auto [semi, cents] : { std::pair { 12.0f, 0.0f }, std::pair { -7.0f, 0.0f }, std::pair { 7.0f, 0.0f }, std::pair { 0.0f, 50.0f }, std::pair { 0.0f, 8.0f } })
        {
            const double expected = 440.0 * std::pow (2.0, (semi + cents / 100.0) / 12.0);
            const double measured = shiftedFrequency (algorithm, 440.0, semi, cents);
            const double centsOff = 1200.0 * std::log2 (measured / expected);
            r.check (std::abs (centsOff) < (algorithm == spectral ? 0.5 : 3.0),
                     algoName (algorithm) + ", " + String (semi, 0) + " Halbtöne " + String (cents, 0) + " Cent: 440 Hz -> " + String (measured, 2)
                         + " Hz (soll " + String (expected, 2) + ", Abweichung " + String (centsOff, 2) + " Cent)");
        }

    // +12: Grundton verschwindet (Oktave darüber dominiert)
    for (int algorithm : { correlated, spectral })
    {
        auto x = sine (440.0, 2.0, sr, 0.5f);
        run (x, shiftSettings (algorithm, 12.0f));
        const float octave = toDb (magnitudeAt (x, 880.0, sr, 0, 24000, 48000)), base = toDb (magnitudeAt (x, 440.0, sr, 0, 24000, 48000));
        r.check (octave - base > 30.0f, algoName (algorithm) + ", +12: 880 Hz " + fmt (octave - base, 1) + " dB über 440 Hz");
    }

    // Pegel bleibt ungefähr gleich (Rauschen, +5 / -12 Halbtöne)
    for (int algorithm : { correlated, grains, spectral })
        for (float semi : { 5.0f, -12.0f })
        {
            auto x = noise (2.0, sr, 0.25f);
            const auto in = x;
            run (x, shiftSettings (algorithm, semi));
            const float level = rmsDb (x, 24000, 48000) - rmsDb (in, 24000, 48000);
            r.check (level > -3.0f && level < 1.0f, algoName (algorithm) + ", Rauschen " + String (semi, 0) + " Halbtöne: Pegel " + fmt (level, 2) + " dB zum Original");
        }

    // Mix 0: Original um die Latenz verzögert (gleich mit dem Bypass des Rahmens)
    for (int algorithm : { correlated, spectral })
    {
        PitchShifterDsp::Settings s = shiftSettings (algorithm, 7.0f);
        s.mix = 0.0f;
        auto dsp = make (s);
        auto x = impulse (8000, 100);
        processRange (dsp, x, 0, x.getNumSamples(), s);
        r.check (indexOfPeak (x) == 100 + dsp.getLatencySamples() && near (peak (x), 1.0f, 1.0e-6f),
                 algoName (algorithm) + ", Mix 0 %: Original um genau die Latenz verzögert");
    }

    // Tonhöhe beim Spielen ändern (auch zurück auf 0): kein Knackser
    for (int algorithm : { correlated, spectral })
    {
        PitchShifterDsp::Settings s;
        s.algorithm = algorithm;
        auto dsp = make (s);
        auto x = sine (220.0, 3.0, sr, 0.5f);
        processRange (dsp, x, 0, 24000, s);
        s.semitones = 5.0f;
        processRange (dsp, x, 24000, 48000, s);
        s.semitones = -3.0f;
        s.grainMs = 70.0f;
        processRange (dsp, x, 72000, 36000, s);
        s.semitones = 0.0f;
        processRange (dsp, x, 108000, x.getNumSamples() - 108000, s);
        const float step = maxStep (x), natural = 0.5f * juce::MathConstants<float>::twoPi * 220.0f * 1.335f / (float) sr;
        r.check (step < natural * 1.5f, algoName (algorithm) + ": Tonhöhe/Grain beim Spielen ändern: kein Knackser (größter Schritt " + fmt (step, 4) + ")");
        if (algorithm == correlated)
            r.check (dsp.getLatencySamples() == 2064, "Grain 70 ms: Latenz " + String (dsp.getLatencySamples()) + " Samples (43 ms)");
    }

    // Verfahren beim Spielen wechseln (andere Latenz): kurz über Stille, kein Knackser, Latenz folgt
    {
        PitchShifterDsp::Settings s = shiftSettings (correlated, 4.0f);
        auto dsp = make (s);
        auto x = sine (220.0, 2.0, sr, 0.5f);
        processRange (dsp, x, 0, 32768, s);
        const int before = dsp.getLatencySamples();
        s.algorithm = spectral;
        processRange (dsp, x, 32768, 32768, s);
        const int after = dsp.getLatencySamples();
        s.algorithm = grains;
        processRange (dsp, x, 65536, x.getNumSamples() - 65536, s);
        const float step = maxStep (x), natural = 0.5f * juce::MathConstants<float>::twoPi * 220.0f * 1.26f / (float) sr;
        r.check (before == 960 && after == 4096 && dsp.getLatencySamples() == 960 && step < natural * 1.5f,
                 "Verfahren wechseln: Latenz " + String (before) + " -> " + String (after) + " -> " + String (dsp.getLatencySamples())
                     + ", größter Schritt " + fmt (step, 4));
    }

    // Mono, laut, Stille
    for (int algorithm : { correlated, spectral })
    {
        auto m = noise (1.0, sr, 1.0f, 1);
        run (m, shiftSettings (algorithm, -12.0f));
        r.check (allFinite (m) && peak (m) <= 2.5f, algoName (algorithm) + ", Mono, lautes Rauschen: gültige Werte (Spitze " + fmt (peak (m), 2) + ")");

        auto quiet = silence (1.0, sr);
        run (quiet, shiftSettings (algorithm, -12.0f));
        r.check (peak (quiet) < 1.0e-6f, algoName (algorithm) + ": Stille bleibt still");
    }

    // Jitter: Tonhöhe stimmt weiter (im Mittel), Pegel bleibt
    for (auto [algorithm, jitter] : { std::pair { grains, 0.0f }, std::pair { correlated, 1.0f }, std::pair { grains, 1.0f }, std::pair { spectral, 1.0f } })
    {
        PitchShifterDsp::Settings s = shiftSettings (algorithm, 7.0f);
        s.jitter = jitter;
        auto x = sine (440.0, 2.0, sr, 0.5f);
        run (x, s);
        const double expected = 440.0 * std::pow (2.0, 7.0 / 12.0);
        const float target = magnitudeAt (x, expected, sr, 0, 24000, 48000), original = magnitudeAt (x, 440.0, sr, 0, 24000, 48000);
        const String name = algoName (algorithm) + ", Jitter " + String (juce::roundToInt (jitter * 100)) + " %";
        r.check (toDb (target / juce::jmax (original, 1.0e-9f)) > 20.0f, name + ": +7 Halbtöne, Zielton " + fmt (toDb (target / 0.5f), 1) + " dB");

        auto n = noise (2.0, sr, 0.25f);
        const auto in = n;
        run (n, s);
        const float level = rmsDb (n, 24000, 48000) - rmsDb (in, 24000, 48000);
        r.check (std::abs (level) < 3.0f, name + ": Pegel bei Rauschen " + fmt (level, 2) + " dB");
    }

    // Latenzausgleich aus: gemeldete Latenz 0, Original (Mix 0) unverzögert; Umschalten ohne Knackser
    for (int algorithm : { correlated, spectral })
    {
        PitchShifterDsp::Settings s = shiftSettings (algorithm, 0.0f);
        s.compensate = false;
        s.mix = 0.0f;
        auto x = impulse (8000, 100);
        auto dsp = make (s);
        processRange (dsp, x, 0, x.getNumSamples(), s);
        r.check (dsp.getLatencySamples() == 0 && indexOfPeak (x) == 100, algoName (algorithm) + ", Latenzausgleich aus: Latenz " + String (dsp.getLatencySamples())
                                                                          + ", Original bei Sample " + String (indexOfPeak (x)));

        PitchShifterDsp::Settings t = shiftSettings (algorithm, 3.0f);
        t.mix = 0.5f;
        auto dsp2 = make (t);
        auto y = sine (220.0, 2.0, sr, 0.5f);
        processRange (dsp2, y, 0, 48000, t);
        const int on = dsp2.getLatencySamples();
        t.compensate = false;
        processRange (dsp2, y, 48000, 48000, t);
        const float step = maxStep (y, 0), natural = 0.5f * juce::MathConstants<float>::twoPi * 220.0f / (float) sr;
        r.check (on == (algorithm == spectral ? 4096 : 960) && dsp2.getLatencySamples() == 0 && step < natural * 3.0f,
                 algoName (algorithm) + ", Latenzausgleich an -> aus: Latenz " + String (on) + " -> " + String (dsp2.getLatencySamples()) + ", größter Schritt " + fmt (step, 4));
    }

    // Formanterhalt: Klangfarbe (Schwerpunkt der Harmonischen) bleibt beim Vokal stehen, ohne wandert sie mit
    {
        const double f0 = 140.0, semi = 7.0, ratio = std::pow (2.0, semi / 12.0);
        auto in = vowel (f0, 2.5, false);
        const double original = centroidHz (in, f0);
        auto plain = in, kept = in;
        run (plain, shiftSettings (spectral, (float) semi));
        auto s = shiftSettings (spectral, (float) semi);
        s.formants = true;
        run (kept, s);
        const double cPlain = centroidHz (plain, f0 * ratio), cKept = centroidHz (kept, f0 * ratio);
        const double octPlain = std::log2 (cPlain / original), octKept = std::log2 (cKept / original);
        r.check (octPlain > 0.4 && std::abs (octKept) < 0.15,
                 "Formanterhalt, +7 Halbtöne: Schwerpunkt " + String (original, 0) + " Hz -> ohne " + String (cPlain, 0) + " Hz, mit "
                     + String (cKept, 0) + " Hz");
        const double snrKept = snrDb (powerSpectrum (kept, analysisStart), [&] { std::vector<double> h; for (int k = 1; k * f0 * ratio < 20000.0; ++k) h.push_back (k * f0 * ratio); return h; }(), 40.0, 12000.0);
        r.check (snrKept > 35.0, "Formanterhalt, +7 Halbtöne: harmonischer Störabstand " + fmt ((float) snrKept, 1) + " dB");
    }

    //--- Extras (Spektral) ---------------------------------------------------------------
    // Formant-Verschiebung ändert die Tonhöhe nicht
    for (auto [semi, shift] : { std::pair { 0.0f, 5.0f }, std::pair { 0.0f, -5.0f }, std::pair { 7.0f, 3.0f }, std::pair { -5.0f, -4.0f } })
    {
        auto s = shiftSettings (spectral, semi);
        s.formantShift = shift;
        auto x = sine (440.0, 3.0, sr, 0.5f);
        run (x, s);
        const double expected = 440.0 * std::pow (2.0, semi / 12.0), measured = frequency (x, 48000, 96000);
        const double off = 1200.0 * std::log2 (measured / expected);
        r.check (std::abs (off) < 0.5, "Formant " + String (shift, 0) + " HT bei " + String (semi, 0) + " HT: Tonhöhe " + String (measured, 2)
                                          + " Hz (soll " + String (expected, 2) + ", Abweichung " + String (off, 2) + " Cent)");
    }
    {
        const double f0 = 140.0;
        auto in = vowel (f0, 2.5, false);
        auto x = in;
        auto s = shiftSettings (spectral, 0.0f);
        s.formantShift = 5.0f;
        run (x, s);
        std::vector<double> harmonics;
        for (int k = 1; k * f0 < 20000.0; ++k)
            harmonics.push_back (k * f0);
        const double snr = snrDb (powerSpectrum (x, analysisStart), harmonics, 40.0, 12000.0);
        const double moved = std::log2 (centroidHz (x, f0) / centroidHz (in, f0));
        r.check (snr > 50.0 && moved > 0.2, "Formant +5 HT, Vokal: Harmonische bleiben (Störabstand " + fmt ((float) snr, 1)
                                                + " dB), Klangfarbe wandert " + fmt ((float) (moved * 12.0), 1) + " HT nach oben");
    }

    // Stereo: L tiefer, R höher verstimmt
    {
        auto s = shiftSettings (spectral, 0.0f);
        s.stereo = 1.0f;
        auto x = sine (440.0, 3.0, sr, 0.5f);
        run (x, s);
        Buffer right (x.getArrayOfWritePointers() + 1, 1, x.getNumSamples());
        const double l = 1200.0 * std::log2 (frequency (x, 48000, 96000) / 440.0), rr = 1200.0 * std::log2 (frequency (right, 48000, 96000) / 440.0);
        r.check (std::abs (l + PitchShifterDsp::stereoMaxCents) < 1.0 && std::abs (rr - PitchShifterDsp::stereoMaxCents) < 1.0,
                 "Stereo 100 %: L " + String (l, 1) + " Cent, R " + String (rr, 1) + " Cent (soll ±" + String (PitchShifterDsp::stereoMaxCents, 0) + ")");
    }

    // Doppeln: zweite Stimme kommt 22 ms nach der ersten
    {
        auto s = shiftSettings (spectral, 0.0f);
        s.doubling = 1.0f;
        auto x = silence (1.0, sr);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 48; ++i)
                x.setSample (ch, 24000 + i, (float) std::exp (-i / 8.0) * (i % 2 == 0 ? 1.0f : -1.0f));
        run (x, s);
        const int main = 24000 + 4096, second = main + juce::roundToInt (PitchShifterDsp::doubleDelayMs * sr / 1000.0);
        const float a = rms (x, main - 100, 400), b = rms (x, second - 100, 400), between = rms (x, main + 400, second - main - 600);
        r.check (toDb (b / a) > -12.0f && toDb (between / b) < -15.0f,
                 "Doppeln 100 %: zweite Stimme nach 22 ms, " + fmt (toDb (b / a), 1) + " dB zur ersten, dazwischen " + fmt (toDb (between / b), 1) + " dB");
    }

    // Bass: Oktave tiefer, unabhängig von Mix (Mix 0 = Original bleibt voll)
    {
        auto s = shiftSettings (spectral, 0.0f);
        s.bass = 1.0f;
        s.mix = 0.0f;
        auto x = sine (200.0, 2.5, sr, 0.5f);
        run (x, s);
        const float sub = magnitudeAt (x, 100.0, sr, 0, analysisStart, 32768), original = magnitudeAt (x, 200.0, sr, 0, analysisStart, 32768);
        r.check (sub > 0.2f && near (original, 0.5f, 0.05f), "Bass 100 %, Mix 0 %: 100 Hz " + fmt (toDb (sub / 0.5f), 1) + " dB, Original 200 Hz "
                                                               + fmt (toDb (original / 0.5f), 1) + " dB");
    }

    // Feedback: nach dem Ende des Tons läuft die Schleife weiter und steigt (220 -> 440 -> 880 Hz), bleibt begrenzt
    {
        auto s = shiftSettings (spectral, 12.0f);
        s.feedback = 0.8f;
        auto x = sine (220.0, 3.0, sr, 0.5f);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 24000; i < x.getNumSamples(); ++i)
                x.setSample (ch, i, 0.0f);
        run (x, s);
        const float later = rms (x, 48000, 24000), second = magnitudeAt (x, 880.0, sr, 0, 24000 + 4096, 24000);
        r.check (allFinite (x) && peak (x) < 1.5f && later > 1.0e-3f && second > 0.01f,
                 "Feedback 80 %, +12: nach dem Ton noch " + fmt (toDb (later / 0.354f), 1) + " dB, zweiter Durchlauf 880 Hz "
                     + fmt (toDb (second / 0.5f), 1) + " dB, Spitze " + fmt (peak (x), 2));

        auto loud = noise (3.0, sr, 1.0f);
        auto t = shiftSettings (spectral, 5.0f);
        t.feedback = 1.0f;
        t.doubling = 1.0f;
        t.bass = 1.0f;
        t.stereo = 1.0f;
        run (loud, t);
        r.check (allFinite (loud) && peak (loud) < 4.0f, "Alle Extras voll, lautes Rauschen: gültige Werte (Spitze " + fmt (peak (loud), 2) + ")");

        auto quiet = silence (2.0, sr);
        run (quiet, t);
        r.check (peak (quiet) < 1.0e-6f, "Alle Extras voll: Stille bleibt still");
    }

    //--- Sauberkeit: Störabstand, Körnung, Vorecho (Spektral muss deutlich sauberer sein als die Leseköpfe) ------
    std::printf ("\n  Messwerte (Korreliert / Grains / Spektral):\n");
    {
        std::printf ("    Referenz 0 HT: Vokal %.1f dB, Vokal (Silben) %.1f dB\n", vowelSnr (spectral, 110.0, 0.0f, false), vowelSnr (spectral, 110.0, 0.0f, true));
        double worstSine[3] = { 1.0e9, 1.0e9, 1.0e9 };
        for (double hz : { 110.0, 440.0, 1500.0 })
            for (float semi : { -12.0f, -7.0f, -1.0f, 1.0f, 5.0f, 12.0f })
            {
                double v[3];
                for (int a = 0; a < 3; ++a)
                {
                    v[a] = sineSnr (a, hz, semi);
                    worstSine[a] = juce::jmin (worstSine[a], v[a]);
                }
                std::printf ("    Sinus %6.0f Hz %+4.0f HT: SNR %6.1f / %6.1f / %6.1f dB\n", hz, semi, v[0], v[1], v[2]);
            }
        r.check (worstSine[spectral] > 70.0 && worstSine[spectral] > worstSine[correlated] + 15.0,
                 "Sauberkeit Sinus (110/440/1500 Hz, ±1..±12 HT): schlechtester SNR Spektral " + fmt ((float) worstSine[spectral], 1)
                     + " dB (Korreliert " + fmt ((float) worstSine[correlated], 1) + ", Grains " + fmt ((float) worstSine[grains], 1) + ")");

        for (bool syllables : { false, true })
        {
            double worst[3] = { 1.0e9, 1.0e9, 1.0e9 };
            for (double f0 : { 110.0, 220.0 })
                for (float semi : { -12.0f, -5.0f, 3.0f, 7.0f, 12.0f })
                {
                    double v[3];
                    for (int a = 0; a < 3; ++a)
                    {
                        v[a] = vowelSnr (a, f0, semi, syllables);
                        worst[a] = juce::jmin (worst[a], v[a]);
                    }
                    std::printf ("    Vokal%s f0 %3.0f Hz %+4.0f HT: SNR %6.1f / %6.1f / %6.1f dB\n", syllables ? " (Silben)" : "", f0, semi, v[0], v[1], v[2]);
                }
            r.check (worst[spectral] > (syllables ? 45.0 : 65.0) && worst[spectral] > worst[correlated] + 20.0,
                     String ("Sauberkeit Vokal") + (syllables ? " mit Silben" : "") + ": schlechtester harmonischer SNR Spektral "
                         + fmt ((float) worst[spectral], 1) + " dB (Korreliert " + fmt ((float) worst[correlated], 1) + ", Grains " + fmt ((float) worst[grains], 1) + ")");
        }

        // Akkord (A-Dur, 4 Töne): mehrere Töne zugleich - hier kann die Korrelationssuche nicht einrasten
        {
            const double notes[] = { 220.0, 277.18, 329.63, 440.0 };
            double worst[3] = { 1.0e9, 1.0e9, 1.0e9 };
            for (float semi : { -12.0f, -7.0f, -3.0f, 4.0f, 7.0f, 12.0f })
            {
                double v[3];
                const double ratio = std::pow (2.0, semi / 12.0);
                for (int a = 0; a < 3; ++a)
                {
                    auto x = silence (2.5, sr);
                    for (int ch = 0; ch < 2; ++ch)
                        for (int i = 0; i < x.getNumSamples(); ++i)
                        {
                            float sum = 0.0f;
                            for (double hz : notes)
                                sum += 0.12f * (float) std::sin (juce::MathConstants<double>::twoPi * hz * i / sr + hz);
                            x.setSample (ch, i, sum);
                        }
                    run (x, shiftSettings (a, semi));
                    std::vector<double> targets;
                    for (double hz : notes)
                        targets.push_back (hz * ratio);
                    v[a] = snrDb (powerSpectrum (x, analysisStart), targets);
                    worst[a] = juce::jmin (worst[a], v[a]);
                }
                std::printf ("    Akkord %+4.0f HT: SNR %6.1f / %6.1f / %6.1f dB\n", semi, v[0], v[1], v[2]);
            }
            r.check (worst[spectral] > 50.0 && worst[spectral] > worst[correlated] + 20.0,
                     "Sauberkeit Akkord (A-Dur, ±3..±12 HT): schlechtester SNR Spektral " + fmt ((float) worst[spectral], 1) + " dB (Korreliert "
                         + fmt ((float) worst[correlated], 1) + ", Grains " + fmt ((float) worst[grains], 1) + ")");
        }

        double worstRipple[3] = { 0.0, 0.0, 0.0 };
        for (float semi : { -12.0f, -5.0f, 7.0f, 12.0f })
            for (int a = 0; a < 3; ++a)
                worstRipple[a] = juce::jmax (worstRipple[a], rippleDb (a, semi));
        r.check (worstRipple[spectral] < 0.5,
                 "Körnung (Pegelschwankung Sinus 440 Hz, 10-ms-Fenster): Spektral " + fmt ((float) worstRipple[spectral], 2) + " dB (Korreliert "
                     + fmt ((float) worstRipple[correlated], 2) + ", Grains " + fmt ((float) worstRipple[grains], 2) + ")");

        double worstEcho[3] = { -200.0, -200.0, -200.0 };
        for (float semi : { -12.0f, 7.0f, 12.0f })
            for (int a = 0; a < 3; ++a)
                worstEcho[a] = juce::jmax (worstEcho[a], preEchoDb (a, semi));
        r.check (worstEcho[spectral] < -20.0,
                 "Transienten (Klick): Energie vor dem Anschlag Spektral " + fmt ((float) worstEcho[spectral], 1) + " dB (Korreliert "
                     + fmt ((float) worstEcho[correlated], 1) + ", Grains " + fmt ((float) worstEcho[grains], 1) + ")");
    }

    return r.finish();
}
