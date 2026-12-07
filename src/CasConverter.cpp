#include "CasConverter.hpp"
#include "CAS.hpp"        // quicktype-generated typed structs (build/CAS.hpp)
#include "Dimension.hpp"  // PEAS::resolve_dimensional_values

#include <stdexcept>
#include <cmath>
#include <optional>

namespace CAS {

using nlohmann::json;

namespace {

// Real series ESR (Ohm), from the datasheet, at DATASHEET fidelity (ABT #3021 WP0 A part 2, proposal §12.2): a
// capacitor with no ESR field is not a capacitor with zero ESR, so an absent ESR is refused (EsrMissing) and a
// non-positive one too (InvalidValue); it is never read as "negligible". The scalar electrical.esr is used (valid at
// its esrFrequency; an ESR(f) model from esrPoints or dissipationFactor is not in v1). modelParams.rs replaces it
// only when fidelity.allowStoredModelParams. REQUIREMENTS: an ideal C, no ESR (nullopt).
std::optional<double> resolve_esr(const json& peas, const PEAS::Fidelity& fidelity) {
    if (!fidelity.is_real()) return std::nullopt;                 // ideal cap = pure C, no parasitics
    auto capacitor = peas.at("capacitor").get<Capacitor>();
    if (!capacitor.get_manufacturer_info())
        throw CasConversionError(CasErrorReason::MissingField, {"manufacturerInfo"},
                                 "CAS real: capacitor.manufacturerInfo missing");
    const auto& datasheet = capacitor.get_manufacturer_info()->get_datasheet_info();
    double esr = 0.0;
    std::string field = "manufacturerInfo.datasheetInfo.electrical.esr";
    std::optional<double> stored;
    if (fidelity.allowStoredModelParams)
        if (auto mp = datasheet.get_model_params()) stored = mp->get_rs();
    if (stored) {
        esr = *stored;                                            // fitted series R
        field = "manufacturerInfo.datasheetInfo.modelParams.rs";
    } else {
        const auto scalar = datasheet.get_electrical().get_esr();
        if (!scalar)
            throw CasConversionError(CasErrorReason::EsrMissing, {field},
                                     "CAS real: the capacitor states no electrical.esr; an unstated ESR is not "
                                     "zero, so the part cannot be lowered at DATASHEET fidelity");
        esr = *scalar;
    }
    if (!std::isfinite(esr) || !(esr > 0.0))
        throw CasConversionError(CasErrorReason::InvalidValue, {field},
                                 "CAS real: the capacitor states a non-positive ESR");
    return esr;
}

// The chosen capacitance value (F), per the fidelity origin.
double resolve_capacitance(const json& peas, const PEAS::Fidelity& fidelity) {
    using Origin = PEAS::Fidelity::Origin;
    if (fidelity.origin == Origin::MKF_MODEL)   // same message as PEAS::reject_mkf_model, typed
        throw CasConversionError(CasErrorReason::OriginNotSupported, {},
                                 "CAS: MKF_MODEL origin is only valid for MAS (magnetic)");

    if (fidelity.origin == Origin::REQUIREMENTS) {
        if (!peas.contains("inputs") || !peas.at("inputs").contains("designRequirements"))
            throw CasConversionError(CasErrorReason::MissingField, {"inputs.designRequirements"},
                                     "CAS ideal: inputs.designRequirements missing");
        auto dr = peas.at("inputs").at("designRequirements").get<DesignRequirements>();
        return PEAS::resolve_dimensional_values(dr.get_capacitance());
    }

    // DATASHEET (real): physical electrical.capacitance by default; stored modelParams.cs only when allowed.
    if (!peas.contains("capacitor"))
        throw CasConversionError(CasErrorReason::MissingField, {"capacitor"},
                                 "CAS real: 'capacitor' component missing from PEAS document");
    auto capacitor = peas.at("capacitor").get<Capacitor>();
    if (!capacitor.get_manufacturer_info())
        throw CasConversionError(CasErrorReason::MissingField, {"manufacturerInfo"},
                                 "CAS real: capacitor.manufacturerInfo missing");
    const auto& datasheet = capacitor.get_manufacturer_info()->get_datasheet_info();

    if (fidelity.allowStoredModelParams) {
        if (auto mp = datasheet.get_model_params()) {
            if (mp->get_cs()) return *mp->get_cs();
        }
    }
    return PEAS::resolve_dimensional_values(datasheet.get_electrical().get_capacitance());
}

// A minimal ideal-capacitor leaf atom carrying just the value in inputs.designRequirements — where
// the CIAS converter now reads it (inputs.designRequirements.capacitance) to emit a C card. The
// `capacitor` object is the empty PEAS discriminator CIAS dispatches on; the electrical value lives
// in designRequirements, matching how the topology builders emit ideal passives.
json make_capacitor_atom(double c) {
    json atom;
    atom["capacitor"] = json::object();
    atom["inputs"]["designRequirements"]["capacitance"]["nominal"] = c;
    return atom;
}

// A parasitic resistor leaf atom (the CIAS converter reads inputs.designRequirements.resistance to
// emit an R card). Used for a real capacitor's series ESR. Mirrors RAS/src/RasConverter.cpp.
json make_resistor_atom(double r) {
    json atom;
    atom["resistor"] = json::object();
    atom["inputs"]["designRequirements"]["resistance"]["nominal"] = r;
    return atom;
}

json pin_port_net(const std::string& net, const std::string& comp,
                  const std::string& pin, const std::string& port) {
    json endpoints = json::array();
    endpoints.push_back(json{{"component", comp}, {"pin", pin}});
    endpoints.push_back(json{{"port", port}});
    return json{{"name", net}, {"endpoints", endpoints}};
}

} // namespace

json cas_to_cias(const json& peas, const PEAS::Fidelity& fidelity, const std::string& name) {
    const double c = resolve_capacitance(peas, fidelity);
    const std::optional<double> esr = resolve_esr(peas, fidelity);

    json ports = json::array({json{{"name", "1"}}, json{{"name", "2"}}});
    json components = json::array({json{{"name", "C"}, {"data", make_capacitor_atom(c)}}});
    json connections = json::array();

    if (esr) {
        // Real capacitor = C in series with its ESR: port1 -> C -> esr_node -> Resr -> port2.
        // (ESL would add a series L atom here too; the CAS schema has no scalar ESL — only
        // modelParams.ls when allowStoredModelParams — so it is deferred.)
        components.push_back(json{{"name", "Resr"}, {"data", make_resistor_atom(*esr)}});
        connections.push_back(pin_port_net("1", "C", "1", "1"));
        connections.push_back(json{{"name", "esr_node"}, {"endpoints", json::array({
            json{{"component", "C"}, {"pin", "2"}}, json{{"component", "Resr"}, {"pin", "1"}}})}});
        connections.push_back(pin_port_net("2", "Resr", "2", "2"));
    } else {
        // Ideal capacitor (REQUIREMENTS) = single C atom across the two ports.
        connections.push_back(pin_port_net("1", "C", "1", "1"));
        connections.push_back(pin_port_net("2", "C", "2", "2"));
    }

    json leaf;
    leaf["name"] = name;
    leaf["ports"] = ports;
    leaf["components"] = components;
    leaf["connections"] = connections;
    return leaf;
}

} // namespace CAS
