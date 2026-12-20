// Minimal dependency-free unit tests for cas_to_cias.
#include "CasConverter.hpp"
#include "Fidelity.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <optional>
#include <vector>
#include <iostream>

using nlohmann::json;
using PEAS::Fidelity;

#include <catch2/catch_test_macros.hpp>
#define CHECK_MSG(cond, ...) do { INFO(__VA_ARGS__); CHECK(cond); } while (0)

// Every lowering states its request (decision (c) of 2026-12-08, no default): the switching frequency esrPoints is
// read at. The tests written before the request existed state 100 kHz here.
static const CAS::CasLoweringRequest kFsw = CAS::CasLoweringRequest::at_switching_frequency(100e3);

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
    json leaf = CAS::cas_to_cias(idealDoc, Fidelity(Fidelity::Origin::REQUIREMENTS), kFsw);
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
    CHECK(refusal([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::DATASHEET), kFsw); })
          == CAS::CasErrorReason::EsrMissing);
    CHECK(refusal([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::DATASHEET, true), kFsw); })
          == CAS::CasErrorReason::EsrMissing);

    bool threw = false;
    try { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::MKF_MODEL), kFsw); }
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
    json leaf = CAS::cas_to_cias(doc, Fidelity(Fidelity::Origin::DATASHEET), kFsw);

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
    CHECK(refusal([&] { CAS::cas_to_cias(noEsr, Fidelity(Fidelity::Origin::DATASHEET), kFsw); })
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
    auto mkf = catch_error([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::MKF_MODEL), kFsw); });
    CHECK(reason_of(mkf) == CAS::CasErrorReason::OriginNotSupported);

    auto noInputs = catch_error([&] { CAS::cas_to_cias(realDoc, Fidelity(Fidelity::Origin::REQUIREMENTS), kFsw); });
    CHECK(reason_of(noInputs) == CAS::CasErrorReason::MissingField);
    CHECK(fields_of(noInputs) == std::vector<std::string>{"inputs.designRequirements"});

    const json idealDoc = json::parse(R"({ "inputs": { "designRequirements": { "capacitance": { "nominal": 1e-7 } } } })");
    auto noPart = catch_error([&] { CAS::cas_to_cias(idealDoc, Fidelity(Fidelity::Origin::DATASHEET), kFsw); });
    CHECK(reason_of(noPart) == CAS::CasErrorReason::MissingField);
    CHECK(fields_of(noPart) == std::vector<std::string>{"capacitor"});

    const json seed = json::parse(R"({ "capacitor": {} })");
    auto noMfr = catch_error([&] { CAS::cas_to_cias(seed, Fidelity(Fidelity::Origin::DATASHEET), kFsw); });
    CHECK(reason_of(noMfr) == CAS::CasErrorReason::MissingField);
    CHECK(fields_of(noMfr) == std::vector<std::string>{"manufacturerInfo"});
}

// ABT #3021 (WP0 A part 2): DATASHEET ESR. Nichicon UBY1H102MHL as TAS holds it (TAS/data/capacitors.ndjson,
// verbatim, 2026-12-07): electrical.esr 0.039 Ohm at 100 kHz, provenance "valuesReadFromSource" from the Nichicon
// product page https://www.nichicon.com/en-us/part/uby1h102mhl/4851/ ("ESR 39 mOhm at 20 C / 100 kHz"); the record
// also states modelParams.rs 0.022 Ohm and modelParams.cs 1 mF.
static const char* kUBY1H102MHL = R"JSON({"capacitor":{"manufacturerInfo":{"datasheetInfo":{"part":{"partNumber":"UBY1H102MHL","series":"UBY","technology":"aluminum-electrolytic-wet","case":"16x20"},"electrical":{"capacitance":{"nominal":0.001,"minimum":0.0008,"maximum":0.0012},"capacitanceDriftLongTermPercent":20,"capacitanceMinimumLongTerm":0.00064,"ratedVoltage":50,"dissipationFactor":{"nominal":0.1},"dissipationFactorFrequency":120,"leakageCurrent":0.0015,"esr":0.039,"esrFrequency":100000,"rippleCurrentFrequencyPoints":{"xData":[120,1000,10000,100000],"yData":[0.5,0.65,0.85,1.0]},"rippleCurrentTemperaturePoints":{"xData":[85,105,125,135],"yData":[1.5,1.2,1.0,1.0]},"thermalResistance":12,"voltageRatedDcMax":50},"thermal":{"temperature":{"minimum":-40,"nominal":25,"maximum":135}},"mechanical":{"dimensions":{"diameter":{"nominal":0.016},"height":{"nominal":0.02},"pitch":{"nominal":0.0075},"pinDiameter":{"nominal":0.0008},"pinLength":{"nominal":0.003}},"shape":{"assembly":"THT","shapeType":"Radial Cylindrical"},"pinout":[{"pin":"1","name":"+","function":"anode"},{"pin":"2","name":"-","function":"cathode"}],"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00375,"y":0.0,"shape":"round","width":0.0017,"drill":0.0011,"plated":true},{"id":"2","x":0.00375,"y":0.0,"shape":"round","width":0.0017,"drill":0.0011,"plated":true}]}},"lifetime":{"lifetimeEndurance":3000,"maxLifetime":20,"deltaT0":10,"endDefinitionC":-20,"endDefinitionEsr":200,"usefulLifeComment":"4000h at 135C rated voltage and ripple current. AEC-Q200 compliant."},"modelParams":{"rs":0.022,"cs":0.001,"ls":1.8e-08,"riso":5000000.0},"factors":{"rippleCurrentFrequencyFactorFrequency":[120,1000,10000,100000],"rippleCurrentFrequencyFactorAmplitude":[0.5,0.65,0.85,1.0],"rippleCurrentTemperatureFactorTemperature":[85,105,125,135],"rippleCurrentTemperatureFactorAmplitude":[1.5,1.2,1.0,1.0]},"provenance":[{"source":"manufacturerDatasheet","verification":"sourceUnreachable","verificationDate":"2026-09-07","sourceName":"Nichicon datasheet","sourceUrl":"https://www.nichicon.co.jp/english/products/pdfs/UBY1H102MHL.pdf"},{"source":"derived","sourceName":"Capacitor polarity convention","retrievedDate":"2026-08-02","fields":["mechanical.pinout"],"derivation":"polarity from the capacitor technology"},{"source":"derived","sourceName":"Nichicon case code","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"]},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["electrical.dissipationFactor"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"tan d 0.10 at 20 °C, 120 Hz"},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["electrical.leakageCurrent"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"leakage current 1500 µA max"},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["electrical.esr"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"ESR 39 mΩ at 20 °C / 100 kHz"},{"source":"manufacturerParametric","sourceName":"Nichicon UBY1H102MHL product page","sourceUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","retrievedDate":"2026-11-20","fields":["lifetime.lifetimeEndurance"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"endurance 3000 h"}]},"datasheetUrl":"https://www.nichicon.com/en-us/part/uby1h102mhl/4851/","name":"Nichicon","reference":"UBY1H102MHL"}}})JSON";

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
    json leaf = CAS::cas_to_cias(doc, Fidelity(Fidelity::Origin::DATASHEET), kFsw);
    REQUIRE(leaf.at("components").size() == 2);
    CHECK(atom_value(leaf, "C", "capacitor", "capacitance") == 1e-3);
    // Alf 2026-12-14: a wet electrolytic's ESR stated near 100 kHz comes ahead of the 120 Hz loss figure (from
    // 2026-12-08 to then: DF 0.1 at 120 Hz, 0.1326291192 Ohm, ESR_FROM_DF at 120 Hz).
    CHECK(atom_value(leaf, "Resr", "resistor", "resistance") == 0.039);
    const CAS::CasLowering low = CAS::cas_lower(doc, Fidelity(Fidelity::Origin::DATASHEET), kFsw);
    CHECK(low.esrSource == std::optional<CAS::EsrSource>(CAS::EsrSource::SCALAR_ESR));
    CHECK(low.esrFrequency == std::optional<double>(100e3));
    // allowStoredModelParams: modelParams.rs replaces the ESR, modelParams.cs the capacitance.
    json stored = CAS::cas_to_cias(doc, Fidelity(Fidelity::Origin::DATASHEET, true), kFsw);
    REQUIRE(stored.at("components").size() == 2);
    CHECK(atom_value(stored, "Resr", "resistor", "resistance") == 0.022);
    CHECK(atom_value(stored, "C", "capacitor", "capacitance") == 1e-3);
}

TEST_CASE("CAS DATASHEET ESR refusals carry a reason enum", "[cas][wp0a2][typed]") {
    // TEST INPUTS on the UBY1H102MHL record: the ESR removed, zero, negative. The dissipationFactor is removed too
    // (Alf 2026-12-08): decision (c) reads DF ahead of the scalar esr, so with DF present a missing / zero /
    // negative esr is never reached; without it the case still guards that a missing ESR is refused.
    const Fidelity real(Fidelity::Origin::DATASHEET);
    auto with_esr = [](const json* esr) {
        json d = json::parse(kUBY1H102MHL);
        json& el = d["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"];
        el.erase("dissipationFactor");
        if (esr) el["esr"] = *esr; else el.erase("esr");
        return d;
    };
    auto fields = [&](const json& d, const Fidelity& f) -> std::optional<std::vector<std::string>> {
        try { CAS::cas_to_cias(d, f, kFsw); } catch (const CAS::CasConversionError& e) { return e.fields(); }
        catch (const std::exception&) {}
        return std::nullopt;
    };
    const json noEsr = with_esr(nullptr);
    CHECK(refusal([&] { CAS::cas_to_cias(noEsr, real, kFsw); }) == CAS::CasErrorReason::EsrMissing);
    // wp0a3 (Alf, 2026-12-08): the refusal names every field that would have supplied the ESR, in the order tried.
    // Was {"...electrical.esr"} before decision (c).
    CHECK(fields(noEsr, real) == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.esrPoints",
                                                           "manufacturerInfo.datasheetInfo.electrical.dissipationFactor",
                                                           "manufacturerInfo.datasheetInfo.electrical.esr"});
    // with stored params allowed, modelParams.rs stands in for the missing scalar
    CHECK(CAS::cas_to_cias(noEsr, Fidelity(Fidelity::Origin::DATASHEET, true), kFsw).at("components").size() == 2);
    const json zero = 0.0, negative = -0.01;
    CHECK(refusal([&] { CAS::cas_to_cias(with_esr(&zero), real, kFsw); }) == CAS::CasErrorReason::InvalidValue);
    CHECK(fields(with_esr(&zero), real) == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.esr"});
    CHECK(refusal([&] { CAS::cas_to_cias(with_esr(&negative), real, kFsw); }) == CAS::CasErrorReason::InvalidValue);
    // a non-positive stored rs is refused too, naming modelParams.rs
    json badRs = json::parse(kUBY1H102MHL);
    badRs["capacitor"]["manufacturerInfo"]["datasheetInfo"]["modelParams"]["rs"] = 0.0;
    CHECK(refusal([&] { CAS::cas_to_cias(badRs, Fidelity(Fidelity::Origin::DATASHEET, true), kFsw); })
          == CAS::CasErrorReason::InvalidValue);
    CHECK(fields(badRs, Fidelity(Fidelity::Origin::DATASHEET, true))
          == std::vector<std::string>{"manufacturerInfo.datasheetInfo.modelParams.rs"});
}

// ═══ Decision (c) of 2026-12-08: ESR order, esrPoints at the switching frequency, DF at its frequency ═══

