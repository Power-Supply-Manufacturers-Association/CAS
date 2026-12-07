// Minimal dependency-free unit tests for cas_to_cias.
#include "CasConverter.hpp"
#include "Fidelity.hpp"
#include <nlohmann/json.hpp>
#include <optional>
#include <vector>
#include <iostream>

using nlohmann::json;
using PEAS::Fidelity;

#include <catch2/catch_test_macros.hpp>
#define CHECK_MSG(cond, ...) do { INFO(__VA_ARGS__); CHECK(cond); } while (0)

// ABT #3021 (WP0 A part 2) helper. Non-aborting: the reason enum of the CasConversionError the call throws, or an
// empty optional when it does not throw one (that fails the CHECK it feeds and the test case goes on).
template <class F>
static std::optional<CAS::CasErrorReason> refusal(F&& f) {
    try {
        f();
    } catch (const CAS::CasConversionError& e) {
        return e.reason();
    } catch (const std::exception&) {
        return std::nullopt;
    }
    return std::nullopt;
}

// The emitted C atom is a PEAS requirements seed ({capacitor:{}, inputs.designRequirements.capacitance})
// since ac3e63c (2026-07-04): the shape CIAS, Kirchhoff's passive_atom_value and
// validate_cias_structure ("has no inputs") read.
static double leaf_capacitance(const json& leaf) {
    return leaf.at("components").at(0).at("data").at("inputs").at("designRequirements")
               .at("capacitance").at("nominal").get<double>();
}

TEST_CASE("CAS cas_to_cias", "[cas]") {
    // ideal: value from designRequirements.capacitance
    json idealDoc = json::parse(R"({
        "inputs": { "designRequirements": { "capacitance": { "nominal": 1e-7 }, "ratedVoltage": 50 } }
    })");
    json leaf = CAS::cas_to_cias(idealDoc, Fidelity(Fidelity::Origin::REQUIREMENTS));
    CHECK_MSG(leaf.at("ports").size() == 2, "ideal: 2 ports");
    CHECK_MSG(leaf.at("components").at(0).at("name") == "C", "ideal: component C");
    CHECK_MSG(leaf_capacitance(leaf) == 1e-7, "ideal: value from designRequirements (1e-7)");

    // real: value from electrical.capacitance, not modelParams (stored OFF)
    json realDoc = json::parse(R"({
        "capacitor": { "manufacturerInfo": { "name": "Murata", "datasheetInfo": {
            "part": { "partNumber": "GRM188", "technology": "ceramic-class-2" },
            "electrical": { "capacitance": { "nominal": 2.2e-6 }, "ratedVoltage": 25 },
            "mechanical": { "shape": { "assembly": "SMT", "shapeType": "chip" } },
            "modelParams": { "cs": 2.3e-6 } } } }
    })");
    // ABT #3021 (Alf 2026-12-07, "assertions follow the new rule"; fixture unchanged): at DATASHEET an unstated ESR is
    // not zero ESR (proposal §12.2), so this part (no electrical.esr, no modelParams.rs) is refused, with and
    // without stored model params. Was: lowered, C 2.2 uF (electrical) / 2.3 uF (modelParams.cs).
    CHECK(refusal([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::DATASHEET)); })
          == CAS::CasErrorReason::EsrMissing);
    CHECK(refusal([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::DATASHEET, true)); })
          == CAS::CasErrorReason::EsrMissing);

    bool threw = false;
    try { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::MKF_MODEL)); }
    catch (const std::exception&) { threw = true; }
    CHECK_MSG(threw, "MKF_MODEL origin throws for CAS");
}

