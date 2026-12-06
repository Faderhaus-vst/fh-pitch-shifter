#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <complex>
#include <vector>

/** Spektraler Pitch-Shift (Phase-Vocoder nach Laroche/Dolson): Kurzzeitspektrum mit 8-facher Überlappung,
    Spitzen suchen, jedes Spitzen-Gebiet als Ganzes auf die Zielfrequenz schieben und um die passende Phase
    drehen (Phase-Locking: die Phasen innerhalb eines Gebiets bleiben untereinander unverändert - kein
    "phasiges" Verschmieren). Gemeinsame Analyse für beide Kanäle, damit das Stereobild stehen bleibt.
    Transienten: steigt das Spektrum plötzlich breitbandig an, werden die Phasen zurückgesetzt (Anschläge bleiben
    knackig). Formanten: Hüllkurve über die Spitzen (geglättet per Cepstrum), nach dem Schieben um einen frei
    wählbaren Faktor gestreckt wieder aufgeprägt - stehen lassen (Faktor 1) oder unabhängig verschieben.
    Stereo: L und R mit leicht unterschiedlichem Verhältnis (± spreadCents), gemeinsame Analyse.
    Latenz = FFT-Länge (fest, 4096 Samples bei 44,1/48 kHz). */
class SpectralShifter
{
public:
    void prepare (double sampleRate, int numChannels);
    void reset();

    /** Ein Sample pro Kanal rein (io[0..Kanäle)), verschobenes Sample (um getLatency() verzögert) raus.
        formantFactor: Zielstreckung der Hüllkurve (1 = Formanten bleiben, = ratio: wandern mit). */
    void processSample (float* io, double ratio, double formantFactor, double spreadCents, float jitter);

    int getLatency() const noexcept { return size; }
    static int sizeFor (double sampleRate) { return sampleRate > 66000.0 ? 8192 : 4096; }

private:
    void processFrame (double ratio, double formantFactor, double spreadCents, float jitter);
    void spectralEnvelope (const std::vector<float>& magnitude, std::vector<float>& logEnvelope);

    using Complex = std::complex<float>;
    std::unique_ptr<juce::dsp::FFT> fft;
    int size = 4096, hop = 512, bins = 2049, channels = 2;
    double sampleRate = 48000.0;
    int fill = 0;   // neue Samples seit dem letzten Rahmen
    std::vector<float> window;
    std::vector<float> input[2], accum[2], output[2], work;
    std::vector<Complex> spectrum[2], previous[2], shifted[2], cepstrumWork, cepstrumOut;   // JUCE-FFT nicht an Ort und Stelle
    std::vector<float> magnitude, previousMagnitude, logEnvelope, theta[2], previousTheta[2];
    std::vector<int> peaks, hull, previousShift[2], currentShift[2];
    std::vector<float> old[2];   // Original, zeitgleich mit 'output' (für den Pegelausgleich)
    int holdOff = 0;
    double frameEnergyRatio = 1.0, inPower = 0.0, outPower = 0.0, levelGain = 1.0, powerCoef = 0.0, gainCoef = 0.0;
    bool unityRatio = true;
    juce::Random random { 0x5eed };
    double drift = 0.0, driftTarget = 0.0;   // Jitter: langsame Zufallsverstimmung in Cent
    int driftFrames = 0;
};

/** DSP von FH Pitch Shifter: verschiebt die Tonhöhe ohne das Tempo zu ändern.
    - "Spektral" (Standard): Phase-Vocoder mit Phase-Locking (SpectralShifter) - sauber, ohne Körnung.
    - "Korreliert" / "Grains": zwei wandernde Leseköpfe, gegenläufig überblendet. "Korreliert" sucht beim Neustart
      eines Lesekopfs die Stelle, die am besten zum anderen passt. Latenz = halbe Grain-Länge + Suchfenster.
    Der trockene Anteil wird gleich verzögert. Bei 0 Halbtönen / 0 Cent: reine Verzögerung.
    Wechsel zwischen Spektral und den Leseköpfen (andere Latenz) blendet kurz über Stille.
    Extras (nur Spektral): Formant-Verschiebung, Doppeln (zweite Stimme, verstimmt und verzögert), Stereo
    (L/R leicht verschieden verstimmt), Bass (Oktave unter dem Verschobenen, eigener Pegel neben Mix) und
    Feedback (Ausgang zurück in den Eingang, begrenzt: endlos steigend bzw. fallend). */
class PitchShifterDsp
{
public:
    enum Algorithm { correlated = 0, grains = 1, spectral = 2 };

    struct Settings
    {
        float semitones = 0.0f;   // -24 .. +24
        float cents = 0.0f;       // -100 .. +100
        float grainMs = 24.0f;    // 10 .. 100 ms: kurz = direkter, lang = weicher (mehr Latenz) - nur Leseköpfe
        float mix = 1.0f;         // 0 = nur Original, 1 = nur verschoben
        float jitter = 0.0f;      // 0..1: Leseköpfe zufällig versetzt / Spektral: langsame Zufallsverstimmung
        int algorithm = spectral;
        bool formants = false;    // Spektral: Formanten (Klangfarbe der Stimme) bleiben stehen
        bool compensate = true;   // Latenzausgleich: Original gleich verzögern und Latenz melden
        float formantShift = 0.0f;   // -12 .. +12 Halbtöne: Formanten zusätzlich verschieben (Spektral)
        float doubling = 0.0f;    // 0..1: Pegel der zweiten Stimme (Spektral)
        float stereo = 0.0f;      // 0..1: L/R bis ± stereoMaxCents verstimmt (Spektral)
        float bass = 0.0f;        // 0..1: Oktave tiefer dazu, unabhängig von Mix (Spektral)
        float feedback = 0.0f;    // 0..1: Rückkopplung bis maxFeedback (Spektral)
    };

