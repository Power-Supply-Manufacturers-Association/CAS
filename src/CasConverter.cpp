#include "CasConverter.hpp"
#include "CAS.hpp"        // quicktype-generated typed structs (build/CAS.hpp)
#include "Dimension.hpp"  // PEAS::resolve_dimensional_values
#include "DimensionJson.hpp"  // PEAS::resolve_dimensional_values(json): electrical.dissipationFactor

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
// the switching frequency, |Z| (wet aluminium), DF (ceramics: carried to the switching frequency), scalar esr.
// `c` is the capacitance the leaf uses [F].
// A curve that does not reach the switching frequency is never extrapolated (ruling 42 of 2026-12-12, ABT #3049: on
// class-1 curves the extrapolated ESR is wrong by decades): the ESR then comes from the maker's dissipation factor at
// its test frequency, or the part is refused when the record does not state both. The scalar esr does not stand in.
// `frequency` is the frequency the ESR holds at, `datum` the one of the single-point value it was computed from.
struct ResolvedEsr {
    double esr;
    EsrSource source;
    std::optional<double> frequency;
    std::optional<double> datum = std::nullopt;
};

constexpr double PI = 3.14159265358979323846;

// Highest frequency at which a ceramic's stated DF (or ESR) is a property of the dielectric and may be carried to
// another frequency: the ceramic test frequencies are 120 Hz, 1 kHz and 1 MHz. A value stated above that (an RF Q at
// 1 GHz) is set by the metal, where the loss does not follow constant DF.
constexpr double CERAMIC_DIELECTRIC_LOSS_MAX_FREQUENCY = 1e6;

// |Z| is taken as the ESR only from this multiple of 1 / (2 pi f C) up. With |Z|^2 = ESR^2 + X^2 and, below
// self-resonance, X at most 1 / (2 pi f C), ESR is then at least sqrt(1 - 1/9) |Z|, so |Z| is at most 6 % above it. The
// record states no inductance, so an inductive |Z| (far above 100 kHz) cannot be told apart. On 2,027 tantalum and
// aluminium records with both curves and |Z| at 100 kHz between 3 and 5 times the reactance, |Z| / ESR is 1.06 in the
// median (10 % .. 90 %: 1.03 .. 1.11).
constexpr double IMPEDANCE_OVER_REACTANCE_MIN = 3.0;

// The frequency at which wet aluminium electrolytics are specified; their |Z| is read there when f_s is above the curve.
constexpr double ELECTROLYTIC_IMPEDANCE_FREQUENCY = 100e3;

// From here up a wet aluminium electrolytic's ESR is the electrolyte's resistance and flat: an ESR stated at or above it
// holds at any switching frequency at or above it. Makers state it at 10, 20 or 100 kHz; 100 Hz and 120 Hz values include
// the oxide's loss. 1,073 records state both (2026-12-14): the stated ESR is 0.18x the 120 Hz one in the median.
constexpr double ELECTROLYTIC_FLAT_ESR_MIN_FREQUENCY = 10e3;
const std::string ELECTRICAL = "manufacturerInfo.datasheetInfo.electrical.";

[[noreturn]] void fail(CasErrorReason r, std::vector<std::string> fields, const std::string& msg) {
    throw CasConversionError(r, std::move(fields), "CAS: " + msg);
}

double positive(double v, const std::string& field, const std::string& what) {
    if (!std::isfinite(v) || !(v > 0.0)) fail(CasErrorReason::InvalidValue, {field}, what + " is not a positive number");
    return v;
}

bool stated(const json& el, const char* key) { return el.contains(key) && !el.at(key).is_null(); }

// electrical.esrPoints / impedancePoints: x = f [Hz], strictly ascending and > 0; y = ESR or |Z| [Ohm], > 0.
struct OhmCurve { std::vector<double> x, y; };