TEST_CASE("CAS real capacitor with ESR -> multi-atom (C + series R)", "[cas][real][esr]") {
    json doc = json::parse(R"({
        "capacitor": { "manufacturerInfo": { "name": "Nichicon", "datasheetInfo": {
            "part": { "partNumber": "UPW1V101", "technology": "aluminum-electrolytic-wet" },
            "electrical": { "capacitance": { "nominal": 1e-4 }, "ratedVoltage": 35, "esr": 0.085 },
            "mechanical": { "shape": { "assembly": "THT", "shapeType": "radial" } } } } }
    })");
    json leaf = CAS::cas_to_cias(doc, Fidelity(Fidelity::Origin::DATASHEET));

    REQUIRE(leaf.at("components").size() == 2);
    CHECK_MSG(leaf.at("components").at(0).at("name") == "C", "atom0 = C");
    CHECK_MSG(leaf.at("components").at(1).at("name") == "Resr", "atom1 = Resr (the ESR)");
    double esr = leaf.at("components").at(1).at("data").at("inputs").at("designRequirements")
                     .at("resistance").at("nominal").get<double>();
    CHECK_MSG(esr == 0.085, "ESR resistor value = 0.085 Ohm");

    // C and ESR share an internal node (series), and ports 1/2 are still exposed.
    bool series = false;
    for (const auto& conn : leaf.at("connections")) {
        bool c2 = false, r1 = false, port = false;
        for (const auto& ep : conn.at("endpoints")) {
            if (ep.contains("component") && ep.at("component") == "C"    && ep.at("pin") == "2") c2 = true;
            if (ep.contains("component") && ep.at("component") == "Resr" && ep.at("pin") == "1") r1 = true;
            if (ep.contains("port")) port = true;
        }
        if (c2 && r1 && !port) series = true;
    }
    CHECK_MSG(series, "C and ESR wired in series via an internal node");

    // ABT #3021: an ESR-less real cap is refused at DATASHEET (EsrMissing). Was: a single C atom.
    json noEsr = json::parse(R"({
        "capacitor": { "manufacturerInfo": { "name": "TDK", "datasheetInfo": {
            "part": { "partNumber": "C3216", "technology": "ceramic-class-1" },
            "electrical": { "capacitance": { "nominal": 1e-7 }, "ratedVoltage": 50 },
            "mechanical": { "shape": { "assembly": "SMT", "shapeType": "chip" } } } } }
    })");
    CHECK(refusal([&] { CAS::cas_to_cias(noEsr, Fidelity(Fidelity::Origin::DATASHEET)); })
          == CAS::CasErrorReason::EsrMissing);
}

// WP0 A: every refusal of cas_to_cias carries a reason enum (and the field it names); the assertions
// are on the enum, never on the message text.
namespace {
// Non-aborting: a call that does not throw a CasConversionError leaves an empty optional, which fails its own CHECK, and
// the test case goes on, so every refusal below is checked on its own.
template <class F>
std::optional<CAS::CasConversionError> catch_error(F&& f) {
    try {
        f();
    } catch (const CAS::CasConversionError& e) {
        return e;
    } catch (const std::exception&) {
        return std::nullopt;   // an untyped refusal fails the CHECK on the reason, not the whole test case
    }
    return std::nullopt;
}
auto reason_of(const std::optional<CAS::CasConversionError>& e) -> std::optional<decltype(e->reason())> {
    if (!e) return std::nullopt;
    return e->reason();
}
std::optional<std::vector<std::string>> fields_of(const std::optional<CAS::CasConversionError>& e) {
    if (!e) return std::nullopt;
    return e->fields();
}
} // namespace

TEST_CASE("CAS refusals carry a reason enum", "[cas][typed]") {
    const json realDoc = json::parse(R"({
        "capacitor": { "manufacturerInfo": { "name": "TDK", "datasheetInfo": {
            "part": { "partNumber": "C3216", "technology": "ceramic-class-1" },
            "electrical": { "capacitance": { "nominal": 1e-7 }, "ratedVoltage": 50 },
            "mechanical": { "shape": { "assembly": "SMT", "shapeType": "chip" } } } } }
    })");
    auto mkf = catch_error([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::MKF_MODEL)); });
    CHECK(reason_of(mkf) == CAS::CasErrorReason::OriginNotSupported);

    auto noInputs = catch_error([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::REQUIREMENTS)); });
    CHECK(reason_of(noInputs) == CAS::CasErrorReason::MissingField);
    CHECK(fields_of(noInputs) == std::vector<std::string>{"inputs.designRequirements"});

    const json idealDoc = json::parse(R"({ "inputs": { "designRequirements": { "capacitance": { "nominal": 1e-7 } } } })");
    auto noPart = catch_error([&] { CAS::cas_to_cias(idealDoc, Fidelity(Fidelity::Origin::DATASHEET)); });
    CHECK(reason_of(noPart) == CAS::CasErrorReason::MissingField);
    CHECK(fields_of(noPart) == std::vector<std::string>{"capacitor"});

    const json seed = json::parse(R"({ "capacitor": {} })");
    auto noMfr = catch_error([&] { CAS::cas_to_cias(seed, Fidelity(Fidelity::Origin::DATASHEET)); });
    CHECK(reason_of(noMfr) == CAS::CasErrorReason::MissingField);
    CHECK(fields_of(noMfr) == std::vector<std::string>{"manufacturerInfo"});
}

