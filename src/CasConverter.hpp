#pragma once

// CasConverter — "generate a CIAS element (leaf) from a CAS part".
//
// cas_to_cias(peas, fidelity, request) returns a CIAS leaf for ONE capacitor:
//   - REQUIREMENTS (ideal): a single ideal capacitor, value from inputs.designRequirements.capacitance.
//   - DATASHEET   (real)  : capacitor from datasheetInfo.electrical.capacitance (or modelParams.cs,
//                           only when fidelity.allowStoredModelParams) in series with its ESR (ABT #3021,
//                           decision (c) of 2026-12-08, proposal §19), the first of:
//                             modelParams.rs                (only when allowStoredModelParams; STORED_MODEL_PARAMS)
//                             electrical.esrPoints at the request's switching frequency (ESR_POINTS): linear
//                               interpolation in log(f) / log(ESR) between the two neighbouring points (a datasheet
//                               ESR(f) plot is log-log); never extrapolated: a frequency outside the curve takes
//                               the ESR from the impedance or dissipation factor below when the record states both
//                               dissipationFactor and dissipationFactorFrequency, else EsrFrequencyOutsideCurve
//                               (ruling 42 of 2026-12-12, ABT #3049; the scalar esr does not stand in);
//                             aluminum-electrolytic-wet only: electrical.esr stated at 10 kHz or above, for a switching
//                               frequency of 10 kHz or above (SCALAR_ESR; 2026-12-14, replaces "DF first" of 2026-12-08);
//                             aluminum-electrolytic-wet only: electrical.impedancePoints (ESR_FROM_IMPEDANCE): |Z| at
//                               the switching frequency, or at 100 kHz when that is above the last point, where |Z| is
//                               at least 3 / (2 pi f C); behind the scalar esr when no dissipation factor is stated;
//                             electrical.dissipationFactor at its stated dissipationFactorFrequency f_DF:
//                               ceramics (class 1, 2, 3) with f_DF up to 1 MHz: constant DF, ESR = DF / (2 pi f_s C)
//                                 at the switching frequency f_s (CONSTANT_DF). When the record also states esr and
//                                 esrFrequency f_e up to 1 MHz, and no esrPoints: the two-term law (ruling 174 of
//                                 2026-12-19, replaces the constant-DF carry of the scalar of ruling 138)
//                                 ESR(f_s) = R_series + DF / (2 pi f_s C), R_series = esr - DF / (2 pi f_e C)
//                                 (ESR_SERIES_PLUS_DF); R_series < 0 (the stated esr is below the DF's share at f_e)
//                                 -> EsrBelowDissipationFactorShare, never clamped. electrical.dissipationFactor is
//                                 a dimensionWithTolerance read with resolve_dimensional_values (ruling 193 of
//                                 2026-12-20); a DF stated only as a maximum (a printed limit, not typical) leaves the
//                                 esr alone as the series resistance (SCALAR_ESR_UNDER_DF_LIMIT), refused with
//                                 EsrAboveDissipationFactorLimit when esr > DF_max / (2 pi f_DF C); everywhere else a
//                                 maximum-only DF is used as resolved, an upper-side value;
//                               ceramics whose DF is stated above 1 MHz with esr at f_e up to 1 MHz: the scalar esr
//                                 (SCALAR_ESR at f_e);
//                               every other technology: ESR = DF / (2 pi f_DF C) (ESR_FROM_DF: the value holds at f_DF,
//                                 not at the switching frequency; the result says so);
//                             electrical.esr (SCALAR_ESR, at its esrFrequency when stated);
//                           none stated -> EsrMissing; a value <= 0 or a malformed curve -> InvalidValue.
//                           ESL is not lowered (no scalar ESL field).
//   - MKF_MODEL           : throws (MAS-only origin).
//
// Input `peas` is a PEAS capacitor document ({"capacitor": {...}, "inputs": {...}}).
// Convention: a capacitor's two terminals are pins "1" and "2".

#include <nlohmann/json.hpp>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include "Fidelity.hpp"