// Murata GRM158C80G226ME01J as TAS holds it (TAS/data/capacitors.ndjson at TAS 5a2afad, verbatim): electrical.esrPoints
// 101 points 100 Hz .. 6 GHz (provenance manufacturerParametric, valuesReadFromSource 2026-12-07, Murata SimSurfing data)
// and also the scalar esr 0.00460761 Ohm at 98761.6 Hz.
static const char* kGRM158 = R"JSON({"capacitor":{"manufacturerInfo":{"name":"Murata","reference":"GRM158C80G226ME01J","status":"production","datasheetInfo":{"part":{"partNumber":"GRM158C80G226ME01J","technology":"ceramic-class-2","case":"0402","series":"","dielectricCode":"X6S"},"electrical":{"capacitance":{"nominal":2.2e-05,"minimum":1.76e-05,"maximum":2.6399999999999998e-05},"ratedVoltage":4.0,"capacitanceBiasPoints":[{"voltage":0.0,"capacitance":1.9381e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.02,"capacitance":1.9395930410506444e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.04,"capacitance":1.9405335663428776e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.06,"capacitance":1.940930074591679e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.08,"capacitance":1.940791466859632e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.1,"capacitance":1.9401270212828207e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.12,"capacitance":1.9389463678931886e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.14,"capacitance":1.9372594635979417e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.16,"capacitance":1.9350765673734033e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.18,"capacitance":1.9324082157274168e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.2,"capacitance":1.9292651984811186e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.22,"capacitance":1.9256585349175777e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.24,"capacitance":1.9215994503414768e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.26,"capacitance":1.9170993530907106e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.28,"capacitance":1.912169812037487e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.3,"capacitance":1.906822534613275e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.32,"capacitance":1.9010693453887634e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.34,"capacitance":1.894922165236831e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.36,"capacitance":1.888392991103476e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.38,"capacitance":1.8814938764086845e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.4,"capacitance":1.874236912096257e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.42,"capacitance":1.8666342083488568e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.44,"capacitance":1.858697876981789e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.46,"capacitance":1.8504400145264136e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.48,"capacitance":1.8418726860115898e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.5,"capacitance":1.8330079094491518e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.52,"capacitance":1.8238576410271202e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.54,"capacitance":1.8144337610121945e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.56,"capacitance":1.8047480603610022e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.58,"capacitance":1.79481222803766e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.6,"capacitance":1.7846378390333662e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.62,"capacitance":1.774236343082046e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.64,"capacitance":1.7636190540644886e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.66,"capacitance":1.7527971400919352e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.68,"capacitance":1.7417816142587234e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.7000000000000001,"capacitance":1.7305833260523482e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.72,"capacitance":1.7192129534081534e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.74,"capacitance":1.7076809953948502e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.76,"capacitance":1.6959977655161158e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.78,"capacitance":1.6841733856127146e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.8,"capacitance":1.6722177803488367e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.8200000000000001,"capacitance":1.6601406722657326e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.84,"capacitance":1.647951577385149e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.86,"capacitance":1.6356598013446445e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.88,"capacitance":1.623274436046449e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.9,"capacitance":1.6108043568012603e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.92,"capacitance":1.5982582199481242e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.9400000000000001,"capacitance":1.5856444609314025e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.96,"capacitance":1.572971292815732e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":0.98,"capacitance":1.56024670521986e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.0,"capacitance":1.5474784636502616e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.02,"capacitance":1.5346741092155388e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.04,"capacitance":1.521840958702726e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.06,"capacitance":1.5089861049968174e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.08,"capacitance":1.496116417825046e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.1,"capacitance":1.4832385448077191e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.12,"capacitance":1.4703589127976984e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.1400000000000001,"capacitance":1.4574837294909634e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.16,"capacitance":1.4446189852910393e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.18,"capacitance":1.431770455410468e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.2,"capacitance":1.4189437021929091e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.22,"capacitance":1.4061440776398829e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.24,"capacitance":1.3933767261266149e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.26,"capacitance":1.3806465872919123e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.28,"capacitance":1.367958399087458e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.3,"capacitance":1.355316700972413e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.32,"capacitance":1.3427258372396901e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.34,"capacitance":1.330189960460774e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.36,"capacitance":1.317713035036448e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.3800000000000001,"capacitance":1.3052988408413118e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.4000000000000001,"capacitance":1.2929509769504457e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.42,"capacitance":1.2806728654371128e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.44,"capacitance":1.2684677552308614e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.46,"capacitance":1.2563387260258969e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.48,"capacitance":1.2442886922300824e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.5,"capacitance":1.2323204069453959e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.52,"capacitance":1.2204364659711663e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.54,"capacitance":1.2086393118218582e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.56,"capacitance":1.1969312377516452e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.58,"capacitance":1.1853143917784508e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.6,"capacitance":1.1737907807005739e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.62,"capacitance":1.162362274099446e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.6400000000000001,"capacitance":1.151030608322474e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.6600000000000001,"capacitance":1.139797390440329e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.68,"capacitance":1.1286641021734271e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.7,"capacitance":1.117632103782733e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.72,"capacitance":1.106702637920368e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.74,"capacitance":1.0958768334358699e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.76,"capacitance":1.0851557091342827e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.78,"capacitance":1.0745401774825784e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.8,"capacitance":1.0640310482612285e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.82,"capacitance":1.0536290321580467e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.84,"capacitance":1.0433347443016996e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.86,"capacitance":1.0331487077325694e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.8800000000000001,"capacitance":1.023071356808899e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.9000000000000001,"capacitance":1.0131030405464169e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.92,"capacitance":1.0032440258898588e-05,"temperature":25.0,"acVoltage":0.5},{"voltage":1.94,"capacitance":9.934945009150426e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":1.96,"capacitance":9.838545779603523e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":1.98,"capacitance":9.743242966866984e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.0,"capacitance":9.649036270652164e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.02,"capacitance":9.555924722921247e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.04,"capacitance":9.463906716303616e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.06,"capacitance":9.372980031777524e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.08,"capacitance":9.283141865616276e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.1,"capacitance":9.194388855599395e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.12,"capacitance":9.10671710649062e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.14,"capacitance":9.020122214785774e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.16,"capacitance":8.934599292734652e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.18,"capacitance":8.85014299164218e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.2,"capacitance":8.766747524454982e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.22,"capacitance":8.684406687640456e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.24,"capacitance":8.603113882366301e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.2600000000000002,"capacitance":8.522862134988976e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.2800000000000002,"capacitance":8.44364411686067e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.3000000000000003,"capacitance":8.365452163464469e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.32,"capacitance":8.288278292888448e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.34,"capacitance":8.212114223649574e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.36,"capacitance":8.13695139187893e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.38,"capacitance":8.062780967880161e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.4,"capacitance":7.989593872073323e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.42,"capacitance":7.917380790336658e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.44,"capacitance":7.846132188759161e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.46,"capacitance":7.775838327816879e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.48,"capacitance":7.706489275986202e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.5,"capacitance":7.638074922807523e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.52,"capacitance":7.570584991412644e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.54,"capacitance":7.504009050529679e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.56,"capacitance":7.438336525978878e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.58,"capacitance":7.373556711673229e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.6,"capacitance":7.3096587801373824e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.62,"capacitance":7.246631792558603e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.64,"capacitance":7.184464708383386e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.66,"capacitance":7.123146394473312e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.68,"capacitance":7.0626656338336264e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.7,"capacitance":7.003011133927997e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.72,"capacitance":6.944171534592721e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.74,"capacitance":6.886135415563641e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.7600000000000002,"capacitance":6.828891303628774e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.7800000000000002,"capacitance":6.7724276794197225e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.8000000000000003,"capacitance":6.716732983854518e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.82,"capacitance":6.66179562424467e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.84,"capacitance":6.607603980078786e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.86,"capacitance":6.554146408495258e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.88,"capacitance":6.501411249455925e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.9,"capacitance":6.449386830632934e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.92,"capacitance":6.398061472020391e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.94,"capacitance":6.3474234902825734e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.96,"capacitance":6.297461202849984e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":2.98,"capacitance":6.24816293177463e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.0,"capacitance":6.199517007355484e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.02,"capacitance":6.151511771545037e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.04,"capacitance":6.104135581147643e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.06,"capacitance":6.057376810820099e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.08,"capacitance":6.011223855884844e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.1,"capacitance":5.96566513496585e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.12,"capacitance":5.920689092457182e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.14,"capacitance":5.876284200833985e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.16,"capacitance":5.832438962815489e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.18,"capacitance":5.789141913389471e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.2,"capacitance":5.746381621707341e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.22,"capacitance":5.70414669285905e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.24,"capacitance":5.6624257695365555e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.2600000000000002,"capacitance":5.6212075335948185e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.2800000000000002,"capacitance":5.580480707518584e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.3000000000000003,"capacitance":5.540234055803705e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.3200000000000003,"capacitance":5.500456386261035e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.34,"capacitance":5.461136551251064e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.36,"capacitance":5.42226344885732e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.38,"capacitance":5.383826024006203e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.4,"capacitance":5.345813269541035e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.42,"capacitance":5.308214227257804e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.44,"capacitance":5.271017988909924e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.46,"capacitance":5.234213697189294e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.48,"capacitance":5.197790546690752e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.5,"capacitance":5.161737784866819e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.52,"capacitance":5.126044712979617e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.54,"capacitance":5.0907006870565774e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.56,"capacitance":5.055695118856548e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.58,"capacitance":5.02101747685259e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.6,"capacitance":4.986657287237909e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.62,"capacitance":4.952604134960853e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.64,"capacitance":4.918847664795108e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.66,"capacitance":4.885377582450914e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.68,"capacitance":4.852183655732915e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.7,"capacitance":4.81925571575039e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.72,"capacitance":4.786583658185067e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.74,"capacitance":4.754157444621973e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.7600000000000002,"capacitance":4.721967103948264e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.7800000000000002,"capacitance":4.690002733825209e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.8000000000000003,"capacitance":4.6582545022377785e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.8200000000000003,"capacitance":4.626712649126836e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.84,"capacitance":4.5953674881081186e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.86,"capacitance":4.564209408282319e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.88,"capacitance":4.5332288761404366e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.9,"capacitance":4.50241643756819e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.92,"capacitance":4.471762719953199e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.94,"capacitance":4.441258434398419e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.96,"capacitance":4.410894378045092e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":3.98,"capacitance":4.380661436508153e-06,"temperature":25.0,"acVoltage":0.5},{"voltage":4.0,"capacitance":4.350550586427045e-06,"temperature":25.0,"acVoltage":0.5}],"impedancePoints":{"xLabel":"Frequency [Hz]","xData":[99.99999999999999,104.57921513303334,109.3681223784127,114.37632398907938,119.61386192579457,125.09123799230618,130.8194348925486,136.8099382520969,143.0747596480305,149.6264606933842,156.47817822447783,163.643650641628,171.13724545605763,178.97398809823787,187.1695920454257,195.74049032880657,204.70386848341695,214.07769900691426,223.88077739628844,234.132759834772,244.85420260451446,256.06660330404856,267.79244395319193,280.0552360718164,292.87956782286926,306.2911533141767,320.3168841578819,334.9848833909005,350.32456186451077,366.36667721614316,383.1433955416162,400.6883558914757,419.03673772076064,438.22533142743896,458.2926121209498,479.2788167687661,501.22602487566456,524.1782428574726,548.1814922784702,573.2839021293738,599.5358053309263,626.9898396565933,655.7010532767296,685.7270151358366,717.1279303842347,749.9667610955984,784.3093525124082,820.224565072452,857.7844124811066,897.0642061062426,938.142705985285,981.1022787472119,1026.0290627661395,1073.0131408776467,1122.1487210041523,1173.5343250515148,1227.2729864556143,1283.4724567750195,1342.245421743976,1403.7097272189235,1467.9886154715934,1535.2109723024755,1605.5115854701385,1679.031414954591,1755.9178755965756,1836.3251326795319,1920.4144110468878,2008.3543183744998,2100.3211832464335,2196.4994087119585,2297.081842032684,2402.270161361206,2512.2752801266033,2627.3177699376165,2747.628302851474,2873.448113895156,3005.0294847665045,3142.6362496850466,3286.544324406816,3437.0422594639017,3594.431818738024,3759.028584528241,3931.162590326006,4111.17898256636,4299.438712682124,4496.31926084876,4702.215392871039,4917.539951729213,5142.724685371758,5378.221112414542,5624.501427482223,5882.059448007166,6151.41160438433,6433.097975467465,6727.68337148293,7035.758466532444,7357.940982955574,7694.876929926739,8047.241898770236,8415.742417590522,8801.117367933934,9204.139466322391,9625.616813629718,10066.394515407255,10527.356376407623,11009.42667270443,11513.572004961123,12040.803236564994,12592.177520512547,13168.800419110281,13771.828120741138,14402.469758141457,15061.989832836824,15751.710750598017,16473.01547300104,17227.35029040763,18016.227721926643,18841.229548170857,19704.009982890246,20606.298989841154,21549.905751542057,22536.722296871103,23568.72729477912,24647.99002172501,25776.674510788394,26957.04389077916,28191.464924044165,29482.412752069788,30832.47585839592,32244.361258792436,33720.899929105,35265.052481653605,36879.915101565646,38568.72575494639,40334.870681335015,42181.89118346415,44113.490727937,46133.54237105995,48246.09652471983,50455.38907787768,52765.84988996271,55182.11167319754,57709.01928166397,60351.639425735055,63115.27083135204,66005.4548645163,69027.98664229971,72188.92665265215,75494.61290630474,78951.67364513518,82567.04063247632,86347.96305201648,90302.02204316044,94437.14590199596,98761.62597834493,103284.13330077511,108013.73596290655,112959.91730587467,118132.59493340722,123542.14059764279,129199.40099556338,135115.71951774065,141302.95899300394,147773.52547463533,154540.39311578672,161617.13018399404,169017.92626695373,176757.6207241092,184851.7324410973,193316.49094671433,202168.86895479533,211426.61639625567,221108.2960095334,231233.3205607941,241821.99176852946,252895.54101059664,264476.17189532047,276587.1047820182,289252.62334021524,302498.1232409063,316350.1630774958,330836.51761851617,345986.2334989038,361829.6874614976,378398.6472655419,395726.33538431907,413847.4956196361,432798.46276672994,452617.23546927935,473343.5524106058,495018.9719938298,517686.9556707574,541392.9550865723,566184.503215073,592111.3096671875,619225.3603638692,647581.0217732317,677235.1499209236,708247.2043923237,740679.3675551426,774596.6692414834,810067.1171393609,847161.8331551341,885955.1960202559,926524.9904283119,968952.5630013399,1013322.9853982129,1059725.224892072,1108252.3227589026,1159001.5808348707,1212074.756616558,1267578.267295219,1325623.403134245,1386326.5506175985,1449809.4258167401,1516199.318443883,1585629.3470810154,1658238.7260963656,1734173.0447835915,1813584.5592833052,1896632.497872364,1983483.3802329618,2074311.3513417928,2169298.5306486627,2268635.3772447985,2372521.071752938,2481163.9157050513,2594781.7492083823,2713602.387737317,2837864.0789269414,2967815.9802840785,3103718.658773832,3245844.61328318,3394478.8210093947,3549919.308868665,3712477.751070856,3882480.0940583847,4060267.2100625183,4246195.5805872865,4440638.011191738,4643984.379003457,4856642.414462493,5079038.5188628705,5311618.619331236,5554849.062956665,5809217.551864741,6075234.121110557,6353432.161351662,6644369.48835128,6948629.461456517,7266822.153293941,7599585.57302819,7947586.945636123,8311524.049761669,8692126.616834069,9090157.794254545,9506415.67558567,9941734.90081113,10396988.329875145,10873088.792856487,11370990.920287136,11891693.05728476,12436239.265337834,13005721.415756406,13601281.378986893,14224113.314179895,14875466.06360265,15556645.656696366,16269017.928800195,17014011.259791706,17793119.4381361,18607904.656085912,19460000.64203784,20351115.9363264,21283037.31702384,22257633.38261411,23276858.298725832,24342755.71643584,25457462.87000018,26623214.8622296,27842349.146100778,29117310.211591028,30450654.48713244,31845055.465514947,33303309.064514637,34828339.2329978,36423203.813739374,38091100.67471375,39835374.121149175,41659521.60120533,43567200.71871697,45562236.56706752,47648629.398895085,49830562.647012316,52112411.3126199,54498750.73763604,56994365.778727934,59604260.40144389,62333667.71367934,65188060.45859894,68173161.98804997,71294957.73847401,74559707.23232402,77973956.62905186,81544551.85083437,85278652.3093519,89183745.26114874,93267660.82035308,97538587.658865,102005089.42548662,106676121.91692284,111561051.03507555,116669671.56664492,122012226.82268488,127599429.1775004,133442481.54806052,139553099.85700467,145943536.52427363,152626605.03447735,159615705.62925106,166924852.1761238,174568700.26776624,182562576.60796762,190922509.74325508,199665262.2017855,208808364.1039402,218370148.31202695,228369787.18955886,238827331.04381898,249763748.32879743,261200967.68910077,273161921.9291499,285670593.99581397,298752065.0666968,312432564.8404804,326739524.1301802,341701629.86475027,357348882.6093389,373712656.7195109,390825763.2500721,408722515.74461204,427438799.03770435,447012141.20769453,467481788.82437414,488888785.6423943,511276054.89823437,534688485.37570965,559173021.4126214,584778757.0289874,611557034.3656238,639561546.6304238,668848445.7587857,699476455.004031,731506986.6835799,765004265.3169916,800035456.4027369,836670801.0919645,874983757.0292381,915051145.6427056,956953306.1789703,1000774256.7915817,1046601863.0060828,1094528013.8994675,1144648806.3472402,1197064737.7075796,1251880907.32889,1309207227.2848508,1369158642.7594435,1431855362.5239196,1497423099.967763,1565993325.167025,1637703528.4953642,1712697496.306447,1791125599.2403932,1873145093.7324457,1958920437.3283114,2048623618.4385302,2142434501.192965,2240541186.0869184,2343140387.142058,2450437826.338281,2562648646.1075397,2679997840.716567,2802720707.4036303,2931063318.1737137,3065283013.198317,3205648916.808991,3352442477.1194315,3505958030.3579197,3666503391.041871,3834400469.1776366,4009985915.723325,4193611797.6086297,4385646303.6654005,4586474482.884159,4796499016.477109,5016141025.29542,5245840914.220046,5486059255.21886,5737277710.841023,6000000000.0],"yLabel":"Impedance [Ω]","yData":[116.11863512639857,111.06940744569337,106.23922818918992,101.61872614816565,97.1989231085127,92.97121635028427,88.92736217705284,85.05946038407362,81.35993958403918,77.82154331905708,74.43731689695342,71.2005948987629,68.10498931205163,65.14437825135784,62.31289523240952,59.6049189708313,57.01506367879199,54.538169834518975,52.169295399939834,49.903707461075555,47.73687426443616,45.66445762084361,43.68230564615223,41.78644580659655,39.97307823531542,38.2385692862813,36.57944529264841,34.992386498568585,33.474221136832725,32.02191962918687,30.632588891613878,29.303466732943217,28.031916341451932,26.81542086021881,25.651578057485498,24.538095102805134,23.472783463069852,22.453553934458863,21.478411826922073,20.545452317104722,19.652855983815176,18.798884537491904,17.981876751924162,17.20024460300836,16.45246961584337,15.737099418204046,15.052744495547687,14.39807514031673,13.771818586455156,13.172756318767101,12.599721545983492,12.051596826111862,11.52731183275154,11.025841251482348,10.54620279609645,10.087455335263822,9.648697121130752,9.2290641122875,8.827728384453962,8.443896623079624,8.076808692803581,7.725736279348637,7.389981599914793,7.068876178484048,6.761779682651673,6.468078818666629,6.1871862813134655,5.918539755123829,5.6616009632007795,5.415854759710732,5.180808261888549,4.9559900172530895,4.740949201682154,4.535254844079993,4.338495073606942,4.1502763858368175,3.9702229247537915,3.7979757781718204,3.63319228491774,3.475545352915394,3.3247227880893626,3.1804266347205865,3.0423725284866627,2.910289063871898,2.7839171779158094,2.6630095523781034,2.547330036342762,2.436653091084862,2.3307632587118037,2.229454655700881,2.132530492023656,2.0398026161085894,1.9510910854753003,1.8662237624994364,1.7850359344515507,1.707369956704937,1.633074917828547,1.5620063251690126,1.4940258094743337,1.4290008471123359,1.3668044984798335,1.3073151612735894,1.2504163373922914,1.195996412351098,1.143948446209709,1.0941699751349323,1.046562822834644,1.0010329212076874,0.9574901396509332,0.915848122547891,0.8760241345317529,0.8379389131682901,0.8015165287404384,0.766684250836789,0.733372421451359,0.7015143342934982,0.6710461199867482,0.6419066368070102,0.6140373665771081,0.587382315301111,0.5618879180921448,0.5375029479265011,0.5141784277487556,0.4918675454606601,0.4705255713526877,0.45010977758173193,0.4305793593601521,0.4118953575970072,0.39402058281737007,0.3769195402743785,0.3605583562551844,0.3449047056602801,0.3299277410008178,0.31559802300674566,0.3018874530677427,0.28876920773868064,0.2762176755328731,0.2642083962022664,0.2527180026674772,0.2417241657161569,0.23120554153962353,0.22114172212875366,0.21151318850393172,0.2023012667128047,0.1934880864952899,0.18505654248858483,0.17699025782598984,0.1692735499718321,0.16189139862993177,0.15482941556388824,0.14807381617292614,0.1416113926759932,0.13542948876823846,0.12951597562697117,0.1238592291579303,0.11844810838648988,0.11327193491180858,0.10832047335442149,0.10358391273910457,0.09905284876472618,0.094718266921079,0.09057152641919931,0.08660434490635081,0.08280878393962753,0.07917723519301714,0.07570240737185596,0.07237731380604319,0.06919526068943604,0.06614983592787173,0.06323489855271626,0.06044456865128617,0.05777321776051677,0.05521545966650541,0.052766141550602864,0.05042033542306434,0.04817332978820726,0.04602062149068368,0.04395790770072494,0.041981078006696,0.04008620659542384,0.03826954451380927,0.03652751201838371,0.03485669103193516,0.033253817737417236,0.03171577534856185,0.030239587103678252,0.028822409534046023,0.02746152606137181,0.026154340980515074,0.024898373884839696,0.0236912545930532,0.022530718639332214,0.021414603394142473,0.02034084489284601,0.019307475464604682,0.018312622277250758,0.017354506947281096,0.016431446411352506,0.015541855321264576,0.014684250314857336,0.013857256639529112,0.013059617775801554,0.012290208943086222,0.011548055692713536,0.01083235923686058,0.01014253076801666,0.009478237841032463,0.008839466964399882,0.00822660789040828,0.00764056660208648,0.007082915266061028,0.0065560873578854725,0.00606362221406187,0.0056104501688404255,0.005203178008641118,0.00485027305494284,0.004561950495237808,0.004349483598605138,0.004223709098096826,0.004192864554732916,0.0042605161870740305,0.0044246538899443185,0.004678454762120406,0.005012121322870108,0.005414643159591391,0.0058746387029535675,0.00638002788069188,0.006916708882504027,0.007466796172304507,0.00800771532799898,0.008514467411833123,0.008967005014803674,0.009360058082727506,0.009706000046895114,0.010023796505289654,0.01032215112810621,0.010593813977033014,0.010827858140610375,0.011029058907774373,0.01122498878746576,0.01145308841518811,0.011741494184039124,0.012100482677237961,0.012525996481994928,0.01300714260472511,0.013531851593960201,0.014089607151731695,0.014672218765072456,0.015273693399763612,0.015889826200572943,0.016517781116175256,0.01715574893572673,0.01780269353999982,0.01845817195029063,0.019122209318495825,0.01979521247026544,0.020477909534553692,0.021171306742253846,0.021876656229405215,0.022595430682383705,0.023329302075442756,0.024080122733801414,0.02484990763331296,0.02564081731124976,0.026455141075386174,0.027295280404330526,0.028163732561615435,0.02906307452109776,0.029995947337468395,0.030965041104787754,0.03197308063684041,0.03302281198264956,0.034116989864197145,0.03525836609562695,0.03644967901748364,0.03769364395862334,0.03899294472446763,0.04035022610479876,0.04176808739831405,0.04324907696511299,0.044795687842091245,0.046410354489222025,0.04809545077569511,0.049853289362068405,0.05168612268554226,0.053596145807176206,0.05558550142867077,0.057656287428041346,0.059810567293421435,0.06205038384739725,0.06437777664567908,0.0667948033989192,0.06930356570120728,0.07190623925072094,0.0746051086165526,0.07740260644277802,0.08030135679113827,0.08330422211526707,0.08641435314324536,0.08963524073521567,0.09297076859442935,0.0964252655597496,0.10000355611064887,0.1037110076849673,0.10755357345374833,0.11153782931940122,0.11567100409996896,0.11996100212351059,0.12441641776679323,0.12904654181119768,0.13386135983294395,0.1388715431708994,0.1440884333017738,0.1495240206816832,0.1551909192727094,0.16110233805721902,0.16727205085193497,0.17371436567443754,0.18044409479817167,0.1874765264726287,0.1948273990994781,0.2025128784594914,0.2105495383946155,0.2189543451778506,0.22774464566150338,0.23693815918970823,0.24655297319892763,0.25660754241272393,0.26712069156458784,0.27811162165310704,0.28959991984378125,0.301605573276562,0.31414898721151324,0.32725100813958413,0.340932952692467,0.35521664339469683,0.37012445250035825,0.38567935533231706,0.4019049946780876,0.4188257578765482,0.43646686823594194,0.4548544923389605,0.4740158645997298,0.4939794301289563,0.5147750065316766,0.5364339647100518,0.5589894280843162,0.5824764889035676,0.6069324395315087,0.6323970158095535,0.6589126488784516,0.6865247212427512,0.7152818224520539,0.7452359996042399,0.7764429979896175,0.8089624876120883,0.842858272040448,0.8781984770294576,0.9150557175515737,0.9535072432199136,0.9936350634724836,1.0355260552330376,1.0792720569776564,1.1249699541443572,1.1727217615742904,1.2226347091404797,1.2748213369046013,1.329399606068331,1.3864930316987785,1.4462308427658963,1.5087481744999733,1.5741862975257035,1.6426928877188547,1.7144223403156804,1.789536131528511,1.868203230815637,1.950600567043742,2.0369135520806756,2.1273366658753945,2.2220741078253368,2.3213405202040573,2.4253617906285805,2.5343759419919385,2.6486341199790284,2.768401690226962,2.8939594593831304,3.025605036735599,3.1636543556908787,3.3084433770410384,3.460329998480386,3.619696196802863,3.786950429934328,3.962530324212545,4.14690566604985,4.340581702782848,4.544102729192406,4.758055883826347,4.983074985872,5.219844079973807,5.469100073603263,5.73163336428528],"conditions":{"temperature":25.0,"dcBias":0.0,"acVoltage":0.01}},"esrPoints":{"xLabel":"Frequency [Hz]","xData":[100.0,119.614,143.075,171.137,204.704,244.854,292.88,350.325,419.037,501.226,599.536,717.128,857.784,1026.03,1227.27,1467.99,1755.92,2100.32,2512.28,3005.03,3594.43,4299.44,5142.72,6151.41,7357.94,8801.12,10527.4,12592.2,15062.0,18016.2,21549.9,25776.7,30832.5,36879.9,44113.5,52765.8,63115.3,75494.6,90302.0,108014.0,129199.0,154540.0,184852.0,221108.0,264476.0,316350.0,378399.0,452617.0,541393.0,647581.0,774597.0,926525.0,1108250.0,1325620.0,1585630.0,1896630.0,2268640.0,2713600.0,3245840.0,3882480.0,4643980.0,5554850.0,6644370.0,7947590.0,9506420.0,11371000.0,13601300.0,16269000.0,19460000.0,23276900.0,27842300.0,33303300.0,39835400.0,47648600.0,56994400.0,68173200.0,81544600.0,97538600.0,116670000.0,139553000.0,166925000.0,199665000.0,238827000.0,285671000.0,341702000.0,408723000.0,488889000.0,584779000.0,699476000.0,836671000.0,1000770000.0,1197060000.0,1431860000.0,1712700000.0,2048620000.0,2450440000.0,2931060000.0,3505960000.0,4193610000.0,5016140000.0,6000000000.0],"yLabel":"ESR [Ohm]","yData":[1.40895,1.17286,0.986182,0.836877,0.714217,0.609875,0.518344,0.436792,0.364409,0.301431,0.248186,0.204483,0.16947,0.141801,0.119924,0.102335,0.0877593,0.075242,0.0641827,0.0543009,0.0455443,0.0379633,0.0315982,0.0264157,0.0223002,0.0190798,0.0165625,0.0145644,0.0129289,0.0115363,0.010307,0.00919979,0.00820356,0.00732422,0.00657106,0.00594683,0.00544428,0.00504779,0.00473723,0.00449176,0.00429248,0.00412403,0.00397545,0.00384046,0.0037172,0.0036072,0.00351384,0.00344084,0.0033914,0.00336836,0.00337499,0.00341647,0.00350182,0.00364699,0.00388098,0.0042604,0.00490483,0.00601794,0.00734778,0.00813386,0.00826062,0.00833709,0.00894962,0.00986875,0.0109091,0.0119711,0.0130098,0.0140231,0.015044,0.0161311,0.0173601,0.0188136,0.0205684,0.0226802,0.0251645,0.027984,0.0310507,0.0342513,0.0374895,0.0407291,0.0440196,0.047501,0.0513897,0.0559547,0.0614838,0.0682345,0.0763685,0.0858813,0.0965578,0.107996,0.11972,0.13135,0.142774,0.154258,0.166517,0.180803,0.199123,0.224735,0.263288,0.325462,0.433631],"conditions":{"temperature":25.0,"dcBiasVoltage":0.0,"acVoltage":0.01}},"esr":0.00460761,"esrFrequency":98761.6},"mechanical":{"dimensions":{},"shape":{"assembly":"SMT","shapeType":"SMD"},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00048,"y":0.0,"shape":"rectangle","width":0.00056,"height":0.00062},{"id":"2","x":0.00048,"y":0.0,"shape":"rectangle","width":0.00056,"height":0.00062}]}},"provenance":[{"source":"manufacturerParametric","sourceName":"Murata SimSurfing","retrievedDate":null},{"source":"manufacturerParametric","verification":"inferredNotVerified","verificationDate":"2026-09-06","sourceName":"Murata SimSurfing","sourceUrl":"https://ds.murata.co.jp/simserve/characteristics","retrievedDate":"2026-07-29"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"},{"source":"manufacturerParametric","sourceName":"Murata PIM public API part listing (ceramicCapacitor)","sourceUrl":"https://www.murata.com/en-us/products/productdetail?partno=GRM158C80G226ME01J","retrievedDate":"2026-10-09","fields":["electrical.capacitance","part.case","part.technology","part.dielectricCode","electrical.ratedVoltage"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"},{"source":"manufacturerParametric","sourceName":"Murata SimSurfing","sourceUrl":"https://ds.murata.co.jp/simsurfing/mlcc.html?lcid=en-us&partnumber=GRM158C80G226ME01","retrievedDate":"2026-10-23","fields":["electrical.impedancePoints"],"verification":"partNamed","verificationDate":"2026-10-23"},{"source":"manufacturerParametric","sourceName":"Murata SimSurfing","sourceUrl":"https://ds.murata.co.jp/simsurfing/mlcc.html?lcid=en-us&partnumber=GRM158C80G226ME01","retrievedDate":"2026-12-06","fields":["electrical.esrPoints"],"verification":"valuesReadFromSource","verificationDate":"2026-12-07","verificationMethod":"R vs frequency from Murata SimSurfing, DC bias 0 V, 25 degC, 0.01 Vrms drive; SimSurfing 'R' (series resistance of the part's impedance model = ESR). Every 4th grid point plus the last, 6 significant digits."},{"source":"manufacturerParametric","sourceName":"Murata SimSurfing","sourceUrl":"https://ds.murata.co.jp/simsurfing/mlcc.html?lcid=en-us&partnumber=GRM158C80G226ME01","retrievedDate":"2026-12-06","fields":["electrical.esr"],"verification":"valuesReadFromSource","verificationDate":"2026-12-07","verificationMethod":"R at the printed grid point 98761.6 Hz (the one nearest 100 kHz, within 5 %), DC bias 0 V, 25 degC, 0.01 Vrms drive; SimSurfing 'R' (series resistance of the part's impedance model = ESR)."}]}}}})JSON";

// Panasonic EEUFR1V102 as TAS holds it (verbatim): no esr, no esrPoints; dissipationFactor 0.12 at 120 Hz, C 1 mF.
static const char* kEEUFR1V102 = R"JSON({"capacitor":{"manufacturerInfo":{"datasheetInfo":{"part":{"partNumber":"EEUFR1V102","series":"FR","technology":"aluminum-electrolytic-wet","case":"12.5x20"},"electrical":{"capacitance":{"nominal":0.001,"minimum":0.0008,"maximum":0.0012},"capacitanceDriftLongTermPercent":20,"capacitanceMinimumLongTerm":0.00064,"ratedVoltage":35,"dissipationFactor":{"nominal":0.12},"dissipationFactorFrequency":120,"leakageCurrent":0.00035,"rippleCurrent":2.6,"rippleCurrentFrequency":100000,"rippleCurrentTemperature":105,"rippleCurrentFrequencyPoints":{"xData":[120,1000,10000,100000],"yData":[0.45,0.6,0.8,1.0]},"rippleCurrentTemperaturePoints":{"xData":[60,85,105],"yData":[1.5,1.2,1.0]},"thermalResistance":14,"voltageRatedDcMax":35},"thermal":{"temperature":{"minimum":-40,"nominal":25,"maximum":105}},"mechanical":{"dimensions":{"diameter":{"nominal":0.0125},"height":{"nominal":0.02},"pitch":{"nominal":0.005},"pinDiameter":{"nominal":0.0006},"pinLength":{"nominal":0.003}},"shape":{"assembly":"THT","shapeType":"Radial Cylindrical"},"pinout":[{"pin":"1","name":"+","function":"anode"},{"pin":"2","name":"-","function":"cathode"}],"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.0025,"y":0.0,"shape":"round","width":0.0015,"drill":0.0009,"plated":true},{"id":"2","x":0.0025,"y":0.0,"shape":"round","width":0.0015,"drill":0.0009,"plated":true}]}},"lifetime":{"lifetimeEndurance":10000,"maxLifetime":20,"deltaT0":10,"endDefinitionC":-20,"endDefinitionEsr":200,"usefulLifeComment":"10000h at 105C rated voltage and ripple current"},"modelParams":{"rs":0.018,"cs":0.001,"ls":1.5e-08,"riso":3500000.0},"factors":{"rippleCurrentFrequencyFactorFrequency":[120,1000,10000,100000],"rippleCurrentFrequencyFactorAmplitude":[0.45,0.6,0.8,1.0],"rippleCurrentTemperatureFactorTemperature":[60,85,105],"rippleCurrentTemperatureFactorAmplitude":[1.5,1.2,1.0]},"provenance":[{"source":"scrape","sourceName":"Panasonic Industrial parametric search","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDF0000/ABA0000C1259.pdf","verification":"partNamed","verificationDate":"2026-10-10"},{"source":"derived","sourceName":"Capacitor polarity convention","retrievedDate":"2026-08-02","fields":["mechanical.pinout"],"derivation":"polarity from the capacitor technology"},{"source":"derived","sourceName":"Panasonic case code","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"land pattern from the lead spacing in the case code"},{"source":"manufacturerParametric","sourceName":"Panasonic Industry model listing","sourceUrl":"https://industrial.panasonic.com/ww/products/pt/aluminum-cap-lead/models/EEUFR1V102","retrievedDate":"2026-10-09","fields":["electrical.ratedVoltage","electrical.voltageRatedDcMax","thermal.temperature","mechanical.dimensions.diameter","part.case","electrical.rippleCurrent"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"},{"source":"manufacturerParametric","sourceName":"Panasonic EEUFR1V102 product page","sourceUrl":"https://industrial.panasonic.com/ww/products/pt/aluminum-cap-lead/models/EEUFR1V102","retrievedDate":"2026-11-20","fields":["electrical.dissipationFactor"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"tan d 0.12 max"},{"source":"manufacturerParametric","sourceName":"Panasonic EEUFR1V102 product page","sourceUrl":"https://industrial.panasonic.com/ww/products/pt/aluminum-cap-lead/models/EEUFR1V102","retrievedDate":"2026-11-20","fields":["electrical.leakageCurrent"],"verification":"valuesReadFromSource","verificationDate":"2026-11-20","verificationMethod":"leakage current 350 µA max"}]},"name":"Panasonic","datasheetUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDF0000/ABA0000C1259.pdf","reference":"EEUFR1V102"}}})JSON";

TEST_CASE("CAS DATASHEET Murata GRM158C80G226ME01J: esrPoints read at the switching frequency", "[cas][wp0a2][esrpoints]") {
    const json doc = json::parse(kGRM158);
    const Fidelity real(Fidelity::Origin::DATASHEET);
    // Expected values: linear in log(f) / log(ESR) between the two neighbouring points, recomputed independently
    // (python math bracket search + numpy.interp on log10 axes agree to 1e-15):
    //   100 kHz between 90302 / 108014 Hz -> 0.0045958188654049645
    //   200 kHz between 184852 / 221108 Hz -> 0.00391550991206905
    //   1 MHz between 926525 / 1108250 Hz -> 0.00345258089124767
    const std::vector<std::pair<double, double>> expected = {
        {100e3, 0.0045958188654049645}, {200e3, 0.00391550991206905}, {1e6, 0.00345258089124767}};
    for (const auto& [f, esr] : expected) {
        INFO("f = " << f);
        const CAS::CasLowering low = CAS::cas_lower(doc, real, CAS::CasLoweringRequest::at_switching_frequency(f));
        REQUIRE(low.esr);
        CHECK(std::fabs(*low.esr - esr) < 1e-12);
        CHECK(std::fabs(atom_value(low.leaf, "Resr", "resistor", "resistance") - esr) < 1e-12);
        // esrPoints wins over the scalar esr the record also states (0.00460761 Ohm at 98761.6 Hz)
        CHECK(low.esrSource == std::optional<CAS::EsrSource>(CAS::EsrSource::ESR_POINTS));
        CHECK(low.esrFrequency == std::optional<double>(f));
    }
    // The curve's own end points are inside it (no extrapolation needed): 100 Hz and 6 GHz read their own ESR.
    const json& pts = doc.at("capacitor").at("manufacturerInfo").at("datasheetInfo").at("electrical").at("esrPoints");
    CHECK(*CAS::cas_lower(doc, real, CAS::CasLoweringRequest::at_switching_frequency(100.0)).esr
          == pts.at("yData").front().get<double>());
    CHECK(*CAS::cas_lower(doc, real, CAS::CasLoweringRequest::at_switching_frequency(6e9)).esr
          == pts.at("yData").back().get<double>());
    // Outside the curve: refused, never extrapolated.
    for (const double f : {50.0, 1e10}) {
        INFO("f = " << f);
        auto e = catch_error([&] { CAS::cas_to_cias(doc, real, CAS::CasLoweringRequest::at_switching_frequency(f)); });
        CHECK(reason_of(e) == CAS::CasErrorReason::EsrFrequencyOutsideCurve);
        CHECK(fields_of(e) == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.esrPoints"});
    }
    // REQUIREMENTS stays an ideal C: no ESR is resolved.
    json withInputs = doc;
    withInputs["inputs"]["designRequirements"]["capacitance"]["nominal"] = 2.2e-5;
    const CAS::CasLowering ideal = CAS::cas_lower(withInputs, Fidelity(Fidelity::Origin::REQUIREMENTS), kFsw);
    CHECK(!ideal.esr);
    CHECK(!ideal.esrSource);
}

TEST_CASE("CAS DATASHEET Panasonic EEUFR1V102: ESR from the dissipation factor at its frequency", "[cas][wp0a2][df]") {
    const json doc = json::parse(kEEUFR1V102);
    const Fidelity real(Fidelity::Origin::DATASHEET);
    // DF 0.12 at 120 Hz, C 1 mF: ESR = 0.12 / (2 pi 120 1e-3) = 0.15915494309189535 Ohm (python), at 120 Hz whatever
    // the switching frequency.
    for (const double f : {100e3, 1e6}) {
        const CAS::CasLowering low = CAS::cas_lower(doc, real, CAS::CasLoweringRequest::at_switching_frequency(f));
        REQUIRE(low.esr);
        CHECK(std::fabs(*low.esr - 0.15915494309189535) < 1e-12);
        CHECK(low.esrSource == std::optional<CAS::EsrSource>(CAS::EsrSource::ESR_FROM_DF));
        CHECK(low.esrFrequency == std::optional<double>(120.0));
        CHECK(std::fabs(atom_value(low.leaf, "Resr", "resistor", "resistance") - 0.15915494309189535) < 1e-12);
    }
    // TEST INPUT: DF stated without its frequency -> refused (ESR = DF / (2 pi f C) needs f), naming the field.
    json noFreq = doc;
    noFreq["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"].erase("dissipationFactorFrequency");
    auto e = catch_error([&] { CAS::cas_to_cias(noFreq, real, kFsw); });
    CHECK(reason_of(e) == CAS::CasErrorReason::MissingField);
    CHECK(fields_of(e) == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.dissipationFactorFrequency"});
    // TEST INPUT: DF <= 0 -> InvalidValue.
    json zeroDf = doc;
    zeroDf["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["dissipationFactor"] = json{{"nominal", 0.0}};
    CHECK(refusal([&] { CAS::cas_to_cias(zeroDf, real, kFsw); }) == CAS::CasErrorReason::InvalidValue);
}

// Cornell Dubilier 381EL102M180K042 as TAS holds it (TAS/data/capacitors.ndjson, verbatim, 2026-12-12): esrPoints
// 120 Hz .. 20 kHz, dissipationFactor 0.13 at 120 Hz, C 1 mF.
static const char* k381EL = R"JSON({"capacitor": {"manufacturerInfo": {"name": "Cornell Dubilier", "reference": "381EL102M180K042", "datasheetUrl": "https://www.cde.com/resources/catalogs/381EL.pdf", "datasheetInfo": {"part": {"partNumber": "381EL102M180K042", "series": "381EL", "technology": "aluminum-electrolytic-wet", "case": "30x40"}, "electrical": {"capacitance": {"nominal": 0.001, "minimum": 0.0008, "maximum": 0.0012}, "ratedVoltage": 180.0, "voltageRatedDcMax": 180.0, "polarized": true, "esr": 0.1, "esrFrequency": 20000, "esrPoints": {"xLabel": "Frequency [Hz]", "xData": [120, 20000], "yLabel": "ESR [Ohm]", "yData": [0.19, 0.1], "conditions": {"temperature": 25}}, "rippleCurrent": 3.08, "rippleCurrentFrequency": 20000, "rippleCurrentTemperature": 105, "rippleCurrentPoints": {"xLabel": "Frequency [Hz]", "xData": [120, 20000], "yLabel": "Ripple current [A]", "yData": [2.2, 3.08], "conditions": {"temperature": 105}}, "dissipationFactor": {"nominal":0.13}, "dissipationFactorFrequency": 120}, "thermal": {"temperature": {"minimum": -40.0, "maximum": 105.0}}, "mechanical": {"dimensions": {"diameter": {"nominal": 0.03}, "length": {"nominal": 0.04}}, "shape": {"assembly": "Snap-In", "shapeType": "Radial Cylindrical"}}, "lifetime": {"lifetimeEndurance": 7000.0}, "provenance": [{"source": "manufacturerDatasheet", "sourceName": "Cornell Dubilier Type 381EL catalogue", "sourceUrl": "https://www.cde.com/resources/catalogs/381EL.pdf", "retrievedDate": "2026-11-08", "fields": ["part.partNumber", "part.series", "part.technology", "part.case", "electrical.capacitance", "electrical.ratedVoltage", "electrical.voltageRatedDcMax", "electrical.polarized", "electrical.esr", "electrical.esrFrequency", "electrical.esrPoints", "electrical.rippleCurrent", "electrical.rippleCurrentFrequency", "electrical.rippleCurrentTemperature", "electrical.rippleCurrentPoints", "electrical.dissipationFactor", "electrical.dissipationFactorFrequency", "thermal.temperature", "mechanical.dimensions.diameter", "mechanical.dimensions.length", "mechanical.shape", "lifetime.lifetimeEndurance", "manufacturerInfo.datasheetUrl"], "verification": "partNamed", "verificationDate": "2026-11-08", "verificationMethod": "Capacitance, rated voltage, ESR, ripple current with the stated test frequency and temperature, nominal case size, tolerance letter, category temperature range and endurance hours read from this exact part number's row of the Type 381EL catalogue ratings table and its specification table; capacitance and rated voltage compared with the codes in the part number"}]}}}})JSON";

TEST_CASE("CAS DATASHEET 381EL102M180K042: outside its esrPoints the ESR is the dissipation factor's, never extrapolated",
          "[cas][esrdf]") {
    // Ruling 42 (Alf 2026-12-12, ABT #3049): no extrapolation; DF / (2 pi f_DF C) at the maker's test frequency,
    // labelled ESR_FROM_DF, when the record states both DF and its frequency; else refused as before.
    using Lo = CAS::CasLoweringRequest;
    using Src = std::optional<CAS::EsrSource>;
    const Fidelity real(Fidelity::Origin::DATASHEET);
    const json doc = json::parse(k381EL);
    auto without = [&](const char* key) {
        json d = doc;
        d["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"].erase(key);
        return d;
    };

    SECTION("inside the curve, end points included: the curve, with or without a dissipation factor") {
        // 5 kHz between 120 and 20000 Hz, log-log (python): 0.11899660479439371 Ohm.
        for (const json& d : {doc, without("dissipationFactor"), without("dissipationFactorFrequency")}) {
            for (const auto& [f, esr] : std::vector<std::pair<double, double>>{{120.0, 0.19}, {5e3, 0.11899660479439371}, {20e3, 0.1}}) {
                INFO("f = " << f);
                const CAS::CasLowering low = CAS::cas_lower(d, real, Lo::at_switching_frequency(f));
                REQUIRE(low.esr);
                CHECK(std::fabs(*low.esr - esr) < 1e-12);
                CHECK(low.esrSource == Src(CAS::EsrSource::ESR_POINTS));
                CHECK(low.esrFrequency == std::optional<double>(f));
            }
        }
    }
    SECTION("below and above the curve: DF at its own frequency") {
        // 0.13 / (2 pi 120 1e-3) = 0.17241785501621998 Ohm (python).
        for (const double f : {60.0, 119.0, 20001.0, 250e3}) {
            INFO("f = " << f);
            const CAS::CasLowering low = CAS::cas_lower(doc, real, Lo::at_switching_frequency(f));
            REQUIRE(low.esr);
            CHECK(std::fabs(*low.esr - 0.17241785501621998) < 1e-12);
            CHECK(std::fabs(atom_value(low.leaf, "Resr", "resistor", "resistance") - 0.17241785501621998) < 1e-12);
            CHECK(low.esrSource == Src(CAS::EsrSource::ESR_FROM_DF));
            CHECK(low.esrFrequency == std::optional<double>(120.0));
        }
    }
    // TEST INPUTS: the record with the DF, or the frequency it holds at, removed or null.
    const std::vector<std::string> field = {"manufacturerInfo.datasheetInfo.electrical.esrPoints"};
    auto null_of = [&](const char* key) {
        json d = doc;
        d["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"][key] = nullptr;
        return d;
    };
    SECTION("outside the curve without a dissipation factor: refused") {
        for (const json& d : {without("dissipationFactor"), null_of("dissipationFactor")})
            for (const double f : {60.0, 250e3}) {
                auto e = catch_error([&] { CAS::cas_to_cias(d, real, Lo::at_switching_frequency(f)); });
                CHECK(reason_of(e) == CAS::CasErrorReason::EsrFrequencyOutsideCurve);
                CHECK(fields_of(e) == field);
            }
    }
    SECTION("outside the curve with a dissipation factor but not its frequency: refused") {
        for (const json& d : {without("dissipationFactorFrequency"), null_of("dissipationFactorFrequency")})
            for (const double f : {60.0, 250e3}) {
                auto e = catch_error([&] { CAS::cas_to_cias(d, real, Lo::at_switching_frequency(f)); });
                CHECK(reason_of(e) == CAS::CasErrorReason::EsrFrequencyOutsideCurve);
                CHECK(fields_of(e) == field);
            }
    }
    SECTION("outside the curve with an unusable dissipation factor: refused, InvalidValue") {
        json d = doc;
        d["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]["dissipationFactor"] = json{{"nominal", 0.0}};
        CHECK(refusal([&] { CAS::cas_to_cias(d, real, Lo::at_switching_frequency(250e3)); })
              == CAS::CasErrorReason::InvalidValue);
    }
}

TEST_CASE("CAS DATASHEET ESR order: stored rs, esrPoints, DF, scalar esr", "[cas][wp0a2][esrorder]") {
    const Fidelity real(Fidelity::Origin::DATASHEET);
    // TEST INPUTS on UBY1H102MHL (DF 0.1 @ 120 Hz, esr 0.039, modelParams.rs 0.022): each source removed in turn.
    json uby = json::parse(kUBY1H102MHL);
    CHECK(CAS::cas_lower(uby, Fidelity(Fidelity::Origin::DATASHEET, true), kFsw).esrSource
          == std::optional<CAS::EsrSource>(CAS::EsrSource::STORED_MODEL_PARAMS));
    CHECK(CAS::cas_lower(uby, real, kFsw).esrSource == std::optional<CAS::EsrSource>(CAS::EsrSource::SCALAR_ESR));   // Alf 2026-12-14: stated near 100 kHz, ahead of the DF
    uby["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"].erase("dissipationFactor");
    const CAS::CasLowering scalar = CAS::cas_lower(uby, real, kFsw);
    CHECK(scalar.esrSource == std::optional<CAS::EsrSource>(CAS::EsrSource::SCALAR_ESR));
    CHECK(scalar.esr == std::optional<double>(0.039));
    CHECK(scalar.esrFrequency == std::optional<double>(100000.0));
    // GRM158: esrPoints ahead of its scalar esr (checked above); with esrPoints removed the scalar is used.
    json grm = json::parse(kGRM158);
    grm["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"].erase("esrPoints");
    const CAS::CasLowering g = CAS::cas_lower(grm, real, kFsw);
    CHECK(g.esrSource == std::optional<CAS::EsrSource>(CAS::EsrSource::SCALAR_ESR));
    CHECK(g.esr == std::optional<double>(0.00460761));
}

TEST_CASE("CAS lowering request: request_from_json and refusals", "[cas][wp0a2][request]") {
    using R = CAS::CasErrorReason;
    CHECK(CAS::request_from_json(json::parse(R"({"switchingFrequency":250000})")).switchingFrequency() == 250000.0);
    const std::vector<std::pair<const char*, std::vector<std::string>>> bad = {
        {R"([])", {}},
        {R"({})", {"switchingFrequency"}},
        {R"({"switchingFrequency":"100k"})", {"switchingFrequency"}},
        {R"({"switchingFrequency":0})", {"switchingFrequency"}},
        {R"({"switchingFrequency":-100000})", {"switchingFrequency"}},
        {R"({"switchingFrequency":100000,"junctionTemperature":25})", {"junctionTemperature"}},
    };
    for (const auto& [text, fields] : bad) {
        INFO(text);
        auto e = catch_error([&] { CAS::request_from_json(json::parse(text)); });
        CHECK(reason_of(e) == R::InvalidRequest);
        CHECK(fields_of(e) == fields);
    }
    CHECK(reason_of(catch_error([&] { CAS::CasLoweringRequest::at_switching_frequency(std::nan("")); })) == R::InvalidRequest);
    CHECK(reason_of(catch_error([&] { CAS::CasLoweringRequest::at_switching_frequency(INFINITY); })) == R::InvalidRequest);
}

// ═══ ESR law for ceramics (constant DF) and |Z| for wet aluminium (2026-12-14) ═══
// Records as TAS holds them (TAS/data/capacitors.ndjson, verbatim, 2026-12-14). Expected values: python, independent of
// the converter.

// Murata GRM031R61A105KE19L, class 2: C 1 uF, DF 0.025 at 1 kHz, nothing else.
static const char* kGRM031 = R"JSON({"capacitor":{"manufacturerInfo":{"datasheetInfo":{"part":{"partNumber":"GRM031R61A105KE19L","series":"","technology":"ceramic-class-2","case":"0402"},"electrical":{"capacitance":{"nominal":1e-06},"ratedVoltage":10,"dissipationFactor":{"nominal":0.025},"dissipationFactorFrequency":1000.0,"voltageRatedDcMax":10,"rippleCurrent":0.16},"thermal":{"temperature":{"minimum":-55,"maximum":125}},"mechanical":{"shape":{"assembly":"SMT","shapeType":"SMD Chip"},"dimensions":{"length":{"nominal":0.001},"width":{"nominal":0.0005}},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.00048,"y":0.0,"shape":"rectangle","width":0.00056,"height":0.00062},{"id":"2","x":0.00048,"y":0.0,"shape":"rectangle","width":0.00056,"height":0.00062}]}},"lifetime":{"lifetimeEndurance":2000},"provenance":[{"source":"manufacturerParametric","sourceName":"Murata SimSurfing","retrievedDate":"2026-06-20"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"}]},"name":"Murata","reference":"GRM031R61A105KE19L"},"distributorsInfo":[{"name":"Murata","packaging":"Tape & Reel","moq":1,"vpe":10000}]}})JSON";