// ABT #3021 (WP0 A part 2): DATASHEET ESR. Nichicon UBY1H102MHL as TAS holds it (TAS/data/capacitors.ndjson,
// verbatim, 2026-12-07): electrical.esr 0.039 Ohm at 100 kHz, provenance "valuesReadFromSource" from the Nichicon
// product page https://www.nichicon.com/en-us/part/uby1h102mhl/4851/ ("ESR 39 mOhm at 20 C / 100 kHz"); the record
// also states modelParams.rs 0.022 Ohm and modelParams.cs 1 mF.
static const char* kUBY1H102MHL = R"JSON({"capacitor":{"manufacturerInfo":{"datasheetInfo":{"part":{"partNumber":"UBY1H102MHL","series":"UBY","technology":"aluminum-electrolytic-wet","case":"16x20"},"electrical":{"capacitance":{"nominal":0.001,"minimum":0.0008,"maximum":0.0012},"capacitanceDriftLongTermPercent":20,"capacitanceMinimumLongTerm":0.00064,"ratedVoltage":50,"dissipationFactor":0.1,"dissipationFactorFrequency":120,"leakageCurrent":0.0015,"esr":0.039,"esrFrequency":100000,"rippleCurrentFrequencyPoints":{"xData":[120,1000,10000,100000],"yData":[0.5,0.65,0.85,1.0]},"rippleCurrentTemperaturePoints":{"xData":[85,105,125,135],"yData":[1.5,1.2,1.0,1.0]},"thermalResistance":12,"voltageRatedDcMax":50},"thermal":{"temperature":{"minimum":-40,"nominal":25,"maximum":135}},"mechanical":{"dimensions":{"diameter":{"nominal":0.016},"height":{"nominal":0.02},"pitch":{"nominal":0.0075},"pinDiameter":{"nominal":0.0008},"pinLength":{"nominal":0.003}},"shape":{"assembly":"THT","shapeType":"Radial Cylindrical"},"pinout":[{"pin":"1","name":"+","function":"anode"},{"pin":"2","name":"-","function":"cathode"}],"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00375,"y":0.0,"shape":"round","width":0.0017,"drill":0.0011,"plated":true},{"id":"2","x":0.00375,"y":0.0,"shape":"round","width":0.0017,"drill":0.0011,"plated":true}]}},"lifetime":{"lifetimeEndurance":3000,"maxLifetime":20,"deltaT0":10,"endDefinitionC":-20,"endDefinitionEsr":200,"usefulLifeComment":"4000h at 135C rated voltage and ripple current. AEC-Q200 compliant."},"modelParams":{"rs":0.022,"cs":0.001,"ls":1.8e-08,"riso":5000000.0},"factors":{"rippleCurrentFrequencyFactorFrequency":[120,1000,10000,100000],"rippleCurrentFrequencyFactorAmplitude":[0.5,0.65,0.85,1.0],"rippleCurrentTemperatureFactorTemperature":[85,105,125,135],"rippleCurrentTemperatureFactorAmplitude":[1.5,1.2,1.0,1.0]},"provenance":[{"source":"manufacturerDatasheet","verification":"sourceUnreachable","verificationDate":"2026-09-07","sourceName":"Nichicon datasheet","sourceUrl":"https://www.nichicon.co.jp/english/products/pdfs/UBY1H102MHL.pdf"},{"source":"derived","sourceName":"Capacitor polarity convention","retrievedDate":"2026-08-02","fields":["mechanical.pinout"],"derivation":"polarity from the capacitor technology"},{"source":"derived","sourceName":"Nichicon case code","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"]},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["electrical.dissipationFactor"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"tan d 0.10 at 20 °C, 120 Hz"},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["electrical.leakageCurrent"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"leakage current 1500 µA max"},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["electrical.esr"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"ESR 39 mΩ at 20 °C / 100 kHz"},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["lifetime.lifetimeEndurance"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"endurance 3000 h"}]},"datasheetUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","name":"Nichicon","reference":"UBY1H102MHL"}}})JSON";

