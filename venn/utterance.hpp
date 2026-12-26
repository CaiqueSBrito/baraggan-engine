#pragma once

namespace venn {
// A boca de quem fala, neste instante, pelas curvas que speech.py tira da gravação.
struct Utterance {
    float open{}, lips{}, shut{}; // Abertura, 0 a 1; lábios de -1, esticados, a 1, redondos; quanto se tocam.
    float stress{};               // Ênfase da voz, 0 a 1.
    bool known{};                 // Falso sem gravação: o rosto inventa um movimento.
};
}