// KEMET C0603X102K3JAC7867, class 1 (U2J): C 1 nF, DF 0.001 at 1 MHz, nothing else.
static const char* kC0603X102 = R"JSON({"capacitor": {"manufacturerInfo": {"name": "KEMET", "reference": "C0603X102K3JAC7867", "datasheetInfo": {"part": {"partNumber": "C0603X102K3JAC7867", "series": "SMD Comm U2J Flex", "case": "0603", "description": "SMD, MLCC, FT-CAP, Ultra-Stable", "technology": "ceramic-class-1", "dielectricCode": "U2J"}, "electrical": {"capacitance": {"nominal": 1e-09, "minimum": 9e-10, "maximum": 1.1e-09}, "ratedVoltage": 25.0, "voltageRatedDcMax": 25.0, "insulationResistance": 100000000000.0, "dissipationFactor": {"nominal":0.001}, "dissipationFactorFrequency": 1000000.0}, "thermal": {"temperature": {"minimum": -55.0, "maximum": 125.0}}, "mechanical": {"shape": {"assembly": "SMT", "shapeType": "SMD Chip"}, "dimensions": {"length": {"nominal": 0.0016, "minimum": 0.00143, "maximum": 0.00177}, "thickness": {"nominal": 0.0008, "minimum": 0.00073, "maximum": 0.00087}, "width": {"nominal": 0.0008, "minimum": 0.00065, "maximum": 0.00095}}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "YAGEO Group (KEMET) product search", "sourceUrl": "https://yageogroup.com/products/Capacitors/part/C0603X102K3JAC7867", "retrievedDate": "2026-10-11", "fields": ["part.series", "part.case", "part.description", "part.technology", "part.dielectricCode", "electrical.capacitance.nominal", "electrical.ratedVoltage", "electrical.voltageRatedDcMax", "electrical.insulationResistance", "electrical.dissipationFactor", "electrical.dissipationFactorFrequency", "thermal.temperature", "mechanical.dimensions.length", "mechanical.dimensions.thickness", "mechanical.dimensions.width", "mechanical.shape"], "verification": "valuesReadFromSource", "verificationDate": "2026-10-11"}, {"source": "derived", "sourceName": "YAGEO Group (KEMET) product search", "sourceUrl": "https://yageogroup.com/products/Capacitors/part/C0603X102K3JAC7867", "retrievedDate": "2026-10-11", "fields": ["electrical.capacitance.minimum", "electrical.capacitance.maximum"], "derivation": "nominal x (1 -/+ tolerance), tolerance 10% as listed by the vendor"}, {"source": "manufacturerParametric", "sourceName": "YAGEO Group product service, KEMET unique-parts", "sourceUrl": "https://yageogroup.com/search/unique-parts/C0603X102K3JAC7867", "retrievedDate": "2026-10-11", "fields": ["electrical.capacitance"], "verification": "valuesReadFromSource", "verificationDate": "2026-10-18"}]}, "datasheetUrl": "https://yageogroup.com/content/datasheet/asset/file/KEM_C1087_U2J_FT-CAP_SMD"}}})JSON";