namespace CAS {

// Why a CAS lowering refused a part. Callers decide on this enum (and read fields(), the document paths
// that are missing), never on the message text, which is for people.
enum class CasErrorReason {
    MissingField,        // a value the model needs is not stated; fields() names it
    OriginNotSupported,  // the fidelity origin does not apply to capacitors (MKF_MODEL is MAS-only)
    EsrMissing,          // DATASHEET: the part states no ESR (an unstated ESR is not zero ESR)
    InvalidValue,        // a stated value cannot be realised (e.g. ESR <= 0); fields() names it
    EsrFrequencyOutsideCurve,  // the switching frequency is outside electrical.esrPoints (no extrapolation) and
                               // the record states no usable impedance and not both the dissipation factor and its
                               // frequency
    InvalidRequest,      // the lowering request is malformed (fields() names the request field)
    EsrBelowDissipationFactorShare,  // ceramic with esr at f_e and DF: esr < DF / (2 pi f_e C), so the two-term law's
                                     // series resistance would be negative (ruling 174); fields() names esr and DF
    EsrAboveDissipationFactorLimit   // ceramic with esr at f_e and a DF stated only as a maximum (ruling 193): esr >
                                     // DF_max / (2 pi f_DF C), the part's esr breaks its own DF limit; fields() names esr
                                     // and DF
};

// Where a DATASHEET lowering took the ESR from (decision (c) 2026-12-08). Callers read this, never a message.
enum class EsrSource {
    STORED_MODEL_PARAMS,  // modelParams.rs (fidelity.allowStoredModelParams)
    ESR_POINTS,           // electrical.esrPoints read at the switching frequency
    ESR_FROM_DF,          // DF / (2 pi f_DF C), valid at f_DF (electrical.dissipationFactorFrequency): no esrPoints,
                          // or esrPoints that do not reach the switching frequency. A catalogue DF is usually a
                          // maximum, so this ESR is an upper-side estimate
    SCALAR_ESR,           // electrical.esr
    CONSTANT_DF,          // ceramics: DF / (2 pi f_s C), the stated DF carried to the switching frequency f_s
    ESR_SERIES_PLUS_DF,   // ceramics with esr at f_e and DF at f_DF (both <= 1 MHz), no esrPoints: two-term law
                          // R_series + DF / (2 pi f_s C), R_series = esr - DF / (2 pi f_e C) (ruling 174)
    SCALAR_ESR_UNDER_DF_LIMIT,  // ceramics with esr at f_e (<= 1 MHz) and a DF stated only as a maximum at f_DF
                          // (<= 1 MHz), no esrPoints (ruling 193): the stated esr alone, held at any f_s, after the check
                          // esr <= DF_max / (2 pi f_DF C)
    ESR_FROM_IMPEDANCE    // wet aluminium: |Z| of electrical.impedancePoints, at most 6 % above the ESR below
                          // self-resonance
};

// The lowering request: every field stated by the caller, no default.
class CasLoweringRequest {
public:
    // switchingFrequency [Hz], finite and > 0; else CasConversionError InvalidRequest.
    static CasLoweringRequest at_switching_frequency(double switchingFrequency);
    double switchingFrequency() const { return switchingFrequency_; }
private:
    explicit CasLoweringRequest(double f) : switchingFrequency_(f) {}
    double switchingFrequency_;
};

// What a lowering decided, as data. cas_to_cias(...) == cas_lower(...).leaf.
struct CasLowering {
    nlohmann::json leaf;
    std::optional<double> esr;            // [Ohm], DATASHEET only
    std::optional<EsrSource> esrSource;   // DATASHEET only
    std::optional<double> esrFrequency;   // [Hz] the frequency the ESR holds at, when known (the switching
                                          // frequency for ESR_POINTS, f_DF for ESR_FROM_DF, esrFrequency for
                                          // SCALAR_ESR when stated, the switching frequency for CONSTANT_DF and
                                          // ESR_SERIES_PLUS_DF, the frequency |Z| was read at for ESR_FROM_IMPEDANCE)
    std::optional<double> esrDatumFrequency;  // [Hz] the frequency of the stated value the ESR was computed from: f_DF,
                                          // esrFrequency or the |Z| point (esrFrequency f_e for ESR_SERIES_PLUS_DF: the
                                          // DF term does not depend on f_DF); empty for ESR_POINTS and STORED_MODEL_PARAMS
};

class CasConversionError : public std::runtime_error {
public:
    CasConversionError(CasErrorReason reason, std::vector<std::string> fields, const std::string& message)
        : std::runtime_error(message), reason_(reason), fields_(std::move(fields)) {}
    CasErrorReason reason() const { return reason_; }
    const std::vector<std::string>& fields() const { return fields_; }

private:
    CasErrorReason reason_;
    std::vector<std::string> fields_;
};

// The request from JSON (bindings / WASM): {"switchingFrequency": <Hz>}; anything else -> InvalidRequest.
CasLoweringRequest request_from_json(const nlohmann::json& request);

nlohmann::json cas_to_cias(const nlohmann::json& peas,
                           const PEAS::Fidelity& fidelity,
                           const CasLoweringRequest& request,
                           const std::string& name = "capacitor");

CasLowering cas_lower(const nlohmann::json& peas,
                      const PEAS::Fidelity& fidelity,
                      const CasLoweringRequest& request,
                      const std::string& name = "capacitor");

} // namespace CAS
