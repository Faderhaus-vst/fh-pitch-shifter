#include "PbPlugin.h"
#include "PitchShifterDsp.h"

using namespace juce;

/** FH Pitch Shifter: Tonhöhe in Halbtönen und Cent verschieben. Latenz je nach Verfahren (wird gemeldet):
    Spektral 4096 Samples (85 ms bei 48 kHz), Leseköpfe halbe Grain-Länge + 8 ms.
    Obere Reglerreihe: Extras des Spektral-Verfahrens (Formant, Doppeln, Stereo, Bass, Feedback). */
class PitchShifterProcessor : public pb::Processor
{
public:
    PitchShifterProcessor() : pb::Processor (createLayout()) {}

    static pb::Layout createLayout()
    {
        pb::Layout layout;
        layout.add (pb::floatParam ("semitones", "param.semitones", -24.0f, 24.0f, 0.0f, "st", 0.0f, 0));
        layout.add (pb::floatParam ("cents", "param.cents", -100.0f, 100.0f, 0.0f, "ct", 0.0f, 0));
        layout.add (pb::msParam ("grain", "param.grain", PitchShifterDsp::minGrainMs, PitchShifterDsp::maxGrainMs, 24.0f));
        layout.add (pb::percentParam ("mix", "param.mix", 1.0f));
        // ab 1.1.0 hinten angehängt; Standardwerte = Verhalten von 1.0.0
        layout.add (pb::percentParam ("jitter", "param.jitter", 0.0f));
        // ab 1.2.0: "Spektral" hinten angehängt (alte Projekte behalten ihr gespeichertes Verfahren), neu Standard
        layout.add (pb::choiceParam ("algorithm", "param.algorithm", PitchShifterDsp::algorithmNames(), PitchShifterDsp::spectral));
        layout.add (pb::boolParam ("compensate", "param.compensate", true));
        layout.add (pb::boolParam ("formants", "param.formants", false));
        // ab 1.3.0: Extras (nur Spektral), Standard = aus
        layout.add (pb::floatParam ("formantShift", "param.formantShift", -12.0f, 12.0f, 0.0f, "st", 0.0f, 1));
        layout.add (pb::percentParam ("doubling", "param.doubling", 0.0f));
        layout.add (pb::percentParam ("stereo", "param.stereo", 0.0f));
        layout.add (pb::percentParam ("bass", "param.bass", 0.0f));
        layout.add (pb::percentParam ("feedback", "param.feedback", 0.0f));
        return layout;
    }

    // Schema 7a: Reihe 1 die Extras des Spektral-Verfahrens, Reihe 2 die Grundregler; Mix rechts hinter der Naht
    StringArray getEditorParameters() const override
    {
        return { "formantShift", "doubling", "stereo", "bass", "feedback", "|",
                 "semitones", "cents", "algorithm", "formants", "grain", "jitter", "compensate", "mix" };
    }
    Point<int> getEditorSize() const override { return { 900, 360 }; }

    /** Die Extras wirken nur im Spektral-Verfahren. */
    bool isControlActive (const String& id) const override
    {
        static const StringArray extras { "formantShift", "doubling", "stereo", "bass", "feedback" };
        return ! extras.contains (id) || roundToInt (param ("algorithm")) == PitchShifterDsp::spectral;
    }

    // Algorithmus: 0 Korreliert, 1 Grains, 2 Spektral (Standard)
    std::vector<pb::Preset> getFactoryPresets() const override
    {
        return {
            { "Doppeln", "Leicht verstimmt",       { { "cents", 8 },   { "mix", 50 } } },
            { "Doppeln", "Breite Dopplung",        { { "cents", 15 },  { "grain", 40 }, { "jitter", 30 }, { "mix", 50 } } },
            { "Doppeln", "Chor-Schimmer",          { { "cents", -20 }, { "grain", 50 }, { "jitter", 60 }, { "mix", 45 } } },
            { "Doppeln", "Zweite Stimme breit",    { { "doubling", 70 }, { "stereo", 50 }, { "mix", 50 } } },

            { "Intervall", "Kleine Terz dazu",     { { "semitones", 3 },  { "mix", 50 } } },
            { "Intervall", "Quarte dazu",          { { "semitones", 5 },  { "mix", 50 } } },
            { "Intervall", "Quinte dazu",          { { "semitones", 7 },  { "mix", 50 } } },
            { "Intervall", "Quinte darunter",      { { "semitones", -7 }, { "mix", 50 } } },

            { "Oktave", "Oktave dazu",             { { "semitones", 12 },  { "mix", 40 } } },
            { "Oktave", "Oktave hoch",             { { "semitones", 12 } } },
            { "Oktave", "Sub-Oktave dazu",         { { "semitones", -12 }, { "grain", 60 }, { "mix", 50 } } },
            { "Oktave", "Oktave runter",           { { "semitones", -12 }, { "grain", 50 } } },
            { "Oktave", "Zwei Oktaven runter",     { { "semitones", -24 }, { "grain", 80 } } },
            { "Oktave", "Bass-Verstärkung",    { { "bass", 70 }, { "mix", 0 } } },

            { "Stimme", "Hell (Formant hoch)",     { { "formantShift", 3 } } },
            { "Stimme", "Dunkel (Formant tief)",   { { "formantShift", -3 } } },
            { "Stimme", "Terz, Formant bleibt",    { { "semitones", 4 }, { "formants", 1 }, { "mix", 50 } } },

            { "Kreativ", "Körnig",             { { "semitones", 12 }, { "algorithm", 1 }, { "grain", 15 }, { "jitter", 80 }, { "mix", 60 } } },
            { "Kreativ", "Monster",                { { "semitones", -5 }, { "algorithm", 1 }, { "grain", 80 }, { "jitter", 20 } } },
            { "Kreativ", "Endlos steigend",        { { "semitones", 2 }, { "feedback", 75 }, { "mix", 50 } } },
            { "Kreativ", "Endlos fallend",         { { "semitones", -2 }, { "feedback", 75 }, { "mix", 50 } } },
        };
    }

    void prepareDsp (double newSampleRate, int maxBlockSize, int numChannels) override
    {
        dsp.prepare (newSampleRate, maxBlockSize, numChannels);
        dsp.setInitialGrain (param ("grain"));
        dsp.setInitialAlgorithm ((int) param ("algorithm"));
        dsp.setInitialCompensation (param ("compensate") > 0.5f);
        setDspLatency (dsp.getLatencySamples());
    }

    void resetDsp() override { dsp.reset(); }

    void processDsp (AudioBuffer<float>& buffer) override
    {
        PitchShifterDsp::Settings s;
        s.semitones = std::round (param ("semitones"));
        s.cents = std::round (param ("cents"));
        s.grainMs = param ("grain");
        s.mix = param ("mix");
        s.jitter = param ("jitter");
        s.algorithm = (int) param ("algorithm");
        s.formants = param ("formants") > 0.5f;
        s.compensate = param ("compensate") > 0.5f;
        s.formantShift = param ("formantShift");
        s.doubling = param ("doubling");
        s.stereo = param ("stereo");
        s.bass = param ("bass");
        s.feedback = param ("feedback");
        dsp.process (buffer, s);
        setDspLatency (dsp.getLatencySamples());
    }

private:
    PitchShifterDsp dsp;
};

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new PitchShifterProcessor(); }
