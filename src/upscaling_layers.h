#pragma once

#include "util.h"

namespace upscaling {
constexpr int max_layers = 4;
enum class Group { General, LiveAction, Anime };
enum class GpuCost { Low, Medium, High };
struct Layer {
    const char* id;
    const char* label;
    Group group;
    GpuCost cost;
    const char* description;
    const char* description_it;
};
inline constexpr Layer layers[] = {
    {"lanczos", "Lanczos-2", Group::General, GpuCost::Low,
     "Resizes the picture with a sharp, two-pass filter. Use it for clean video that only needs to fit a larger screen.",
     "Ingrandisce con un filtro nitido in due passaggi. Indicato per video puliti da adattare a uno schermo più grande."},
    {"fsr1", "AMD FSR 1.0", Group::General, GpuCost::Low,
     "Follows edges as it enlarges the picture to keep outlines defined. Try it on softer, lower-resolution video.",
     "Segue i bordi durante l'ingrandimento per mantenere i contorni definiti. Provalo su video morbidi a bassa risoluzione."},
    {"fsrcnnx", "FSRCNNX x2", Group::LiveAction, GpuCost::High,
     "Uses a neural shader to reconstruct fine brightness detail. Try it on low-resolution live action where faces and textures look soft.",
     "Ricostruisce i dettagli di luminosità con uno shader neurale. Provalo su riprese a bassa risoluzione con volti e trame poco nitidi."},
    {"a4k_restore", "Anime4K Restore", Group::Anime, GpuCost::Medium,
     "Cleans up ringing and sharpens drawn lines at the input resolution. Use it on anime with fuzzy outlines, on its own or before a resize layer such as FSR.",
     "Riduce gli aloni e rende più nitide le linee alla risoluzione in ingresso. Usalo su anime con contorni sfocati, da solo o prima di un filtro come FSR."},
    {"a4k_a_fast", "Anime4K A (Fast)", Group::Anime, GpuCost::Medium,
     "Restores line detail and enlarges the image. Start here for clean digital anime with well-defined outlines.",
     "Ripristina i dettagli delle linee e ingrandisce l'immagine. Indicato per anime digitali puliti con contorni definiti."},
    {"a4k_b_fast", "Anime4K B (Fast)", Group::Anime, GpuCost::Medium,
     "Uses a gentler restoration before enlarging. Try it on softer animation or when Mode A makes outlines look too sharp.",
     "Usa un ripristino più delicato prima di ingrandire. Provalo su animazioni morbide o se la modalità A accentua troppo i contorni."},
    {"a4k_c_fast", "Anime4K C (Fast)", Group::Anime, GpuCost::Medium,
     "Reduces noise while enlarging. Try it on compressed anime with speckles or artifacts around its outlines.",
     "Riduce il rumore durante l'ingrandimento. Provalo su anime compressi con puntinatura o artefatti attorno ai contorni."},
    {"a4k_a_hq", "Anime4K A (HQ)", Group::Anime, GpuCost::High,
     "Uses a larger model to restore and enlarge clean line art. Try it when A (Fast) leaves soft details and playback has GPU headroom.",
     "Usa un modello più grande per ripristinare e ingrandire linee pulite. Provalo se A (Fast) lascia dettagli sfocati e la GPU ha margine."},
    {"a4k_b_hq", "Anime4K B (HQ)", Group::Anime, GpuCost::High,
     "Uses a larger model for gentle restoration and scaling. Try it on soft, hand-drawn animation when B (Fast) leaves details blurred.",
     "Usa un modello più grande per un ripristino delicato. Provalo su animazioni disegnate a mano se B (Fast) lascia dettagli sfocati."},
    {"a4k_c_hq", "Anime4K C (HQ)", Group::Anime, GpuCost::High,
     "Uses a larger denoising model while enlarging. Try it when compression noise remains visible with C (Fast).",
     "Usa un modello più grande per ridurre il rumore durante l'ingrandimento. Provalo se C (Fast) lascia artefatti visibili."},
};

inline const Layer* find(const std::string& id) {
    for (const auto& layer : layers)
        if (id == layer.id) return &layer;
    return nullptr;
}

inline const char* cost_label(GpuCost cost, bool italian) {
    switch (cost) {
    case GpuCost::Low: return italian ? "Carico GPU stimato: leggero" : "Estimated GPU load: Light";
    case GpuCost::Medium: return italian ? "Carico GPU stimato: medio" : "Estimated GPU load: Moderate";
    case GpuCost::High: return italian ? "Carico GPU stimato: elevato" : "Estimated GPU load: Heavy";
    }
    return "";
}
inline constexpr const char* legacy_combos[] = {
    "a4k_aa_fast", "a4k_bb_fast", "a4k_ca_fast", "a4k_aa_hq", "a4k_bb_hq", "a4k_ca_hq"
};

inline std::string normalize(std::string value) {
    if (value == "anime4k_fast") value = "a4k_a_fast";
    if (value == "anime4k_hq") value = "a4k_a_hq";
    if (value == "a4k_restore_fsr1") value = "a4k_restore,fsr1";
    if (value == "a4k_restore_lanczos") value = "a4k_restore,lanczos";
    std::vector<std::string> valid;
    for (const auto& id : split(value, ',')) {
        bool known = find(id) != nullptr;
        for (const auto* legacy : legacy_combos) known |= id == legacy;
        if (known) valid.push_back(id);
        if (valid.size() == max_layers) break;
    }
    return valid.empty() ? "off" : join(valid, ",");
}

inline std::vector<std::string> unpack(const std::string& value) {
    return value == "off" ? std::vector<std::string>{} : split(value, ',');
}

inline std::string label(const std::string& id, bool italian) {
    if (const auto* layer = find(id)) return layer->label;
    return italian ? "Combinazione Anime4K precedente" : "Legacy Anime4K combination";
}

inline std::string summary(const std::string& value, bool italian) {
    if (value == "off") return italian ? "Disattivato" : "Off";
    const auto ids = unpack(value);
    if (ids.size() == 1) return label(ids.front(), italian);
    return std::to_string(ids.size()) + (italian ? " livelli" : " layers");
}
}