OhmCurve read_ohm_curve(const json& el, const std::string& key) {
    const json& curve = el.at(key);
    const std::string field = ELECTRICAL + key;
    if (!curve.is_object() || !curve.contains("xData") || !curve.contains("yData") || !curve.at("xData").is_array()
        || !curve.at("yData").is_array() || curve.at("xData").size() != curve.at("yData").size()
        || curve.at("xData").empty())
        fail(CasErrorReason::InvalidValue, {field},
             "electrical." + key + " needs xData / yData of equal, non-zero length");
    OhmCurve c;
    auto& [x, y] = c;
    for (size_t k = 0; k < curve.at("xData").size(); ++k) {
        const json& xv = curve.at("xData").at(k);
        const json& yv = curve.at("yData").at(k);
        if (!xv.is_number() || !yv.is_number())
            fail(CasErrorReason::InvalidValue, {field},
                 "electrical." + key + " point " + std::to_string(k) + " is not numeric");
        x.push_back(positive(xv.get<double>(), field, "an " + key + " frequency"));
        y.push_back(positive(yv.get<double>(), field, "an " + key + " value"));
        if (k > 0 && !(x[k] > x[k - 1]))
            fail(CasErrorReason::InvalidValue, {field}, "electrical." + key + " frequencies are not strictly ascending");
    }
    return c;
}

// The curve at f: linear in log(f) / log(Ohm) between the neighbouring points; nullopt when f is outside
// [first, last] (no extrapolation).
std::optional<double> ohm_at(const OhmCurve& curve, double f) {
    const auto& [x, y] = curve;
    if (f < x.front() || f > x.back()) return std::nullopt;
    const size_t u = static_cast<size_t>(std::lower_bound(x.begin(), x.end(), f) - x.begin());
    if (x[u] == f) return y[u];
    const double w = (std::log(f) - std::log(x[u - 1])) / (std::log(x[u]) - std::log(x[u - 1]));
    return std::exp(std::log(y[u - 1]) + w * (std::log(y[u]) - std::log(y[u - 1])));
}

// electrical.dissipationFactor, a dimensionWithTolerance (ruling 193 of 2026-12-20), at its frequency f_DF.
// `value` is the DF as resolve_dimensional_values reads it (nominal -> (min + max) / 2 -> max -> min);
// `maximumOnly`: only a maximum is stated, the limit a maker prints ("tan delta <= 0.1", a class-1 "Q >= 1000"), an upper
// bound and not a typical value (ruling 189).
struct DissipationFactor {
    double value;
    bool maximumOnly;
    double frequency;
};

DissipationFactor read_dissipation_factor(const json& el) {
    const json& d = el.at("dissipationFactor");
    const auto has = [&](const char* k) { return d.is_object() && d.contains(k) && d.at(k).is_number(); };
    if (!has("nominal") && !has("minimum") && !has("maximum"))
        fail(CasErrorReason::InvalidValue, {ELECTRICAL + "dissipationFactor"},
             "electrical.dissipationFactor states no nominal, minimum or maximum");
    const double df = positive(PEAS::resolve_dimensional_values(d), ELECTRICAL + "dissipationFactor",
                               "electrical.dissipationFactor");
    if (!stated(el, "dissipationFactorFrequency") || !el.at("dissipationFactorFrequency").is_number())
        fail(CasErrorReason::MissingField, {ELECTRICAL + "dissipationFactorFrequency"},
             "electrical.dissipationFactor is stated without the frequency it holds at "
             "(electrical.dissipationFactorFrequency); ESR = DF / (2 pi f C) needs it");
    const double fdf = positive(el.at("dissipationFactorFrequency").get<double>(),
                                ELECTRICAL + "dissipationFactorFrequency", "electrical.dissipationFactorFrequency");
    return {df, has("maximum") && !has("nominal") && !has("minimum"), fdf};
}