// Murata GRM21BR71E474KA01L, class 2: C 0.47 uF, DF 0.025 at 1 kHz AND esr 0.06 Ohm at 1 MHz.
static const char* kGRM21BR = R"JSON({"capacitor": {"manufacturerInfo": {"datasheetInfo": {"part": {"partNumber": "GRM21BR71E474KA01L", "series": "GRM", "technology": "ceramic-class-2", "case": "0805", "dielectricCode": "X7R"}, "electrical": {"capacitance": {"nominal": 4.7e-07, "minimum": 4.23e-07, "maximum": 5.170000000000001e-07}, "capacitanceDriftLongTermPercent": 0, "capacitanceMinimumLongTerm": 4.23e-07, "ratedVoltage": 25, "dissipationFactor": {"nominal":0.025}, "dissipationFactorFrequency": 1000, "leakageCurrent": 1e-07, "insulationResistance": 10000000000.0, "esr": 0.06, "esrFrequency": 1000000.0, "rippleCurrent": 0.4, "rippleCurrentFrequency": 1000000.0, "rippleCurrentTemperature": 25, "rippleCurrentFrequencyPoints": {"xData": [100000, 500000, 1000000, 5000000], "yData": [0.3, 0.8, 1.0, 0.9]}, "rippleCurrentTemperaturePoints": {"xData": [25, 85, 125], "yData": [1.0, 0.8, 0.6]}, "thermalResistance": 50, "voltageRatedDcMax": 25}, "thermal": {"temperature": {"minimum": -55, "nominal": 25, "maximum": 125}, "tcc": null, "capacitanceChangeOverTemperature": {"changePercent": {"minimum": -15, "nominal": 0, "maximum": 15}, "temperatureRange": {"minimum": -55, "maximum": 125}}}, "mechanical": {"dimensions": {"width": {"nominal": 0.00125}, "length": {"nominal": 0.002, "minimum": 0.0018000000000000002, "maximum": 0.0022}, "height": {"nominal": 0.00125, "minimum": 0.0011250000000000001, "maximum": 0.0013750000000000001}}, "shape": {"assembly": "SMT", "shapeType": "SMD Chip", "footprint": {"nominal": 4e-06}}, "landPattern": {"pattern": "singleRow", "originDatum": "padCentroid", "pads": [{"id": "1", "x": -0.00095, "y": 0.0, "shape": "rectangle", "width": 0.001, "height": 0.00145}, {"id": "2", "x": 0.00095, "y": 0.0, "shape": "rectangle", "width": 0.001, "height": 0.00145}]}}, "modelParams": {"rs": 0.06, "cs": 4.7e-07, "riso": 10000000000.0}, "factors": {"rippleCurrentFrequencyFactorFrequency": [100000, 500000, 1000000, 5000000], "rippleCurrentFrequencyFactorAmplitude": [0.3, 0.8, 1.0, 0.9], "rippleCurrentTemperatureFactorTemperature": [25, 85, 125], "rippleCurrentTemperatureFactorAmplitude": [1.0, 0.8, 0.6]}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Murata product catalogue", "sourceUrl": "https://pimapi.murata.com/public/api/pim/v1/products/search/cross-categories?partNum=GRM21BR71E474KA01L&languageRegion=en-global", "retrievedDate": "2026-07-31"}, {"source": "derived", "sourceName": "IPC-7351B", "retrievedDate": "2026-08-02", "fields": ["mechanical.landPattern"], "derivation": "IPC-7351B nominal land pattern for the case code"}, {"source": "manufacturerParametric", "sourceName": "Murata product catalogue", "sourceUrl": "https://www.murata.com/en-us/products/productdetail?partno=GRM21BR71E474KA01L", "retrievedDate": "2026-10-09", "fields": ["mechanical.dimensions.width"], "verification": "valuesReadFromSource", "verificationDate": "2026-10-31"}]}, "name": "Murata", "datasheetUrl": "https://pim.murata.com/en-global/pim/details/?partNum=GRM21BR71E474KA01L", "reference": "GRM21BR71E474KA01L"}}})JSON";

