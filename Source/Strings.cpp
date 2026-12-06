// FH Pitch Shifter: Wörterbuch Englisch/Deutsch (Schlüssel, Englisch, Deutsch). Anleitung: FH Kit\I18N.md.
// Preset-Namen: Schlüssel = bisheriger deutscher Name (steht so in gespeicherten Projekten), nie ändern.
#include "PbI18n.h"

const pb::i18n::Table& pb::i18n::pluginStrings()
{
    static const Table table {
        // Parameter
        { "param.semitones",    "Semitones",     "Halbtöne" },
        { "param.cents",        "Cent",          "Cent" },
        { "param.grain",        "Grain",         "Grain" },
        { "param.mix",          "Mix",           "Mix" },
        { "param.jitter",       "Jitter",        "Jitter" },
        { "param.algorithm",    "Algorithm",     "Algorithmus" },
        { "param.compensate",   "Latency Comp",  "Latenzausgleich" },
        { "param.formants",     "Formants",      "Formanten" },
        { "param.formantShift", "Formant",       "Formant" },
        { "param.doubling",     "Doubling",      "Doppeln" },
        { "param.stereo",       "Stereo",        "Stereo" },
        { "param.bass",         "Bass",          "Bass" },
        { "param.feedback",     "Feedback",      "Feedback" },

        // Auswahl
        { "choice.algorithm.correlated", "Correlated", "Korreliert" },
        { "choice.algorithm.grains",     "Grains",     "Grains" },
        { "choice.algorithm.spectral",   "Spectral",   "Spektral" },

        // Preset-Kategorien (Kreativ kommt aus dem Kit)
        { "Doppeln",   "Doubling",  "Doppeln" },
        { "Intervall", "Interval",  "Intervall" },
        { "Oktave",    "Octave",    "Oktave" },
        { "Stimme",    "Voice",     "Stimme" },

        // Werks-Presets
        { "Leicht verstimmt",       "Slightly Detuned",        "Leicht verstimmt" },
        { "Breite Dopplung",        "Wide Doubling",           "Breite Dopplung" },
        { "Chor-Schimmer",          "Chorus Shimmer",          "Chor-Schimmer" },
        { "Zweite Stimme breit",    "Wide Second Voice",       "Zweite Stimme breit" },
        { "Kleine Terz dazu",       "Add Minor Third",         "Kleine Terz dazu" },
        { "Quarte dazu",            "Add Fourth",              "Quarte dazu" },
        { "Quinte dazu",            "Add Fifth",               "Quinte dazu" },
        { "Quinte darunter",        "Fifth Below",             "Quinte darunter" },
        { "Oktave dazu",            "Add Octave",              "Oktave dazu" },
        { "Oktave hoch",            "Octave Up",               "Oktave hoch" },
        { "Sub-Oktave dazu",        "Add Sub-Octave",          "Sub-Oktave dazu" },
        { "Oktave runter",          "Octave Down",             "Oktave runter" },
        { "Zwei Oktaven runter",    "Two Octaves Down",        "Zwei Oktaven runter" },
        { "Bass-Verstärkung",       "Bass Boost",              "Bass-Verstärkung" },
        { "Hell (Formant hoch)",    "Bright (Formant Up)",     "Hell (Formant hoch)" },
        { "Dunkel (Formant tief)",  "Dark (Formant Down)",     "Dunkel (Formant tief)" },
        { "Terz, Formant bleibt",   "Third, Formant Kept",     "Terz, Formant bleibt" },
        { "Körnig",                 "Grainy",                  "Körnig" },
        { "Monster",                "Monster",                 "Monster" },
        { "Endlos steigend",        "Endlessly Rising",        "Endlos steigend" },
        { "Endlos fallend",         "Endlessly Falling",       "Endlos fallend" },
    };
    return table;
}