    static constexpr double stereoMaxCents = 12.0;
    static constexpr double doubleDetuneCents = -10.0, doubleDelayMs = 22.0;
    static constexpr float maxFeedback = 0.9f, feedbackLimit = 0.5f;
    static constexpr double bassCutoffHz = 300.0;

    /** Zielstreckung der Formanten-Hüllkurve für ein Verhältnis (1 = bleiben stehen, = Verhältnis: wandern mit). */
    static double formantFactor (const Settings& s, double voiceRatio)
    {
        return (s.formants ? 1.0 : voiceRatio) * std::pow (2.0, juce::jlimit (-12.0f, 12.0f, s.formantShift) / 12.0);
    }

    static juce::StringArray algorithmNames() { return { "choice.algorithm.correlated", "choice.algorithm.grains", "choice.algorithm.spectral" }; }   // Schlüssel (Strings.cpp)

    static constexpr float minGrainMs = 10.0f, maxGrainMs = 100.0f;
    static constexpr float searchMs = 8.0f;     // Suchfenster beim Neustart eines Lesekopfs (±)
    static constexpr float compareMs = 4.0f;    // Länge des Vergleichs

    static double ratio (const Settings& s) { return std::pow (2.0, (s.semitones + s.cents / 100.0) / 12.0); }

    /** Latenz der Leseköpfe in Samples für eine Grain-Länge (halbe Grain-Länge + Suchfenster). */
    static int latencyFor (float grainMs, double sampleRate);

    void prepare (double sampleRate, int maxBlockSize, int numChannels);
    void reset();

    /** Grain und Algorithmus sofort setzen (vor dem Abspielen, damit die gemeldete Latenz gleich stimmt). */
    void setInitialGrain (float grainMs);
    void setInitialAlgorithm (int algorithm) { spectralActive = algorithm == spectral; }

    void process (juce::AudioBuffer<float>&, const Settings&);

    /** Latenzausgleich sofort setzen (vor dem Abspielen). */
    void setInitialCompensation (bool on) { compensate = on; compensation.setCurrentAndTargetValue (on ? 1.0f : 0.0f); }

    /** Gemeldete Latenz: mit Ausgleich die des aktiven Verfahrens, sonst 0 (das Verschobene kommt dann später). */
    int getLatencySamples() const noexcept { return compensate ? engineLatency() : 0; }

private:
    int engineLatency() const noexcept { return spectralActive ? spectralShifter.getLatency() : latencyFor (targetGrainMs, sampleRate); }

    float read (const std::vector<float>&, double delay) const;

    /** Beste Verzögerung nahe 'base', passend zum Lesekopf bei 'otherDelay'. */
    double bestDelay (double base, double otherDelay) const;

    void resetExtras();


    double sampleRate = 44100.0;
    std::vector<float> history[2], mono;
    int mask = 0, writePos = 0;
    int search = 384, compare = 192;

    double phase = 0.5;               // Lesekopf A; B liegt um 0,5 versetzt
    double offsetA = 0.0, offsetB = 0.0;
    double grain = 1152.0, grainCoef = 0.0;
    float targetGrainMs = 24.0f;
    bool firstBlock = true;

    SpectralShifter spectralShifter;
    bool spectralActive = true;
    int warmUp = 0;   // Samples, bis das frisch gestartete Spektral-Verfahren eingeblendet wird
    juce::SmoothedValue<float> engineFade { 1.0f };   // Wechsel Spektral <-> Leseköpfe: kurz aus, umschalten, ein

    /** Zusatzstimme (Doppeln, Bass): läuft nur, solange ihr Pegel > 0 ist; startet leer und wird erst nach einer
        Latenz eingeblendet. */
    struct Voice
    {
        SpectralShifter shifter;
        juce::SmoothedValue<float> level { 0.0f };
        int warm = 0;
        bool running = false;

        /** Pegel für dieses Sample; false = Stimme ruht (nichts verarbeiten). */
        bool advance (float target)
        {
            if (target > 0.0f && ! running)
            {
                running = true;
                shifter.reset();
                warm = shifter.getLatency();
                level.setCurrentAndTargetValue (0.0f);
            }
            if (! running)
                return false;
            if (warm > 0)
                --warm;
            else
                level.setTargetValue (target);
            if (target <= 0.0f && ! level.isSmoothing() && level.getCurrentValue() <= 0.0f)
                running = false;
            return running;
        }
    };
    Voice doubler, bassVoice;
    std::vector<float> doubleDelay[2];
    int doubleMask = 0, doublePos = 0, doubleDelaySamples = 0;
    float lowpassState[2][2] {}, lowpassB0 = 0.0f, lowpassB1 = 0.0f, lowpassB2 = 0.0f, lowpassA1 = 0.0f, lowpassA2 = 0.0f;
    float feedbackSignal[2] {}, feedbackHpState[2] {}, feedbackHpPrev[2] {}, feedbackEnvelope = 0.0f;
    float feedbackHpCoef = 0.0f, feedbackRelease = 0.0f;
    juce::SmoothedValue<float> feedbackAmount { 0.0f };

    juce::SmoothedValue<float> shifted { 1.0f };   // 1 = verschoben, 0 = reine Verzögerung (bei Tonhöhe 0)
    juce::SmoothedValue<float> mix { 1.0f };
    juce::SmoothedValue<float> compensation { 1.0f };   // 1 = Original verzögert, 0 = Original sofort
    bool compensate = true;
    juce::Random random { 0x5eed };
};