// KEMET C0603C474K5RAC7210, class 2: C 0.47 uF, DF 0.025 at 1 kHz AND esr 0.1 Ohm at the same 1 kHz.
static const char* kC0603C474 = R"JSON({"capacitor":{"manufacturerInfo":{"datasheetInfo":{"part":{"partNumber":"C0603C474K5RAC7210","series":"","technology":"ceramic-class-2","case":"0603"},"electrical":{"capacitance":{"nominal":4.7e-07},"ratedVoltage":5,"dissipationFactor":{"nominal":0.025},"dissipationFactorFrequency":1000.0,"esr":0.1,"esrFrequency":1000.0,"voltageRatedDcMax":5,"rippleCurrent":0.037},"thermal":{"temperature":{"minimum":-55,"maximum":125}},"mechanical":{"shape":{"assembly":"SMT","shapeType":"SMD Chip"},"dimensions":{"length":{"nominal":0.001},"width":{"nominal":0.0005}},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095},{"id":"2","x":0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095}]}},"lifetime":{"lifetimeEndurance":2000},"provenance":[{"source":"scrape","sourceName":"YAGEO Group product catalogue","retrievedDate":"2026-06-22"},{"source":"derived","sourceName":"IPC-7351B","retrievedDate":"2026-08-02","fields":["mechanical.landPattern"],"derivation":"IPC-7351B nominal land pattern for the case code"}]},"name":"KEMET","reference":"C0603C474K5RAC7210"},"distributorsInfo":[{"name":"KEMET","packaging":"Tape & Reel","moq":1,"vpe":10000}]}})JSON";