// ESR = DF / (2 pi f_DF C) from the stated electrical.dissipationFactor, at its own test frequency f_DF.
ResolvedEsr esr_from_dissipation_factor(const DissipationFactor& df, double c) {
    return {df.value / (2.0 * PI * df.frequency * c), EsrSource::ESR_FROM_DF, df.frequency, df.frequency};
}
ResolvedEsr esr_from_dissipation_factor(const json& el, double c) {
    return esr_from_dissipation_factor(read_dissipation_factor(el), c);
}

bool is_ceramic(Technology t) {
    return t == Technology::CERAMIC_CLASS_1 || t == Technology::CERAMIC_CLASS_2 || t == Technology::CERAMIC_CLASS_3;
}

// Ceramics: the stated loss carried to f_s at constant dissipation factor, ESR(f_s) = DF / (2 pi f_s C).
//
// What supports it: between 1 kHz and some hundred kHz a ceramic's loss is the dielectric's, and the dielectric's tan
// delta moves slowly with frequency. Class 2 (ferroelectric BaTiO3): the domain-wall and relaxation losses are spread
// over many decades, so tan delta is nearly flat. Class 1 (paraelectric): tan delta is flat too, but tiny, and what a
// datasheet prints is usually the limit of the standard (0.1 %), several times the real value.
// The catalogue's measured / simulated ESR curves (2026-12-14, 8,544 class-1 and 101 class-2 records with both; ratio
// computed ESR / curve ESR at 300 kHz, median, 10 % .. 90 %): class 1 0.64 (0.21 .. 6.2), class 2 1.35 (0.30 .. 7.6);
// the stated ESR kept unchanged: 52 (0.07 .. 1800) and 405 (88 .. 1700).
// Where it ends: ESR = DF / (2 pi f C) falls with f, the electrodes and terminations add a resistance that does not.
// Once the dielectric part has fallen to it, near self-resonance, the law gives too little: about 0.08x at the
// |Z| minimum for class 2 and 0.01 .. 0.05x for class 1. That is above 1 MHz for a small part, but some hundred kHz for
// tens of uF (28,000 class-2 curves alone, their own 1 kHz loss carried to 300 kHz: medians 0.23 .. 0.89x by maker).
// So the result is the dielectric's share, not a worst case. The same resistance sets a Q or DF stated above 1 MHz, hence
// CERAMIC_DIELECTRIC_LOSS_MAX_FREQUENCY.
//
// Two stated values (DF at f_DF and scalar esr at f_e, both up to 1 MHz, no esrPoints): the two-term law of ruling 174
// (2026-12-19), replacing the constant-DF carry of the scalar (ruling 138, which put GRM188R71E105KA12D's 0.06 Ohm at
// 1 MHz at 0.40 Ohm at 149 kHz, an implied DF of 0.38 against its stated 0.025):
//   ESR(f_s) = R_series + DF / (2 pi f_s C),   R_series = esr - DF / (2 pi f_e C).
// The scalar holds the dielectric's loss at f_e plus the electrodes' and terminations' resistance, which does not move
// with f; the DF gives the dielectric's share. Checked on the catalogue's ESR curves (2026-12-19), taking the curve at
// 1 MHz as the stated esr and the record's own DF, ratio law / curve at 300 kHz, median (10 % .. 90 %): class 2
// 1.16 (1.05 .. 1.51) against 1.96 carried at constant DF, class 3 1.03 (0.86 .. 1.38) against 2.21; class 1 0.62
// (0.45 .. 1.29) against 1.04 (its loss below 1 MHz follows 1/f more closely than its stated DF limit says).
// R_series < 0 (the stated esr is below the DF's share at f_e): refused, never clamped.
// A DF stated only as a maximum (ruling 193 of 2026-12-20; a printed maximum is an upper bound, not a typical value,
// ruling 189) gives no dielectric share to subtract: the stated esr alone is the series resistance, at any f_s
// (SCALAR_ESR_UNDER_DF_LIMIT), checked against the limit only: the esr, which the law then holds flat, must not exceed
// the limit's term at the DF's own frequency, DF_max / (2 pi f_DF C); above it -> EsrAboveDissipationFactorLimit.
// DF stated above 1 MHz (not the dielectric's) with esr at f_e up to 1 MHz: the scalar as stated (SCALAR_ESR), as for a
// ceramic that states esr and no DF. esr above 1 MHz: not used, the DF alone (CONSTANT_DF).
std::optional<ResolvedEsr> ceramic_esr_at(const json& el, double fs, double c, bool scalarMayStandIn) {
    const DissipationFactor dfStated = read_dissipation_factor(el);
    const ResolvedEsr df = esr_from_dissipation_factor(dfStated, c);
    const double fdf = *df.datum;
    const bool dfUsable = fdf <= CERAMIC_DIELECTRIC_LOSS_MAX_FREQUENCY;
    if (scalarMayStandIn && stated(el, "esr") && stated(el, "esrFrequency")) {
        const double fe = positive(el.at("esrFrequency").get<double>(), ELECTRICAL + "esrFrequency",
                                   "electrical.esrFrequency");
        if (fe <= CERAMIC_DIELECTRIC_LOSS_MAX_FREQUENCY) {
            const double esr = positive(el.at("esr").get<double>(), ELECTRICAL + "esr", "electrical.esr");
            if (!dfUsable) return ResolvedEsr{esr, EsrSource::SCALAR_ESR, fe, fe};
            if (dfStated.maximumOnly) {
                const double limitTerm = df.esr;   // DF_max / (2 pi f_DF C)
                if (esr > limitTerm)
                    fail(CasErrorReason::EsrAboveDissipationFactorLimit,
                         {ELECTRICAL + "esr", ELECTRICAL + "dissipationFactor"},
                         "electrical.esr " + std::to_string(esr) + " Ohm is above the dissipation factor's limit at its "
                         "frequency " + std::to_string(fdf) + " Hz, DF_max / (2 pi f C) = " + std::to_string(limitTerm) +
                         " Ohm; with the series resistance taken as the stated esr the part would break its own limit");
                return ResolvedEsr{esr, EsrSource::SCALAR_ESR_UNDER_DF_LIMIT, fs, fe};
            }
            const double dfShare = df.esr * fdf / fe;   // DF / (2 pi f_e C)
            const double series = esr - dfShare;
            if (series < 0.0)
                fail(CasErrorReason::EsrBelowDissipationFactorShare, {ELECTRICAL + "esr", ELECTRICAL + "dissipationFactor"},
                     "electrical.esr " + std::to_string(esr) + " Ohm at " + std::to_string(fe) + " Hz is below the "
                     "dissipation factor's share there, DF / (2 pi f C) = " + std::to_string(dfShare) + " Ohm; the "
                     "series resistance of ESR = R_series + DF / (2 pi f C) would be negative");
            return ResolvedEsr{series + df.esr * fdf / fs, EsrSource::ESR_SERIES_PLUS_DF, fs, fe};
        }
    }
    if (!dfUsable) return std::nullopt;
    return ResolvedEsr{df.esr * fdf / fs, EsrSource::CONSTANT_DF, fs, fdf};
}

