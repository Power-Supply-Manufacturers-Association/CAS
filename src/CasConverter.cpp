#include "CasConverter.hpp"
#include "CAS.hpp"        // quicktype-generated typed structs (build/CAS.hpp)
#include "Dimension.hpp"  // PEAS::resolve_dimensional_values

#include <stdexcept>
#include <cmath>
#include <optional>
#include <algorithm>
#include <vector>

namespace CAS {

using nlohmann::json;

namespace {

// Real series ESR at DATASHEET fidelity (ABT #3021 WP0 A part 2, proposal §12.2; decision (c) of 2026-12-08, §19).
// A capacitor with no ESR field is not a capacitor with zero ESR: absent -> EsrMissing, <= 0 -> InvalidValue; it is
// never read as "negligible". Order (CasConverter.hpp): modelParams.rs (allowStoredModelParams only), esrPoints at
// the switching frequency, DF at f_DF, scalar esr. `c` is the capacitance the leaf uses [F].
// A curve that does not reach the switching frequency is never extrapolated (ruling 42 of 2026-12-12, ABT #3049: on
// class-1 curves the extrapolated ESR is wrong by decades): the ESR then comes from the maker's dissipation factor at
// its test frequency, or the part is refused when the record does not state both. The scalar esr does not stand in.
struct ResolvedEsr { double esr; EsrSource source; std::optional<double> frequency; };

constexpr double PI = 3.14159265358979323846;
const std::string ELECTRICAL = "manufacturerInfo.datasheetInfo.electrical.";

[[noreturn]] void fail(CasErrorReason r, std::vector<std::string> fields, const std::string& msg) {
    throw CasConversionError(r, std::move(fields), "CAS: " + msg);
}

double positive(double v, const std::string& field, const std::string& what) {
    if (!std::isfinite(v) || !(v > 0.0)) fail(CasErrorReason::InvalidValue, {field}, what + " is not a positive number");
    return v;
}

bool stated(const json& el, const char* key) { return el.contains(key) && !el.at(key).is_null(); }

// electrical.esrPoints: x = f [Hz], strictly ascending and > 0; y = ESR [Ohm], > 0.
struct EsrCurve { std::vector<double> x, y; };

EsrCurve read_esr_points(const json& curve) {
    const std::string field = ELECTRICAL + "esrPoints";
    if (!curve.is_object() || !curve.contains("xData") || !curve.contains("yData") || !curve.at("xData").is_array()
        || !curve.at("yData").is_array() || curve.at("xData").size() != curve.at("yData").size()
        || curve.at("xData").empty())
        fail(CasErrorReason::InvalidValue, {field}, "electrical.esrPoints needs xData / yData of equal, non-zero length");
    EsrCurve c;
    auto& [x, y] = c;
    for (size_t k = 0; k < curve.at("xData").size(); ++k) {
        const json& xv = curve.at("xData").at(k);
        const json& yv = curve.at("yData").at(k);
        if (!xv.is_number() || !yv.is_number())
            fail(CasErrorReason::InvalidValue, {field}, "electrical.esrPoints point " + std::to_string(k) + " is not numeric");
        x.push_back(positive(xv.get<double>(), field, "an esrPoints frequency"));
        y.push_back(positive(yv.get<double>(), field, "an esrPoints ESR"));
        if (k > 0 && !(x[k] > x[k - 1]))
            fail(CasErrorReason::InvalidValue, {field}, "electrical.esrPoints frequencies are not strictly ascending");
    }
    return c;
}

// The curve at f: linear in log(f) / log(ESR) between the neighbouring points; nullopt when f is outside
// [first, last] (no extrapolation).
std::optional<double> esr_from_points(const EsrCurve& curve, double f) {
    const auto& [x, y] = curve;
    if (f < x.front() || f > x.back()) return std::nullopt;
    const size_t u = static_cast<size_t>(std::lower_bound(x.begin(), x.end(), f) - x.begin());
    if (x[u] == f) return y[u];
    const double w = (std::log(f) - std::log(x[u - 1])) / (std::log(x[u]) - std::log(x[u - 1]));
    return std::exp(std::log(y[u - 1]) + w * (std::log(y[u]) - std::log(y[u - 1])));
}

// ESR = DF / (2 pi f_DF C) from the stated electrical.dissipationFactor, at its own test frequency f_DF.
ResolvedEsr esr_from_dissipation_factor(const json& el, double c) {
    if (!el.at("dissipationFactor").is_number())
        fail(CasErrorReason::InvalidValue, {ELECTRICAL + "dissipationFactor"}, "electrical.dissipationFactor is not a number");
    const double df = positive(el.at("dissipationFactor").get<double>(), ELECTRICAL + "dissipationFactor",
                               "electrical.dissipationFactor");
    if (!stated(el, "dissipationFactorFrequency") || !el.at("dissipationFactorFrequency").is_number())
        fail(CasErrorReason::MissingField, {ELECTRICAL + "dissipationFactorFrequency"},
             "electrical.dissipationFactor is stated without the frequency it holds at "
             "(electrical.dissipationFactorFrequency); ESR = DF / (2 pi f C) needs it");
    const double fdf = positive(el.at("dissipationFactorFrequency").get<double>(),
                                ELECTRICAL + "dissipationFactorFrequency", "electrical.dissipationFactorFrequency");
    return {df / (2.0 * PI * fdf * c), EsrSource::ESR_FROM_DF, fdf};
}

ResolvedEsr resolve_esr(const json& peas, const PEAS::Fidelity& fidelity, const CasLoweringRequest& rq, double c) {
    auto capacitor = peas.at("capacitor").get<Capacitor>();
    if (!capacitor.get_manufacturer_info())
        throw CasConversionError(CasErrorReason::MissingField, {"manufacturerInfo"},
                                 "CAS real: capacitor.manufacturerInfo missing");
    const auto datasheet = capacitor.get_manufacturer_info()->get_datasheet_info();  // a copy: the getter returns a temporary
    if (fidelity.allowStoredModelParams)
        if (auto mp = datasheet.get_model_params())
            if (auto rs = mp->get_rs())
                return {positive(*rs, "manufacturerInfo.datasheetInfo.modelParams.rs", "modelParams.rs"),
                        EsrSource::STORED_MODEL_PARAMS, std::nullopt};
    const json& el = peas.at("capacitor").at("manufacturerInfo").at("datasheetInfo").at("electrical");
    if (stated(el, "esrPoints")) {
        const double f = rq.switchingFrequency();
        const EsrCurve curve = read_esr_points(el.at("esrPoints"));
        if (const auto esr = esr_from_points(curve, f)) return {*esr, EsrSource::ESR_POINTS, f};
        if (stated(el, "dissipationFactor") && stated(el, "dissipationFactorFrequency"))
            return esr_from_dissipation_factor(el, c);
        fail(CasErrorReason::EsrFrequencyOutsideCurve, {ELECTRICAL + "esrPoints"},
             "the switching frequency " + std::to_string(f) + " Hz is outside electrical.esrPoints (" +
             std::to_string(curve.x.front()) + " .. " + std::to_string(curve.x.back()) + " Hz); the curve is not "
             "extrapolated, and the part does not state both dissipationFactor and dissipationFactorFrequency");
    }
    if (stated(el, "dissipationFactor")) return esr_from_dissipation_factor(el, c);
    if (stated(el, "esr")) {
        const auto scalar = datasheet.get_electrical().get_esr();
        std::optional<double> fe;
        if (stated(el, "esrFrequency") && el.at("esrFrequency").is_number()) fe = el.at("esrFrequency").get<double>();
        return {positive(*scalar, ELECTRICAL + "esr", "electrical.esr"), EsrSource::SCALAR_ESR, fe};
    }
    fail(CasErrorReason::EsrMissing, {ELECTRICAL + "esrPoints", ELECTRICAL + "dissipationFactor", ELECTRICAL + "esr"},
         "the capacitor states no esrPoints, dissipationFactor or esr; an unstated ESR is not zero, so the part "
         "cannot be lowered at DATASHEET fidelity");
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
    const auto datasheet = capacitor.get_manufacturer_info()->get_datasheet_info();  // a copy: the getter returns a temporary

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

CasLoweringRequest CasLoweringRequest::at_switching_frequency(double f) {
    if (!std::isfinite(f) || !(f > 0.0))
        fail(CasErrorReason::InvalidRequest, {"switchingFrequency"}, "the switching frequency must be finite and > 0 Hz");
    return CasLoweringRequest(f);
}

CasLoweringRequest request_from_json(const json& r) {
    if (!r.is_object()) fail(CasErrorReason::InvalidRequest, {}, "the lowering request is not an object");
    for (const auto& [k, v] : r.items())
        if (k != "switchingFrequency") fail(CasErrorReason::InvalidRequest, {k}, "unknown request field '" + k + "'");
    if (!r.contains("switchingFrequency") || !r.at("switchingFrequency").is_number())
        fail(CasErrorReason::InvalidRequest, {"switchingFrequency"}, "the request states no switchingFrequency");
    return CasLoweringRequest::at_switching_frequency(r.at("switchingFrequency").get<double>());
}

json cas_to_cias(const json& peas, const PEAS::Fidelity& fidelity, const CasLoweringRequest& rq, const std::string& name) {
    return cas_lower(peas, fidelity, rq, name).leaf;
}

CasLowering cas_lower(const json& peas, const PEAS::Fidelity& fidelity, const CasLoweringRequest& rq,
                      const std::string& name) {
    const double c = resolve_capacitance(peas, fidelity);
    CasLowering out;
    std::optional<double> esr;
    if (fidelity.is_real()) {
        const ResolvedEsr r = resolve_esr(peas, fidelity, rq, c);
        esr = r.esr;
        out.esr = r.esr;
        out.esrSource = r.source;
        out.esrFrequency = r.frequency;
    }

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
    out.leaf = std::move(leaf);
    return out;
}

} // namespace CAS