// Murata GCM2165C2A222JA16J, class 1: C 2.2 nF, DF at 1 kHz, esrPoints from 1 MHz up (above any f_s here).
static const char* kGCM2165 = R"JSON({"capacitor": {"manufacturerInfo": {"name": "Murata", "reference": "GCM2165C2A222JA16J", "status": "production", "datasheetUrl": "https://www.murata.com/en-us/products/productdetail?partno=GCM2165C2A222JA16J", "datasheetInfo": {"part": {"partNumber": "GCM2165C2A222JA16J", "description": "Chip Multilayer Ceramic Capacitors for Automotive Powertrain/Safety Equipment", "technology": "ceramic-class-1", "dielectricCode": "C0G", "case": "2012M/0805"}, "electrical": {"capacitance": {"nominal": 2.2e-09, "minimum": 2.09e-09, "maximum": 2.31e-09}, "ratedVoltage": 100.0, "voltageRatedDcMax": 100.0, "esrPoints": {"xLabel": "Frequency [Hz]", "xData": [1000000.0, 1090890.0, 1190040.0, 1298210.0, 1416200.0, 1544930.0, 1685350.0, 1838530.0, 2005640.0, 2187930.0, 2386800.0, 2603730.0, 2840390.0, 3098560.0, 3380190.0, 3687420.0, 4022580.0, 4388190.0, 4787040.0, 5222140.0, 5696790.0, 6214580.0, 6779430.0, 7395620.0, 8067820.0, 8801120.0, 9601060.0, 10473700.0, 11425700.0, 12464200.0, 13597100.0, 14832900.0, 16181100.0, 17651800.0, 19256200.0, 21006500.0, 22915800.0, 24998600.0, 27270800.0, 29749500.0, 32453400.0, 35403200.0, 38621000.0, 42131300.0, 45960700.0, 50138100.0, 54695200.0, 59666600.0, 65089700.0, 71005800.0, 77459700.0, 84500100.0, 92180400.0, 100559000.0, 109699000.0, 119669000.0, 130546000.0, 142412000.0, 155356000.0, 169476000.0, 184880000.0, 201684000.0, 220016000.0, 240013000.0, 261828000.0, 285626000.0, 311587000.0, 339908000.0, 370803000.0, 404505000.0, 441271000.0, 481379000.0, 525133000.0, 572863000.0, 624931000.0, 681732000.0, 743695000.0, 811291000.0, 885030000.0, 965472000.0, 1053220000.0, 1148950000.0, 1253380000.0, 1367310000.0, 1491580000.0, 1627150000.0, 1775050000.0, 1936380000.0, 2112390000.0, 2304380000.0, 2513830000.0, 2742320000.0, 2991570000.0, 3263480000.0, 3560100000.0, 3883680000.0, 4236680000.0, 4621750000.0, 5041830000.0, 5500090000.0, 6000000000.0], "yLabel": "ESR [Ohm]", "yData": [0.0108383, 0.0108427, 0.0108481, 0.0108545, 0.010862, 0.010871, 0.0108817, 0.0108944, 0.0109096, 0.0109275, 0.0109488, 0.0109742, 0.0110042, 0.0110398, 0.0110821, 0.0111321, 0.0111913, 0.0112612, 0.0113437, 0.011441, 0.0115555, 0.0116899, 0.0118473, 0.0120312, 0.0122452, 0.0124934, 0.0127798, 0.0131088, 0.0134845, 0.0139105, 0.01439, 0.0149253, 0.0155173, 0.0161653, 0.0168669, 0.0176177, 0.0184114, 0.0192402, 0.0200947, 0.0209653, 0.0218423, 0.0227171, 0.0235825, 0.0244339, 0.0252694, 0.0260901, 0.0269003, 0.027708, 0.0285242, 0.0293634, 0.0302442, 0.031189, 0.0322253, 0.0333866, 0.0347145, 0.036261, 0.0380932, 0.0403001, 0.0430032, 0.0463772, 0.0506859, 0.0563584, 0.0641585, 0.0756175, 0.0943082, 0.130131, 0.210748, 0.308952, 0.250119, 0.231556, 0.286842, 0.421582, 0.590217, 0.550648, 0.406702, 0.332902, 0.313873, 0.32271, 0.344521, 0.369478, 0.389875, 0.400878, 0.402049, 0.396907, 0.390421, 0.386644, 0.38783, 0.394679, 0.406915, 0.423761, 0.444233, 0.46729, 0.491915, 0.517156, 0.542155, 0.566159, 0.588534, 0.608763, 0.626449, 0.641308, 0.653172], "conditions": {"temperature": 25.0, "dcBiasVoltage": 0.0, "acVoltage": 0.01}}, "impedancePoints": {"xLabel": "Frequency [Hz]", "xData": [1000000.0, 1090890.0, 1190040.0, 1298210.0, 1416200.0, 1544930.0, 1685350.0, 1838530.0, 2005640.0, 2187930.0, 2386800.0, 2603730.0, 2840390.0, 3098560.0, 3380190.0, 3687420.0, 4022580.0, 4388190.0, 4787040.0, 5222140.0, 5696790.0, 6214580.0, 6779430.0, 7395620.0, 8067820.0, 8801120.0, 9601060.0, 10473700.0, 11425700.0, 12464200.0, 13597100.0, 14832900.0, 16181100.0, 17651800.0, 19256200.0, 21006500.0, 22915800.0, 24998600.0, 27270800.0, 29749500.0, 32453400.0, 35403200.0, 38621000.0, 42131300.0, 45960700.0, 50138100.0, 54695200.0, 59666600.0, 65089700.0, 71005800.0, 77459700.0, 84500100.0, 92180400.0, 100559000.0, 109699000.0, 119669000.0, 130546000.0, 142412000.0, 155356000.0, 169476000.0, 184880000.0, 201684000.0, 220016000.0, 240013000.0, 261828000.0, 285626000.0, 311587000.0, 339908000.0, 370803000.0, 404505000.0, 441271000.0, 481379000.0, 525133000.0, 572863000.0, 624931000.0, 681732000.0, 743695000.0, 811291000.0, 885030000.0, 965472000.0, 1053220000.0, 1148950000.0, 1253380000.0, 1367310000.0, 1491580000.0, 1627150000.0, 1775050000.0, 1936380000.0, 2112390000.0, 2304380000.0, 2513830000.0, 2742320000.0, 2991570000.0, 3263480000.0, 3560100000.0, 3883680000.0, 4236680000.0, 4621750000.0, 5041830000.0, 5500090000.0, 6000000000.0], "yLabel": "Impedance [Ohm]", "yData": [73.382, 67.2672, 61.6619, 56.5234, 51.8131, 47.4951, 43.5368, 39.9082, 36.5818, 33.5324, 30.737, 28.1743, 25.825, 23.6713, 21.6969, 19.8867, 18.2272, 16.7057, 15.3107, 14.0317, 12.8589, 11.7835, 10.7974, 9.89303, 9.06362, 8.30286, 7.605, 6.96477, 6.37732, 5.83822, 5.34338, 4.88908, 4.47188, 4.08863, 3.73645, 3.41268, 3.11487, 2.84078, 2.58834, 2.35564, 2.14092, 1.94254, 1.759, 1.58889, 1.43093, 1.28389, 1.14665, 1.01816, 0.897424, 0.783527, 0.675591, 0.572791, 0.47435, 0.379546, 0.287745, 0.198548, 0.112655, 0.0438583, 0.0836394, 0.168483, 0.259377, 0.354593, 0.455075, 0.562727, 0.680544, 0.812379, 0.950639, 0.996851, 1.0217, 1.17573, 1.36255, 1.54015, 1.59837, 1.50534, 1.55433, 1.73128, 1.94173, 2.15923, 2.37899, 2.60156, 2.83085, 3.07433, 3.34155, 3.64096, 3.97793, 4.35516, 4.7743, 5.23751, 5.7482, 6.31146, 6.93434, 7.62624, 8.3995, 9.27031, 10.2602, 11.3981, 12.7246, 14.2972, 16.2021, 18.574, 21.6372], "conditions": {"temperature": 25.0, "dcBias": 0.0, "acVoltage": 0.01}}, "dissipationFactor": {"nominal":0.001}, "dissipationFactorFrequency": 1000.0}, "mechanical": {"shape": {"assembly": "SMT", "shapeType": "SMD Chip"}, "dimensions": {"length": {"nominal": 0.002, "minimum": 0.00185, "maximum": 0.00215}, "width": {"nominal": 0.00125, "minimum": 0.0011, "maximum": 0.0014}, "thickness": {"nominal": 0.0006, "minimum": 0.0005, "maximum": 0.0007}}}, "thermal": {"temperature": {"minimum": -55.0, "maximum": 125.0}}, "provenance": [{"source": "manufacturerParametric", "sourceName": "Murata product detail page (rendered)", "sourceUrl": "https://www.murata.com/en-us/products/productdetail?partno=GCM2165C2A222JA16J", "retrievedDate": "2026-11-12", "fields": ["part.partNumber", "part.description", "part.technology", "part.dielectricCode", "part.case", "electrical.capacitance", "electrical.ratedVoltage", "electrical.voltageRatedDcMax", "mechanical.shape", "mechanical.dimensions", "thermal.temperature", "manufacturerInfo.status"], "verification": "valuesReadFromSource", "verificationDate": "2026-11-12", "verificationMethod": "Rendered (browser) productdetail page for this exact part number read; every value is the one the page prints for the part; technology (class 1/2) is the class of the printed temperature-characteristic code per the EIA/JIS/Murata code table; the page lists the part's packaging code in its packaging table."}, {"source": "manufacturerParametric", "sourceName": "Murata SimSurfing", "sourceUrl": "https://ds.murata.co.jp/simsurfing/mlcc.html?lcid=en-us&partnumber=GCM2165C2A222JA16", "retrievedDate": "2026-12-06", "fields": ["electrical.esrPoints"], "verification": "valuesReadFromSource", "verificationDate": "2026-12-07", "verificationMethod": "R vs frequency from Murata SimSurfing, DC bias 0 V, 25 degC, 0.01 Vrms drive; SimSurfing 'R' (series resistance of the part's impedance model = ESR). Every 4th grid point plus the last, 6 significant digits."}, {"source": "manufacturerParametric", "sourceName": "Murata SimSurfing", "sourceUrl": "https://ds.murata.co.jp/simsurfing/mlcc.html?lcid=en-us&partnumber=GCM2165C2A222JA16", "retrievedDate": "2026-12-12", "fields": ["electrical.impedancePoints"], "verification": "valuesReadFromSource", "verificationDate": "2026-12-12", "verificationMethod": "|Z| vs frequency from Murata SimSurfing, DC bias 0 V, 25 degC, 0.01 Vrms drive; SimSurfing '|Z|'. Every 4th grid point plus the last, 6 significant digits."}, {"source": "manufacturerDatasheet", "sourceName": "Murata specification sheet GCM2165C2A222JA16 (Q or Dissipation Factor)", "sourceUrl": "https://pim.murata.com/asset/pim4/ceramicCapacitorSMD/GCM2165C2A222JA16-01A-EN_PDF_CERAMICCAPACITORSMD", "retrievedDate": "2026-12-12", "fields": ["electrical.dissipationFactor", "electrical.dissipationFactorFrequency"], "verification": "valuesReadFromSource", "verificationDate": "2026-12-12", "verificationMethod": "Maker's limit (maximum), not a typical value: Q lower limit Q>=1000 (C = nominal capacitance in pF) at 1.0 kHz, room temperature; DF = 1/Q."}]}}}})JSON";