// Wet aluminium electrolytics: the stated scalar esr, where both its test frequency and f_s lie in the flat region
// (from ELECTROLYTIC_FLAT_ESR_MIN_FREQUENCY on, see below). nullopt: the record states no such value.
std::optional<ResolvedEsr> electrolytic_esr_stated(const json& el, double fs) {
    if (!stated(el, "esr") || !stated(el, "esrFrequency") || !el.at("esrFrequency").is_number()) return std::nullopt;
    const double fe = positive(el.at("esrFrequency").get<double>(), ELECTRICAL + "esrFrequency", "electrical.esrFrequency");
    if (fe < ELECTROLYTIC_FLAT_ESR_MIN_FREQUENCY || fs < ELECTROLYTIC_FLAT_ESR_MIN_FREQUENCY) return std::nullopt;
    return ResolvedEsr{positive(el.at("esr").get<double>(), ELECTRICAL + "esr", "electrical.esr"), EsrSource::SCALAR_ESR, fe, fe};
}

// Wet aluminium electrolytics: |Z| as the ESR. Their DF is stated at 120 Hz, where the oxide and the electrolyte both
// lose; from some kHz on only the electrolyte's resistance is left and the ESR is flat, so neither constant DF nor the
// 120 Hz ESR holds (1,073 records with both: the 120 Hz ESR is 5.6x the 100 kHz ESR in the median, constant DF
// 0.007x). |Z| is read at f_s, or at 100 kHz when f_s is above the last point; nullopt when the curve has no such
// point or |Z| is not clearly above the capacitive reactance.
std::optional<ResolvedEsr> electrolytic_esr_from_impedance(const json& el, double fs, double c) {
    if (!stated(el, "impedancePoints")) return std::nullopt;
    const OhmCurve curve = read_ohm_curve(el, "impedancePoints");
    const double f = fs > curve.x.back() ? ELECTROLYTIC_IMPEDANCE_FREQUENCY : fs;
    const auto z = ohm_at(curve, f);
    if (!z || *z < IMPEDANCE_OVER_REACTANCE_MIN / (2.0 * PI * f * c)) return std::nullopt;
    return ResolvedEsr{*z, EsrSource::ESR_FROM_IMPEDANCE, f, f};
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
    const double f = rq.switchingFrequency();
    const Technology technology = datasheet.get_part().get_technology();
    // The stand-in for a missing curve, shared by "no esrPoints" and "esrPoints do not reach f_s"; only in the first
    // case may the scalar esr take part (ruling 42). nullopt: the record states nothing it can be computed from.
    const auto without_curve = [&](bool scalarMayStandIn) -> std::optional<ResolvedEsr> {
        const bool df = stated(el, "dissipationFactor");
        // a wet electrolytic's resistance stated in the flat region comes first (ruling 140 of 2026-12-14)
        if (technology == Technology::ALUMINUM_ELECTROLYTIC_WET && scalarMayStandIn)
            if (const auto r = electrolytic_esr_stated(el, f)) return r;
        // the scalar without a usable frequency stays ahead of |Z| where it is the only other source
        if (technology == Technology::ALUMINUM_ELECTROLYTIC_WET && (df || !scalarMayStandIn || !stated(el, "esr")))
            if (const auto z = electrolytic_esr_from_impedance(el, f, c)) return z;
        if (!df || (!scalarMayStandIn && !stated(el, "dissipationFactorFrequency"))) return std::nullopt;
        if (is_ceramic(technology))
            if (const auto r = ceramic_esr_at(el, f, c, scalarMayStandIn)) return r;
        return esr_from_dissipation_factor(el, c);
    };
    if (stated(el, "esrPoints")) {
        const OhmCurve curve = read_ohm_curve(el, "esrPoints");
        if (const auto esr = ohm_at(curve, f)) return {*esr, EsrSource::ESR_POINTS, f};
        if (const auto r = without_curve(false)) return *r;
        fail(CasErrorReason::EsrFrequencyOutsideCurve, {ELECTRICAL + "esrPoints"},
             "the switching frequency " + std::to_string(f) + " Hz is outside electrical.esrPoints (" +
             std::to_string(curve.x.front()) + " .. " + std::to_string(curve.x.back()) + " Hz); the curve is not "
             "extrapolated, and the part does not state both dissipationFactor and dissipationFactorFrequency");
    }
    if (const auto r = without_curve(true)) return *r;
    if (stated(el, "esr")) {
        const auto scalar = datasheet.get_electrical().get_esr();
        std::optional<double> fe;
        if (stated(el, "esrFrequency") && el.at("esrFrequency").is_number()) fe = el.at("esrFrequency").get<double>();
        return {positive(*scalar, ELECTRICAL + "esr", "electrical.esr"), EsrSource::SCALAR_ESR, fe, fe};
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
        out.esrDatumFrequency = r.datum;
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