static double atom_value(const json& leaf, const char* comp, const char* family, const char* key) {
    for (const auto& c : leaf.at("components"))
        if (c.at("name") == comp) {
            CHECK(c.at("data").contains(family));
            return c.at("data").at("inputs").at("designRequirements").at(key).at("nominal").get<double>();
        }
    throw std::runtime_error(std::string("no component ") + comp);
}

TEST_CASE("CAS DATASHEET Nichicon UBY1H102MHL -> C in series with its stated ESR", "[cas][wp0a2][esr]") {
    const json doc = json::parse(kUBY1H102MHL);
    // The atoms carry their value in inputs.designRequirements (as cas_to_cias writes them on main and the CIAS
    // emitter reads them).
    json leaf = CAS::cas_to_cias(doc, Fidelity(Fidelity::Origin::DATASHEET));
    REQUIRE(leaf.at("components").size() == 2);
    CHECK(atom_value(leaf, "C", "capacitor", "capacitance") == 1e-3);
    CHECK(atom_value(leaf, "Resr", "resistor", "resistance") == 0.039);
    // allowStoredModelParams: modelParams.rs replaces the scalar ESR, modelParams.cs the capacitance.
    json stored = CAS::cas_to_cias(doc, Fidelity(Fidelity::Origin::DATASHEET, true));
    REQUIRE(stored.at("components").size() == 2);
    CHECK(atom_value(stored, "Resr", "resistor", "resistance") == 0.022);
    CHECK(atom_value(stored, "C", "capacitor", "capacitance") == 1e-3);
}

TEST_CASE("CAS DATASHEET ESR refusals carry a reason enum", "[cas][wp0a2][typed]") {
    // TEST INPUTS on the UBY1H102MHL record: the ESR removed, zero, negative.
    const Fidelity real(Fidelity::Origin::DATASHEET);
    auto with_esr = [](const json* esr) {
        json d = json::parse(kUBY1H102MHL);
        json& el = d["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        if (esr) el["esr"] = *esr; else el.erase("esr");
        return d;
    };
    auto fields = [&](const json& d, const Fidelity& f) -> std::optional<std::vector<std::string>> {
        try { CAS::cas_to_cias(d, f); } catch (const CAS::CasConversionError& e) { return e.fields(); }
        catch (const std::exception&) {}
        return std::nullopt;
    };
    const json noEsr = with_esr(nullptr);
    CHECK(refusal([&] { CAS::cas_to_cias(noEsr, real); }) == CAS::CasErrorReason::EsrMissing);
    CHECK(fields(noEsr, real) == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.esr"});
    // with stored params allowed, modelParams.rs stands in for the missing scalar
    CHECK(CAS::cas_to_cias(noEsr, Fidelity(Fidelity::Origin::DATASHEET, true)).at("components").size() == 2);
    const json zero = 0.0, negative = -0.01;
    CHECK(refusal([&] { CAS::cas_to_cias(with_esr(&zero), real); }) == CAS::CasErrorReason::InvalidValue);
    CHECK(fields(with_esr(&zero), real) == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.esr"});
    CHECK(refusal([&] { CAS::cas_to_cias(with_esr(&negative), real); }) == CAS::CasErrorReason::InvalidValue);
    // a non-positive stored rs is refused too, naming modelParams.rs
    json badRs = json::parse(kUBY1H102MHL);
    badRs["capacitor"]["manufacturerInfo"]["datasheetInfo"]["modelParams"]["rs"] = 0.0;
    CHECK(refusal([&] { CAS::cas_to_cias(badRs, Fidelity(Fidelity::Origin::DATASHEET, true)); })
          == CAS::CasErrorReason::InvalidValue);
    CHECK(fields(badRs, Fidelity(Fidelity::Origin::DATASHEET, true))
          == std::vector<std::string>{"manufacturerInfo.datasheetInfo.modelParams.rs"});
}