// Panasonic EEVFK2A101M, wet aluminium: C 100 uF, DF 0.07 at 120 Hz, no impedancePoints.
static const char* kEEVFK2A101M = R"JSON({"capacitor":{"manufacturerInfo":{"name":"Panasonic","reference":"EEVFK2A101M","status":"production","datasheetUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDE0000/ABA0000C1181.pdf","family":"FK","datasheetInfo":{"part":{"partNumber":"EEVFK2A101M","technology":"aluminum-electrolytic-wet","series":"FK"},"electrical":{"capacitance":{"nominal":9.999999999999999e-05},"ratedVoltage":100.0,"leakageCurrent":9.999999999999999e-05,"rippleCurrent":0.793,"rippleCurrentFrequency":100000.0,"rippleCurrentFrequencyPoints":{"xLabel":"Frequency [Hz]","xData":[50.0,120.0,1000.0,10000.0,100000.0],"yLabel":"Ripple current multiplier","yData":[0.7,0.75,0.9,0.95,1.0]},"dissipationFactor":{"nominal":0.07},"dissipationFactorFrequency":120.0},"mechanical":{"shape":{"assembly":"SMT","shapeType":"Chip"},"dimensions":{"length":{"nominal":0.0165},"diameter":{"nominal":0.016}}},"thermal":{"operatingTemperature":{"minimum":-55.0,"maximum":105.0}},"provenance":[{"source":"scrape","sourceName":"Panasonic Industrial parametric search","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDE0000/ABA0000C1181.pdf","retrievedDate":"2026-08-01","verification":"partNamed","verificationDate":"2026-10-10"},{"source":"manufacturerParametric","sourceName":"Panasonic Industry model listing","sourceUrl":"https://industrial.panasonic.com/ww/products/pt/aluminum-cap-smd/models/EEVFK2A101M","retrievedDate":"2026-10-09","fields":["electrical.capacitance","electrical.ratedVoltage","thermal.operatingTemperature","mechanical.dimensions.diameter","mechanical.dimensions.length","electrical.leakageCurrent","electrical.rippleCurrent"],"verification":"valuesReadFromSource","verificationDate":"2026-10-18"},{"source":"manufacturerDatasheet","sourceName":"Panasonic series datasheet ABA0000C1181","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDE0000/ABA0000C1181.pdf","retrievedDate":"2026-11-29","fields":["electrical.rippleCurrentFrequencyPoints"],"verification":"seriesConfirmed","verificationDate":"2026-11-29"},{"source":"manufacturerDatasheet","sourceName":"Panasonic series datasheet ABA0000C1181 (FK / FK-V series, characteristics list)","sourceUrl":"https://industrial.panasonic.com/cdbs/www-data/pdf/RDE0000/ABA0000C1181.pdf","retrievedDate":"2026-11-29","fields":["electrical.dissipationFactor","electrical.dissipationFactorFrequency"],"verification":"valuesReadFromSource","verificationDate":"2026-12-12","verificationMethod":"tan delta printed in the part's own row of the characteristics list; measured at 120 Hz / +20 degC (table footnote)"}]}}}})JSON";

namespace {
using Esr = CAS::EsrSource;
CAS::CasLowering lower_at(const json& doc, double f) {
    return CAS::cas_lower(doc, Fidelity(Fidelity::Origin::DATASHEET), CAS::CasLoweringRequest::at_switching_frequency(f));
}
// ESR (relative 1e-12, also in the leaf's resistor), its source, the frequency it holds at and the datum's frequency.
void check_esr(const json& doc, double f, double esr, Esr source, double at, double datum) {
    INFO("f = " << f);
    const CAS::CasLowering low = lower_at(doc, f);
    REQUIRE(low.esr);
    CHECK(std::fabs(*low.esr / esr - 1.0) < 1e-12);
    CHECK(std::fabs(atom_value(low.leaf, "Resr", "resistor", "resistance") / esr - 1.0) < 1e-12);
    CHECK(low.esrSource == std::optional<Esr>(source));
    CHECK(low.esrFrequency == std::optional<double>(at));
    CHECK(low.esrDatumFrequency == std::optional<double>(datum));
}
json& electrical_of(json& d) { return d["capacitor"]["manufacturerInfo"]["datasheetInfo"]["electrical"]; }
} // namespace

TEST_CASE("CAS ceramics: the dissipation factor is carried to the switching frequency", "[cas][esrlaw]") {
    // class 2, f_DF 1 kHz: 3.9789 Ohm at 1 kHz is 13 mOhm at 300 kHz
    const json c2 = json::parse(kGRM031);
    check_esr(c2, 1e3, 3.9788735772973842, Esr::CONSTANT_DF, 1e3, 1e3);
    check_esr(c2, 150e3, 0.026525823848649224, Esr::CONSTANT_DF, 150e3, 1e3);
    check_esr(c2, 300e3, 0.013262911924324612, Esr::CONSTANT_DF, 300e3, 1e3);
    // class 1, f_DF 1 MHz: carried DOWN in frequency, the ESR rises
    check_esr(json::parse(kC0603X102), 100e3, 1.5915494309189535, Esr::CONSTANT_DF, 100e3, 1e6);
    // class 1 whose esrPoints start above f_s: DF law, never the curve extrapolated
    check_esr(json::parse(kGCM2165), 300e3, 0.2411438531695384, Esr::CONSTANT_DF, 300e3, 1e3);
    // TEST INPUT: the class-1 DF stated at 1 GHz (an RF figure, set by the metal) is not carried: ESR at its own frequency
    json rf = json::parse(kC0603X102);
    electrical_of(rf)["dissipationFactorFrequency"] = 1e9;
    check_esr(rf, 100e3, 0.00015915494309189532, Esr::ESR_FROM_DF, 1e9, 1e9);
    // TEST INPUT: no DF frequency -> still refused
    json noFreq = c2;
    electrical_of(noFreq).erase("dissipationFactorFrequency");
    CHECK(refusal([&] { lower_at(noFreq, 300e3); }) == CAS::CasErrorReason::MissingField);
}

// Murata GRM188R71E105KA12D, class 2 (TAS catalogue record; curves, thermal, factors, model params, provenance dropped): C 1 uF, DF 0.025 at 1 kHz AND esr 0.06 Ohm
// at 1 MHz; ruling 174's example.
static const char* kGRM188R71E105 = R"JSON({"capacitor":{"manufacturerInfo":{"datasheetInfo":{"part":{"partNumber":"GRM188R71E105KA12D","series":"GRM","technology":"ceramic-class-2","case":"0603","dielectricCode":"X7R"},"electrical":{"capacitance":{"nominal":1e-06,"minimum":9e-07,"maximum":1.1e-06},"ratedVoltage":25,"dissipationFactor":{"nominal":0.025},"dissipationFactorFrequency":1000,"esr":0.06,"esrFrequency":1000000.0},"mechanical":{"dimensions":{"width":{"nominal":0.0008},"length":{"nominal":0.0016,"minimum":0.00144,"maximum":0.0017600000000000003},"height":{"nominal":0.0008,"minimum":0.00072,"maximum":0.0008800000000000001}},"shape":{"assembly":"SMT","shapeType":"SMD Chip","footprint":{"nominal":2.4e-06}},"landPattern":{"pattern":"singleRow","originDatum":"padCentroid","pads":[{"id":"1","x":-0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095},{"id":"2","x":0.000775,"y":0.0,"shape":"rectangle","width":0.0009,"height":0.00095}]}}},"name":"Murata","datasheetUrl":"https://pim.murata.com/en-global/pim/details/?partNum=GRM188R71E105KA12D","reference":"GRM188R71E105KA12D"}}})JSON";

