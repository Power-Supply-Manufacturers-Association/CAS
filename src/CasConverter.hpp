#pragma once

// CasConverter — "generate a CIAS element (leaf) from a CAS part".
//
// cas_to_cias(peas, fidelity) returns a CIAS leaf for ONE capacitor:
//   - REQUIREMENTS (ideal): a single ideal capacitor, value from inputs.designRequirements.capacitance.
//   - DATASHEET   (real)  : capacitor from datasheetInfo.electrical.capacitance (or modelParams.cs,
//                           only when fidelity.allowStoredModelParams) in series with its ESR
//                           (electrical.esr, or modelParams.rs when allowed). ESR absent -> EsrMissing,
//                           ESR <= 0 -> InvalidValue (ABT #3021). ESL is not lowered (no scalar ESL field).
//   - MKF_MODEL           : throws (MAS-only origin).
//
// Input `peas` is a PEAS capacitor document ({"capacitor": {...}, "inputs": {...}}).
// Convention: a capacitor's two terminals are pins "1" and "2".

#include <nlohmann/json.hpp>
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
    InvalidValue         // a stated value cannot be realised (e.g. ESR <= 0); fields() names it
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

nlohmann::json cas_to_cias(const nlohmann::json& peas,
                           const PEAS::Fidelity& fidelity,
                           const std::string& name = "capacitor");

} // namespace CAS