// Ruling 174 (2026-12-19): ESR(f) = R_series + DF / (2 pi f C), R_series = esr - DF / (2 pi f_e C). Expected values
// computed independently (mpmath, 30 digits).
TEST_CASE("CAS ceramics with DF and scalar esr: series resistance plus the DF term", "[cas][esrlaw]") {
    // GRM21BR71E474KA01L: C 0.47 uF, DF 0.025 at 1 kHz, esr 0.06 Ohm at 1 MHz; R_series 0.0515344 Ohm
    const json doc = json::parse(kGRM21BR);
    check_esr(doc, 300e3, 0.079753273078781335, Esr::ESR_SERIES_PLUS_DF, 300e3, 1e6);
    check_esr(doc, 32e3, 0.31608707598562948, Esr::ESR_SERIES_PLUS_DF, 32e3, 1e6);
    check_esr(doc, 31e3, 0.3246210361291122, Esr::ESR_SERIES_PLUS_DF, 31e3, 1e6);
    // at its own frequency the law returns the stated esr
    check_esr(doc, 1e6, 0.06, Esr::ESR_SERIES_PLUS_DF, 1e6, 1e6);
    // TEST INPUT: esr without its frequency has no DF share to subtract -> the DF alone
    json noFe = doc;
    electrical_of(noFe).erase("esrFrequency");
    check_esr(noFe, 300e3, 0.028218961541116198, Esr::CONSTANT_DF, 300e3, 1e3);
}

TEST_CASE("CAS ceramic two-term ESR law (ruling 174): GRM188R71E105KA12D and the edge cases", "[cas][esrlaw][esrlaw174]") {
    const json grm = json::parse(kGRM188R71E105);
    // R_series = 0.06 - 0.025 / (2 pi 1 MHz 1 uF) = 0.0560211 Ohm; at 149 kHz + 0.0267039 = 0.0827250 Ohm
    // (ruling 138 gave 0.06 x 1 MHz / 149 kHz = 0.4027 Ohm)
    check_esr(grm, 149e3, 0.082724975934765592, Esr::ESR_SERIES_PLUS_DF, 149e3, 1e6);
    check_esr(grm, 100e3, 0.095809862195676452, Esr::ESR_SERIES_PLUS_DF, 100e3, 1e6);
    SECTION("only esr stated (no DF): the scalar as stated, at its frequency (unchanged)") {
        json d = grm;
        electrical_of(d).erase("dissipationFactor");
        electrical_of(d).erase("dissipationFactorFrequency");
        check_esr(d, 149e3, 0.06, Esr::SCALAR_ESR, 1e6, 1e6);
    }
    SECTION("only DF stated: the DF term alone (unchanged)") {
        json d = grm;
        electrical_of(d).erase("esr");
        electrical_of(d).erase("esrFrequency");
        check_esr(d, 300e3, 0.013262911924324613, Esr::CONSTANT_DF, 300e3, 1e3);
    }
    SECTION("TEST INPUT: DF stated at 1 GHz (not the dielectric's): the scalar as stated") {
        json d = grm;
        electrical_of(d)["dissipationFactorFrequency"] = 1e9;
        check_esr(d, 149e3, 0.06, Esr::SCALAR_ESR, 1e6, 1e6);
    }
    SECTION("TEST INPUT: esr stated above 1 MHz is not used: the DF term alone") {
        json d = grm;
        electrical_of(d)["esrFrequency"] = 1e8;
        check_esr(d, 300e3, 0.013262911924324613, Esr::CONSTANT_DF, 300e3, 1e3);
    }
    SECTION("esr below the DF's share at its frequency: refused, never clamped (KEMET C0603C474K5RAC7210)") {
        // esr 0.1 Ohm at 1 kHz, DF 0.025 at 1 kHz, 0.47 uF: the DF share there is 8.4657 Ohm, R_series -8.3657 Ohm
        const json kemet = json::parse(kC0603C474);
        try {
            lower_at(kemet, 300e3);
            FAIL("expected a refusal");
        } catch (const CAS::CasConversionError& e) {
            CHECK(e.reason() == CAS::CasErrorReason::EsrBelowDissipationFactorShare);
            CHECK(e.fields() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.esr",
                                                         "manufacturerInfo.datasheetInfo.electrical.dissipationFactor"});
        }
    }
}

// Ruling 193 (2026-12-20): electrical.dissipationFactor is a dimensionWithTolerance read with resolve_dimensional_values.
// A DF stated only as a maximum (a printed limit, an upper bound and not a typical value: ruling 189) leaves no dielectric
// share to subtract: the stated esr alone is the series resistance, checked only against DF_max / (2 pi f_DF C).
// TEST INPUTS: GRM188R71E105KA12D's DF 0.025 at 1 kHz recast as the shapes below (the record states it bare, today
// {nominal}). DF_max / (2 pi 1 kHz 1 uF) = 3.9788735772973833 Ohm (python).
TEST_CASE("CAS ceramic DF as a maximum only (ruling 193): esr alone, checked against the limit", "[cas][esrlaw][esrlaw193]") {
    const json grm = json::parse(kGRM188R71E105);
    auto with_df = [&](const json& df) { json d = grm; electrical_of(d)["dissipationFactor"] = df; return d; };
    const json maxOnly = with_df(json{{"maximum", 0.025}});
    SECTION("maximum only, esr 0.06 Ohm at 1 MHz below the limit's term: esr alone at any f_s") {
        check_esr(maxOnly, 149e3, 0.06, Esr::SCALAR_ESR_UNDER_DF_LIMIT, 149e3, 1e6);
        check_esr(maxOnly, 300e3, 0.06, Esr::SCALAR_ESR_UNDER_DF_LIMIT, 300e3, 1e6);
        check_esr(maxOnly, 1e3, 0.06, Esr::SCALAR_ESR_UNDER_DF_LIMIT, 1e3, 1e6);
    }
    SECTION("maximum only, esr above DF_max / (2 pi f_DF C): refused with a typed reason") {
        for (double esr : {3.99, 5.0}) {
            json d = maxOnly;
            electrical_of(d)["esr"] = esr;
            try {
                lower_at(d, 300e3);
                FAIL("expected a refusal");
            } catch (const CAS::CasConversionError& e) {
                CHECK(e.reason() == CAS::CasErrorReason::EsrAboveDissipationFactorLimit);
                CHECK(e.fields() == std::vector<std::string>{"manufacturerInfo.datasheetInfo.electrical.esr",
                                                             "manufacturerInfo.datasheetInfo.electrical.dissipationFactor"});
            }
        }
        json at = maxOnly;   // just under the limit's term: accepted
        electrical_of(at)["esr"] = 3.97;
        check_esr(at, 300e3, 3.97, Esr::SCALAR_ESR_UNDER_DF_LIMIT, 300e3, 1e6);
    }
    SECTION("a typical DF keeps the two-term law of ruling 174: nominal, nominal with maximum, minimum and maximum") {
        for (const json& df : {json{{"nominal", 0.025}}, json{{"nominal", 0.025}, {"maximum", 0.03}},
                               json{{"minimum", 0.02}, {"maximum", 0.03}}})
            check_esr(with_df(df), 149e3, 0.082724975934765592, Esr::ESR_SERIES_PLUS_DF, 149e3, 1e6);
    }
    SECTION("maximum only without esr: the DF as resolved (the maximum), carried at constant DF (unchanged law)") {
        json d = maxOnly;
        electrical_of(d).erase("esr");
        electrical_of(d).erase("esrFrequency");
        check_esr(d, 300e3, 0.013262911924324613, Esr::CONSTANT_DF, 300e3, 1e3);
    }
    SECTION("maximum only stated at 1 GHz (not the dielectric's): the scalar as stated, no limit check (unchanged)") {
        json d = maxOnly;
        electrical_of(d)["dissipationFactorFrequency"] = 1e9;
        electrical_of(d)["esr"] = 5.0;
        check_esr(d, 149e3, 5.0, Esr::SCALAR_ESR, 1e6, 1e6);
    }
    SECTION("a DF with no nominal, minimum or maximum is refused, never read as zero") {
        CHECK(refusal([&] { lower_at(with_df(json::object()), 300e3); }) == CAS::CasErrorReason::InvalidValue);
    }
}

TEST_CASE("CAS wet aluminium: |Z| stands for the ESR where it is clearly resistive", "[cas][esrz]") {
    const json bare = json::parse(kEEVFK2A101M);
    const double today = 0.928403834702723;   // DF / (2 pi 120 Hz C)
    check_esr(bare, 300e3, today, Esr::ESR_FROM_DF, 120.0, 120.0);
    auto with_z = [&](std::vector<double> f, std::vector<double> z) {
        json d = bare;
        electrical_of(d)["impedancePoints"] = json{{"xData", f}, {"yData", z}};
        return d;
    };
    // TEST INPUT: the impedance Panasonic prints for this part (ABA0000C1181, 100 kHz / +20 C: 0.17 Ohm), not yet stored
    // in the catalogue. 1 / (2 pi 100 kHz 100 uF) = 0.0159 Ohm, |Z| is 10.7 times that.
    const json one = with_z({100e3}, {0.17});
    check_esr(one, 100e3, 0.17, Esr::ESR_FROM_IMPEDANCE, 100e3, 100e3);
    check_esr(one, 300e3, 0.17, Esr::ESR_FROM_IMPEDANCE, 100e3, 100e3);
    check_esr(one, 50e3, today, Esr::ESR_FROM_DF, 120.0, 120.0);   // below the only point: the curve is not extrapolated
    // TEST INPUTS, invented curves: read at f_s inside (log-log: sqrt(0.4 0.1) = 0.2 at sqrt(10 kHz 1 MHz) = 100 kHz),
    // at 100 kHz above the end; a curve that ends below 100 kHz has no such point.
    const json curve = with_z({10e3, 1e6}, {0.4, 0.1});
    check_esr(curve, 1e6, 0.1, Esr::ESR_FROM_IMPEDANCE, 1e6, 1e6);
    check_esr(curve, 2e6, 0.2, Esr::ESR_FROM_IMPEDANCE, 100e3, 100e3);
    check_esr(with_z({10e3, 20e3}, {0.6, 0.5}), 100e3, today, Esr::ESR_FROM_DF, 120.0, 120.0);
    // the limit, 3 / (2 pi f C) = 0.047746 Ohm: just above -> |Z|, just below -> not
    check_esr(with_z({100e3}, {0.0478}), 100e3, 0.0478, Esr::ESR_FROM_IMPEDANCE, 100e3, 100e3);
    check_esr(with_z({100e3}, {0.0477}), 100e3, today, Esr::ESR_FROM_DF, 120.0, 120.0);
    CHECK(refusal([&] { lower_at(with_z({100e3}, {0.0}), 100e3); }) == CAS::CasErrorReason::InvalidValue);
    // only wet aluminium: the same record typed as polymer keeps DF at 120 Hz (TEST INPUT)
    json polymer = one;
    polymer["capacitor"]["manufacturerInfo"]["datasheetInfo"]["part"]["technology"] = "aluminum-electrolytic-polymer";
    check_esr(polymer, 300e3, today, Esr::ESR_FROM_DF, 120.0, 120.0);
    // a stated resistance is not replaced by |Z| (UBY1H102MHL without its DF: esr 0.039 Ohm at 100 kHz; TEST INPUT |Z|)
    json uby = json::parse(kUBY1H102MHL);
    electrical_of(uby).erase("dissipationFactor");
    electrical_of(uby)["impedancePoints"] = json{{"xData", {100e3}}, {"yData", {0.05}}};
    check_esr(uby, 100e3, 0.039, Esr::SCALAR_ESR, 100e3, 100e3);
}

TEST_CASE("CAS wet aluminium: an ESR stated from 10 kHz up comes ahead of |Z| and of the 120 Hz loss figure", "[cas][esrstated]") {
    const json uby = json::parse(kUBY1H102MHL);   // esr 0.039 Ohm at 100 kHz, DF 0.1 at 120 Hz, C 1 mF
    const double atDf = 0.13262911924324614;      // python: 0.1 / (2 * math.pi * 120 * 1e-3)
    check_esr(uby, 300e3, 0.039, Esr::SCALAR_ESR, 100e3, 100e3);
    check_esr(uby, 10e3, 0.039, Esr::SCALAR_ESR, 100e3, 100e3);
    check_esr(uby, 9.9e3, atDf, Esr::ESR_FROM_DF, 120.0, 120.0);      // f_s below the flat region
    // TEST INPUTS on the record: the stated frequency moved, |Z| added, the DF's frequency removed, retyped
    auto with = [&](const char* key, const json& v) { json d = uby; electrical_of(d)[key] = v; return d; };
    check_esr(with("esrFrequency", 10e3), 300e3, 0.039, Esr::SCALAR_ESR, 10e3, 10e3);
    check_esr(with("esrFrequency", 120.0), 300e3, atDf, Esr::ESR_FROM_DF, 120.0, 120.0);
    check_esr(with("impedancePoints", json{{"xData", {100e3}}, {"yData", {0.05}}}), 300e3, 0.039, Esr::SCALAR_ESR, 100e3, 100e3);
    json noDfFrequency = uby;                                          // refused before: a DF without its frequency
    electrical_of(noDfFrequency).erase("dissipationFactorFrequency");
    check_esr(noDfFrequency, 300e3, 0.039, Esr::SCALAR_ESR, 100e3, 100e3);
    json polymer = uby;
    polymer["capacitor"]["manufacturerInfo"]["datasheetInfo"]["part"]["technology"] = "aluminum-electrolytic-polymer";
    check_esr(polymer, 300e3, atDf, Esr::ESR_FROM_DF, 120.0, 120.0);   // only wet aluminium
    CHECK(refusal([&] { lower_at(with("esr", 0.0), 300e3); }) == CAS::CasErrorReason::InvalidValue);
}
