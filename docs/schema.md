# CAS Schema Reference

Complete field-by-field documentation for the Capacitor Agnostic Structure schema.

Schema version: JSON Schema 2020-12

---

## Top-Level Structure (CAS.json)

The root CAS document contains three required properties:

| Field | Type | Required | Description |
|---|---|---|---|
| `inputs` | [inputs](#inputs-inputsjson) | Yes | Design requirements and operating points for this capacitor |
| `capacitor` | [capacitor](#capacitor) | Yes | The capacitor component data |
| `outputs` | array of [outputs](#outputs-outputsjson) | Yes | Computed results per operating point; `outputs[i]` aligns positionally with `inputs.operatingPoints[i]` (may be empty) |

The root object is closed (`additionalProperties: false`). Both `inputs` and `outputs` are fully structured schemas (`inputs.json`, `inputs/designRequirements.json`, `outputs.json`) — they are **not** free-form.

---

## inputs (inputs.json)

Mirrors the MAS inputs structure. Both fields are required; the object is closed.

| Field | Type | Required | Description |
|---|---|---|---|
| `operatingPoints` | array (min 1 item) | Yes | Each item is a PEAS [`twoTerminalOperatingPoint`](https://psma.com/peas/inputs/twoTerminalOperatingPoint.json): `{name?, conditions, excitation}` with `conditions` and `excitation` required. The excitation carries single voltage and current waveforms because a capacitor is two-terminal. |
| `designRequirements` | [designRequirements](#designrequirements-inputsdesignrequirementsjson) | Yes | Requirements the capacitor must satisfy |

### designRequirements (inputs/designRequirements.json)

An `allOf` extension of the PEAS `designRequirementsBase` mixin, closed with top-level `unevaluatedProperties: false`. **Required: `capacitance`.**

Capacitor-specific fields:

| Field | Type | Required | Unit | Description |
|---|---|---|---|---|
| `capacitance` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | F | Required values for the capacitance |
| `ratedVoltage` | number ≥ 0 | No | V | Minimum required rated DC voltage |
| `maximumEsr` | number ≥ 0 | No | Ohm | Maximum allowed equivalent series resistance |
| `minimumRippleCurrent` | number ≥ 0 | No | A RMS | Minimum required rated ripple current |
| `minimumLifetime` | number ≥ 0 | No | hours | Minimum required lifetime under the declared operating points |
| `role` | string (enum) | No | — | `dcLink`, `decoupling`, `outputFilter`, `inputFilter`, `snubber`, `resonant`, `bootstrap`, `holdUp`, `flyingCapacitor` (a capacitor whose two terminals both move with the switching state, carrying no DC bus or output: switched-capacitor, hybrid and flying-capacitor multilevel converters; its stress is the per-phase charge transfer and its voltage is set by charge balance) |
| `application` | string (enum) | No | — | PEAS `capacitorApplication`: `power`, `signal`, `safetyEmcSuppression`, `motorRunStart` |
| `subApplication` | string (enum) | No | — | PEAS `capacitorSubApplication` (e.g. `dcLink`, `lineFilter`, `holdUp`, `decoupling`, `X1`…`Y4`, `motorRun`, `motorStart`) |
| `allowedTechnologies` | array of [technology](#technology-enum-values) | No | — | Subset of acceptable technologies. `$ref`s the **same** enum as the part-side `technology` field (`capacitor.json#/$defs/technology`), so requirement and part vocabularies cannot drift. Absent = all allowed. Min 1 item, unique. |

Inherited from PEAS `designRequirementsBase` (all optional): `name`, `market` (`medical`/`commercial`/`industrial`/`automotive`/`military`/`space`), `topology`, `operatingTemperature` (dimensionWithTolerance, °C), `terminalType` (array of PEAS `connectionType`), `maximumWeight` (kg), `maximumDimensions` (`{width, height, depth}`).

---

## capacitor

Reference: `capacitor.json`

The capacitor object is closed and has three optional properties, constrained by an `anyOf`: either `manufacturerInfo` is present (a sourced part) **or** the object is completely empty (`{}` — a pre-sourcing seed whose requirements live in `inputs.designRequirements`). A document carrying only `substitutesInfo` satisfies neither branch and is rejected.

| Field | Type | Required | Description |
|---|---|---|---|
| `manufacturerInfo` | object | Yes (unless empty seed) | Container for manufacturer-specific information |
| `distributorsInfo` | array of PEAS `distributorInfo` | No | Where to buy this component — packaging, MOQ, VPE, lead time, stock, cost `{value, currency}`, quantity price breaks `priceBreaks[]` (`{quantity, unitPrice, currency}`). This is where all commercial data lives; there is **no** `business` section in `datasheetInfo`. |
| `substitutesInfo` | array of PEAS `substituteInfo` | No | Replacement parts: manufacturer-named successors and second sources (`{partNumber, manufacturer, type, notes, source}`). `type: "successor"` means THIS part is superseded by the named one — one hop, as the manufacturer states it, never inferred from `status: obsolete`. The named part need not be in any catalogue; resolving it is the referential pass's job. The evidence goes in `datasheetInfo.provenance[]` with `fields: ["substitutesInfo"]` (PEAS-RFC 0002). |

### manufacturerInfo

**Required: `name`, `datasheetInfo`.** The other fields `$ref` the shared PEAS `manufacturerInfo` field definitions.

| Field | Type | Required | Description |
|---|---|---|---|
| `name` | string | Yes | Manufacturer name |
| `datasheetInfo` | object | Yes | Information extracted from the component datasheet |
| `reference` | string | No | Manufacturer part number |
| `status` | string (enum) | No | `production`, `prototype`, `nrnd`, `obsolete`, `preview`, `lastTimeBuy` |
| `description` | string | No | Description of the part per its manufacturer |
| `orderCode` | string | No | Manufacturer order code |
| `orderableCodes` | array of [orderableCode](../../PEAS/docs/architecture.md#orderable-codes-proposal-2026-12-05-not-landed) | No | Every orderable code the manufacturer prints for this part besides `reference` (`{code*, packing, quantity, package, status}`) |
| `datasheetUrl` | string (uri) | No | URL to manufacturer datasheet |
| `family` | string | No | Manufacturer product family / product-line name |
| `spiceModel` | object | No | SPICE simulation model for this component |

### datasheetInfo

Contains the sections of the capacitor description. **Required sections: `part`, `electrical`, `mechanical`.**

| Field | Type | Required | Description |
|---|---|---|---|
| `part` | object | Yes | Basic part identification |
| `electrical` | object | Yes | Electrical characteristics |
| `thermal` | object | No | Thermal characteristics |
| `mechanical` | object | Yes | Mechanical dimensions and shape information |
| `lifetime` | object | No | Lifetime parameters |
| `modelParams` | object | No | Model parameters for circuit simulation |
| `factors` | object | No | Derating factors for frequency and temperature |
| `application` | string (nullable) | No | Manufacturer's recommended application / quality-grade categories, comma-joined as printed in the catalogue (e.g. Taiyo Yuden's grade taxonomy: "Auto. (Powertrain/Safety)", "Auto. (Body/Info) & High Reliability", "Telecom-Infrastructure & Industrial", "Medical (International Class. Ⅲ）", "Medical (International Class. I ・ II)", "General Equipment", "Mobile Devices"). Free-form — taxonomies are manufacturer-specific. |
| `provenance` | array | No | Data-provenance trail (see [Provenance](#provenance-data-source-trail)) |

---

## part

Basic part identification. An `allOf` extension of PEAS `datasheetInfoPartBase`. **Required fields: `partNumber`, `technology`.**

| Field | Type | Nullable | Required | Description |
|---|---|---|---|---|
| `partNumber` | string | No | Yes | Manufacturer part number |
| `series` | string | Yes | No | Product series name (null where the part has no distinct series) |
| `technology` | string (enum) | No | Yes | Capacitor technology / chemistry family (see below) |
| `dielectricCode` | string | Yes | No | Standard EIA / MIL dielectric code (e.g. X7R, X5R, C0G, NP0, Y5V, Y5U). Applies to ceramic technologies only; null or absent for non-ceramic chemistries. |
| `description` | string | No | No | Free-text part description as on the datasheet |
| `case` | string | No | No | Case or package code (e.g., "1210", "16x25") |
| `safetyClass` | object | Yes | No | Interference-suppression safety class as certified (IEC 60384-14). See below. |
| `qualification` | string | No | No | Qualification grade as the datasheet states it (e.g. `Industrial`, `Automotive (AEC-Q200)`). Absent = not stated; never inferred from a series name. |
| `terminalFinish` | string (enum) | No | No | Finish of the solderable terminations as the datasheet states it: `matteTin`, `tin` (matte not stated), `leadFreeTinAlloy`, `tinLead`, `gold`, `palladiumSilver`, `silver`, `nickel`. Absent = not stated. Defined in PEAS (`utils.json#/$defs/terminalFinish`). |
| `builtInFuse` | boolean | No | No | `true` when the datasheet states a built-in fuse that opens on a short-circuit failure (fail-safe, e.g. KEMET T496); `false` when stated unfused. Absent = not stated. Never inferred from the part number or series. **Tantalum technologies only** (`tantalum-wet`, `tantalum-mno2`, `tantalum-polymer`); any other technology rejects it |
| `qualifiedReliability` | object | Yes | No | Failure-rate level the part is qualified to (MIL-PRF-39003 / 39006 / 39014, QPL). See below. |

### safetyClass

The interference-suppression safety class of the part — part IDENTITY (a certification held by the
series, like a dielectric code), which is why it sits in `part` and not in `electrical`. Nullable and
optional. **Required field inside the object: `class`.** `additionalProperties: false`.

| Field | Type | Nullable | Required | Description |
|---|---|---|---|---|
| `class` | string (enum) | No | Yes | `x1` \| `x2` \| `y1` \| `y2` \| `y4` \| `x1y2` \| `x1y1` \| `none` |
| `standard` | string | Yes | No | Standard the class is granted under, verbatim (e.g. `IEC 60384-14`, `EN 60384-14`, `UL 60384-14`) |
| `approvals` | array of string | Yes | No | Approval identifiers as printed (e.g. `ENEC-02986`, `UL E345659`, `CSA E60384-14`) |
| `ratings` | array of object | No | No | The rated AC voltage **per class**, one entry per class held: `{class, ratedVoltageAc, standard?}`. See below. |

| `class` value | Meaning |
|---|---|
| `x1` | Across-the-line (X) capacitor, peak impulse > 2.5 kV up to 4 kV |
| `x2` | Across-the-line (X) capacitor, peak impulse ≤ 2.5 kV |
| `y1` | Line-to-earth (Y) capacitor, double/reinforced insulation, 8 kV impulse |
| `y2` | Line-to-earth (Y) capacitor, basic/supplementary insulation, 5 kV impulse |
| `y4` | Line-to-earth (Y) capacitor, basic/supplementary insulation, rated below 150 V, 2.5 kV impulse |
| `x1y2` | Dual-approved X1 **and** Y2 — a real datasheet statement (Würth WCAP-FTY2 marking: "Y2, 300V~" *and* "X1, 330V~"; KEMET R41 sheet title: "Class X1/Y2"), not a tidiness value |
| `x1y1` | Dual-approved X1 **and** Y1 — e.g. KEMET C700KJN, whose series names `X1-440 Y1-400` |
| `none` | The datasheet positively states the part carries no safety-class approval |

A class is a **certification**: it comes from a datasheet or a certificate, or it does not exist.
Never infer it from rated voltage, technology, application text or a part-number substring. Null or
absent means "unknown / not stated" — which is different from the explicit value `none`.

#### `ratings` — the voltage each class is granted at

IEC 60384-14 grants a class **at** a rated voltage, and a dual-approved part carries a *different*
voltage for each class: TDK prints `X1/440VAC, Y1/400VAC` on one line, and the same `X1` appears at
400, 440 and 760 V across real parts. A single scalar voltage cannot hold that, so `ratings` records
one entry per class, each with its own `ratedVoltageAc`. Item classes are single tokens only.

The schema enforces agreement with `class`: a one-entry `ratings` must use that class's own token,
`x1y2`/`x1y1` must carry exactly those two classes, and `none` may not carry `ratings` at all.
Y-class voltages are bounded by the standard's bands — Y1 at most 500 V, Y2 150 to 500 V, Y4 below
150 V. (The Y2 ceiling is 500 V, not 300 V: real Y2 approvals reach past 300 V, e.g. Murata DE2
"Type SA" at 400 Vac and KEMET R41B at 350 Vac; see `examples/05_ceramic_disc_x1y2_400vac_de2.json`.) **X-class voltages are deliberately NOT bounded:** the standard defines X sub-classes by peak
impulse withstand, not by rated voltage, so any bound would reject real parts.

Omit `ratings` when the datasheet states a class but no per-class voltage. It does not replace
`electrical.ratedVoltage` / `voltageRatedAcMax`, which keep the headline scalar. Repeating a class to
describe an assembly of several capacitors is not what this field is for — model that as a CIAS brick.

### technology enum values

A closed 20-value enum (`capacitor.json#/$defs/technology`) so downstream selection logic can dispatch on chemistry without parsing free-form strings. The EIA/MIL dielectric code (X7R, C0G, …) goes in `dielectricCode`, not here.

| Value | Description |
|---|---|
| `aluminum-electrolytic-wet` | Wet aluminum electrolytic |
| `aluminum-electrolytic-polymer` | Solid-polymer aluminum |
| `aluminum-hybrid-polymer` | Hybrid (wet + polymer) aluminum |
| `tantalum-wet` | Wet tantalum |
| `tantalum-mno2` | Solid tantalum with MnO2 cathode |
| `tantalum-polymer` | Solid tantalum with polymer cathode |
| `niobium-oxide` | Niobium-oxide |
| `ceramic-class-1` | Temperature-stable ceramics (C0G/NP0) |
| `ceramic-class-2` | High-K ceramics (X7R/X5R/Y5V) — voltage- and temperature-dependent |
| `ceramic-class-3` | Class-3 ceramics (Y5U etc.) |
| `film-polypropylene` | Metallized/film polypropylene |
| `film-polyester` | Metallized/film polyester (PET) |
| `film-polyethylene-naphthalate` | Metallized polyethylene-naphthalate (PEN) film (e.g. KEMET LDE stacked SMD chips) — not PET |
| `film-polyphenylene-sulfide` | PPS film |
| `film-paper` | Paper / metallized paper |
| `film-acrylic` | Polymer-multi-layer (PML) vapour-deposited acrylate (e.g. Rubycon PMLCAP) |
| `mica` | Mica |
| `thin-film-silicon` | Deposited SiO2/SiON dielectric on a substrate (Kyocera AVX Accu-P, Murata silicon caps, Vishay RFCS) |
| `supercapacitor-edlc` | Electric double-layer supercapacitor |
| `supercapacitor-hybrid` | Hybrid supercapacitor (e.g. lithium-ion capacitor) |
| `vacuum` | Vacuum capacitor |

---


### qualifiedReliability

The failure-rate level the part is **qualified** to. Part IDENTITY, like `safetyClass` — it comes from
a qualifying specification, not from a measurement or a prediction — so it sits in `part`, not in
`electrical`. Nullable and optional. **Required field inside the object: `specification`.**
`additionalProperties: false`. Defined once in PEAS (`peas/utils.json#/$defs/qualifiedReliability`)
and `$ref`-ed here, because it is not capacitor-specific: magnetics carry QPL qualifications too.

Why it exists: MIL-PRF-39003 and MIL-PRF-39006 print **one** ratings row covering every failure-rate
level, so the parts under a rating are identical in capacitance, voltage, tolerance, case and every
electrical value, and differ **only** by this grade and their dash number. Without this field, 4,878
of the catalogue's 6,373 MIL rows are byte-identical apart from a part number, and nothing on the
record says which level each one is.

| Field | Type | Nullable | Required | Description |
|---|---|---|---|---|
| `specification` | string | No | Yes | The qualifying specification as printed (e.g. `MIL-PRF-39003`, `MIL-PRF-39006`, `MIL-PRF-39014`). Open vocabulary — new specifications appear faster than an enum can be revised. |
| `grade` | string | Yes | No | The level as the specification itself letters it (`M`, `P`, `R`, `S` exponential; `G`, `B`, `C`, `D` Weibull under MIL-PRF-39003). Kept as the printed token, **not** decoded — the same letter means different rates under different specifications. |
| `failureRate` | number | Yes | No | Failures per **second** (1/s), SI like every other value here. Convert on the way in: `1.0 %/1000 h` = `2.7778e-9`, and `1 FIT` = `2.7778e-13`. |
| `distribution` | string (enum) | Yes | No | `exponential` \| `weibull` |
| `confidenceLevel` | number | Yes | No | Fraction, not percent (`0.9`, not `90`) — the house convention for ratios, as with `dissipationFactor`. |

`distribution` is load-bearing, not decoration. Under MIL-PRF-39003 grades **M** and **G** are *both*
1.0 %/1000 h and are told apart only by the model: M is exponential, G is Weibull. A record carrying
the rate without the distribution has thrown away the difference between two separately orderable
parts.

The unit choice is deliberate and slightly uncomfortable. Every datasheet and every engineer says FIT;
SI says 1/s, which makes a typical value `2.8e-13`. The house rule is SI everywhere with only two
documented exceptions (acoustic noise in dBA, `pollutionDegree` as a string), and a third exception
costs more in the long run than a conversion at the display layer.


## electrical

Electrical characteristics. **Required fields: `capacitance`, plus at least one of `ratedVoltage` or a numeric `voltageRatedAcMax`.** `ratedVoltage` was unconditionally required until an AC-only interference-suppression (X/Y class) capacitor showed the rule has no correct answer: such a part publishes no DC rating at all, so the requirement forced its AC figure into the field the schema's own text distinguishes FROM the AC one. The relaxation is scoped by an `anyOf` — a record with neither field is still rejected, and `voltageRatedAcMax: null` does not satisfy it, because null means "no AC rating published". All other fields are optional — `esr` and `rippleCurrent` are rarely published for ceramic/film parts and are enriched from the datasheet by the component-librarian when needed.

| Field | Type | Nullable | Unit | Description |
|---|---|---|---|---|
| `capacitance` | [dimensionWithTolerance](#dimensionwithtolerance) | No | Farads | Capacitance value with tolerance bounds |
| `capacitanceDriftLongTermPercent` | number | Yes | % | End-of-life capacitance change (decrease) |
| `capacitanceMinimumLongTerm` | number | Yes | Farads | Worst-case minimum capacitance after end-of-life, accounting for initial tolerance |
| `capacitanceBiasPoints` | array | No | — | DC-bias derating curve (dominant for class-2 ceramics): points `{voltage (V), capacitance (F), temperature (°C), acVoltage (V)}` (`voltage`+`capacitance` required per point) |
| `ratedVoltage` | number | No | Volts | Rated voltage. Required unless `voltageRatedAcMax` carries a numeric AC rating |
| `polarized` | boolean | Yes | — | True for polarized chemistries (aluminum electrolytic, tantalum, tantalum-polymer, niobium-oxide, EDLC); false for ceramic, film, mica. Null = unknown — downstream selection should conservatively disallow AC swing. |
| `voltageRatedDcMax` | number | Yes | Volts | Maximum DC rated voltage |
| `voltageRatedAcMax` | number | Yes | Volts RMS | Maximum continuous AC rated voltage (50/60 Hz unless the sheet says otherwise). The headline rating of an X/Y-class part (275 / 300 / 305 / 310 / 440 V~) and a **different quantity** from `ratedVoltage` / `voltageRatedDcMax`, which are DC. |
| `dissipationFactor` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | fraction | Dissipation factor (tan delta) as a **fraction** (e.g. `0.025` = 2.5%), at `dissipationFactorFrequency`. A typical or unqualified value goes in `nominal` (`{nominal: 0.025}`); a limit the maker's sheet prints ("tan δ ≤ 0.10", "DF 2.5 % max", a class-1 "Q ≥ 1000" as DF ≤ 0.001) goes in `maximum` alone (`{maximum: 0.02}`). A printed maximum is an upper bound, not a typical value: read it with `resolve_dimensional_values` and do not treat a maximum-only value as the part's typical loss. |
| `dissipationFactorFrequency` | number | Yes | Hz | Frequency of the single-point `dissipationFactor` measurement. Prefer `dissipationFactorPoints` for selection logic; this scalar pair is legacy. |
| `dissipationFactorPoints` | [curve](#curve) | No | — | DF-vs-frequency curve: xData = Hz, yData = tan delta as fraction. Preferred over the scalar when present (DF = ESR·ω·C, so chemistries with low-frequency ESR rise show the same in DF). |
| `qFactor` | number | Yes | — | Quality factor (Q = 1/tan delta). For class-1 (C0G/NP0) MLCCs this is the specified minimum Q at the standard EIA-198 / IEC 60384 condition (Q ≥ 1000 for C ≥ 30 pF, Q ≥ 400 + 20·C[pF] below 30 pF, measured at 1 MHz, 1 Vrms). |
| `qFactorFrequency` | number | Yes | Hz | Frequency at which `qFactor` is specified. Null/absent when the datasheet states only the standard-condition minimum without an explicit frequency. |
| `leakageCurrent` | number | Yes | Amperes | DC leakage current |
| `insulationResistance` | number | Yes | Ohms | Insulation resistance between terminals |
| `esr` | number | Yes | Ohms | Equivalent series resistance (ESR) |
| `esrFrequency` | number | Yes | Hz | Frequency of the single-point `esr` measurement. Prefer `esrPoints` for selection logic; this scalar pair is legacy. |
| `esrPoints` | [curve](#curve) | No | — | ESR-vs-frequency curve: xData = Hz, yData = Ohms. At sub-kHz (mains) frequencies ESR can be 10–100× its 100 kHz datasheet value for class-2 ceramic and polymer chemistries. Preferred over the scalar when present. |
| `impedancePoints` | [curve](#curve) | No | — | Impedance-magnitude-vs-frequency: xData = Hz, yData = Ohms. Shows the capacitive region, the self-resonant minimum and the inductive region above it — none of which the scalar fields can express. Capacitor-side equivalent of MAS `impedancePoints`. |
| `capacitanceFrequencyPoints` | [curve](#curve) | No | — | Effective capacitance vs frequency: xData = Hz, yData = F. Distinct from `capacitanceBiasPoints`, which derates against DC bias; these two effects are real and independent. |
| `inductanceFrequencyPoints` | [curve](#curve) | No | — | Equivalent series inductance (ESL) vs frequency: xData = Hz, yData = H. Governs behaviour **above** self-resonance, where the part stops acting as a capacitor. Legitimately absent for parts that never self-resonate inside the measured sweep. |
| `rippleCurrentPoints` | [curve](#curve) | No | — | **Absolute** ripple-current capability vs frequency: xData = Hz, yData = **amperes**. Not interchangeable with `rippleCurrentFrequencyPoints`, which is a dimensionless 0–1 derating multiplier — see below. |
| `rippleCurrent` | number | Yes | Amperes | Ripple current (RMS) |
| `rippleCurrentFrequency` | number | Yes | Hz | Frequency at which ripple current is specified |
| `rippleCurrentTemperature` | number | Yes | °C | Temperature at which ripple current is specified |
| `rippleCurrentFrequencyPoints` | [curve](#curve) | No | — | Ripple current derating vs. frequency (X-Y data) |
| `rippleCurrentTemperaturePoints` | [curve](#curve) | No | — | Ripple current derating vs. temperature (X-Y data) |
| `thermalResistance` | number | Yes | °C/W | Thermal resistance |
| `_esrWarning` | boolean, string | Yes | — | Internal flag/message: ESR value estimated or extrapolated (not from datasheet) |

---


### rippleCurrentPoints vs rippleCurrentFrequencyPoints

These two look alike and are not. `rippleCurrentFrequencyPoints` is a **dimensionless derating
multiplier** (0–1) applied to a part's rated ripple current. `rippleCurrentPoints` is the
**absolute capability in amperes**. Vendors publish both shapes, and writing amperes into the
multiplier field is a substitution nothing downstream can detect — the numbers stay plausible and
every guard stays green. Hence two fields rather than one.

Prefer a vendor-published measured curve. Some vendor simulators (KEMET's K-SIM among them) will
produce a ripple-current-vs-frequency curve from a **self-heating model** whose ΔT convention is
not stated: sampled for `A700D107M006ATE018` it yields ~3.7 A at 100 kHz, where that part's own
datasheet scalar says 2.8 A at 100 kHz / 105 °C. Sampling a simulator is allowed — it is the curve
engineers actually work from — but the provenance entry must record that the values were sampled
from a simulator rather than read from a published measurement, because a modelled 3.7 A and a
measured 2.8 A are different claims about the same part.


## thermal

Thermal characteristics — an `allOf` extension of PEAS `datasheetInfoThermal`. **All fields are optional** — some catalogue sources do not publish an operating-temperature range, so `temperature` may legitimately be absent at fetch time (same rationale as the `esr`/`rippleCurrent` relaxation in `electrical`).

| Field | Type | Nullable | Unit | Description |
|---|---|---|---|---|
| `operatingTemperature` | [dimensionWithTolerance](#dimensionwithtolerance) | No | °C | Operating temperature range (inherited from the PEAS base) |
| `temperature` | [dimensionWithTolerance](#dimensionwithtolerance) | No | °C | Operating temperature range of the part. Plain optional dimensionWithTolerance — omit when the datasheet does not state it (an empty object or null is not allowed). Minimum = lower limit, maximum = upper limit, nominal = reference. |
| `temperatureCoefficient` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | ppm/°C | **Class 1 only.** Linear temperature coefficient of capacitance — a rate (dC/C per kelvin, unit K⁻¹), the EIA-198 / IEC 60384-8 quantity named by the dielectric code. Raw ppm numbers: C0G/NP0 `{nominal: 0, minimum: -30, maximum: 30}`, U2J `{nominal: -750, minimum: -870, maximum: -630}`. Forbidden on `ceramic-class-2` (see below). |
| `temperatureCoefficientBands` | array of `{coefficient, temperatureRange}` | No | ppm/°C | **Class 1 only, per-span figures.** For dielectrics whose datasheet prints a different coefficient per temperature span (Murata U2J: -55..25 °C and 25..125 °C). Each item: `coefficient` (dimensionWithTolerance, raw ppm/°C) + `temperatureRange` `{minimum, maximum}` (°C), both required; at least two items. A single figure goes in `temperatureCoefficient`. Forbidden on `ceramic-class-2`. |
| `capacitanceChangeOverTemperature` | object | No | — | **Class 2 (and film).** Bounded *total* capacitance change over a stated span — the IEC 60384-9 quantity. `{changePercent: dimensionWithTolerance (%), temperatureRange: {minimum, maximum} (°C)}`, both required: X7R is `{changePercent: {minimum: -15, maximum: 15}, temperatureRange: {minimum: -55, maximum: 125}}`. |
| `tcc` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | — | **DEPRECATED (2026-09-05, ABT #544).** Do not write. Kept and still accepted so consumers written against it do not break. |

**Notes:**
- **Class 1 and Class 2 do not measure the same thing, so they no longer share a field.** EIA-198 / IEC 60384-8 give a Class-1 dielectric a *linear temperature coefficient* in ppm/°C (a rate: C0G is 0 ± 30 ppm/°C, U2J is -750 ppm/°C). IEC 60384-9 gives a Class-2 dielectric a *bounded total percent change* over the rated span (X7R is ± 15 % over -55..+125 °C), because its permittivity vs. temperature is non-linear and no single rate exists. `tcc` was asked to hold both, which is why it was split — no unit could make one field sortable across both.
- A percent figure is meaningless without the span it applies over, so `temperatureRange` is required beside `changePercent`.
- The schema enforces the one conditional it can state cleanly: a `ceramic-class-2` part MUST NOT carry `temperatureCoefficient` or `temperatureCoefficientBands`. The converse is not enforced — a Class-1 or film part may legitimately quote a percent-over-range figure as well.
- For electrolytic capacitors both fields are usually absent: capacitance vs. temperature is not specified as a simple tolerance.

---

## mechanical

Mechanical dimensions and shape information. **Required: `shape`.** `dimensions` is optional — some catalogue sources publish only the case/shape code without explicit measurements (e.g. Murata RDE/RCE radial-lead series), so it may legitimately be absent at fetch time.

Also optional: `pinout` and `landPattern` — the **shared PEAS types** (hoisted 2026-08): per-terminal `(pin, name, function)` map (real for polarized anode/cathode parts and multi-terminal feedthrough/X2Y/low-ESL parts) and the manufacturer-recommended land pattern. Note the existing scalar `footprint` field is a mounting AREA in m² — a different concept, deliberately a different name; no module defines its own variant of the shared types.

### dimensions

Physical dimensions of the component. **All fields are optional and nullable.** Use `null` (or omit) for dimensions that do not apply to the form factor (e.g., `diameter` for chip capacitors; `width` and `length` for cylindrical capacitors).

| Field | Type | Nullable | Unit | Description |
|---|---|---|---|---|
| `diameter` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Diameter (cylindrical form factors) |
| `width` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Width / A dimension (rectangular form factors) |
| `length` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Length / B dimension (rectangular form factors) |
| `height` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Height dimension |
| `thickness` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Thickness / T dimension. Chip-style (MLCC) datasheets specify the body as L x W x T, where T is the dimension perpendicular to the mounting plane; unlike the EIA case code (which fixes only L x W), T varies per part with layer count. Kept separate from `height` to stay faithful to datasheet nomenclature. |
| `pitch` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Pin pitch spacing (through-hole form factors) |
| `pinDiameter` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Pin/lead diameter (through-hole form factors) |
| `pinLength` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | meters | Pin/lead length (through-hole form factors) |

### shape

Component shape and assembly information. **Required: `assembly`, `shapeType`.**

| Field | Type | Nullable | Required | Unit | Description |
|---|---|---|---|---|---|
| `assembly` | string (enum) | No | Yes | — | Assembly / mounting type |
| `shapeType` | string | No | Yes | — | Physical shape of the component |
| `volume` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | No | cubic meters | Computed component volume |
| `footprint` | [dimensionWithTolerance](#dimensionwithtolerance) | Yes | No | square meters | PCB footprint area |

#### assembly enum values

| Value | Description |
|---|---|
| `"THT"` | Through-hole technology |
| `"Screw Type"` | Screw terminal mounting |
| `"SMT"` | Surface mount technology |
| `"Snap-In"` | Snap-in mounting (large electrolytic capacitors) |
| `"Chassis Mount"` | Body bolted or strapped to a chassis or panel, with separate electrical terminals (solder lugs or wire leads); the fixing carries no current, unlike `"Screw Type"` |

---

## lifetime

Reliability and lifetime parameters — an `allOf` extension of PEAS `datasheetInfoLifetime` with capacitor-specific end-of-life definitions. **All fields are optional and nullable.** Fields that do not apply to the technology (e.g., Arrhenius parameters for MLCCs) should be `null` or absent.

Inherited from the PEAS base:

| Field | Type | Nullable | Unit | Description |
|---|---|---|---|---|
| `lifetimeEndurance` | number | Yes | hours | Rated endurance life at rated conditions (voltage, temperature) |
| `maxLifetime` | number | Yes | years | Maximum expected service lifetime |
| `aexp` | number | Yes | — | Voltage stress exponent for the lifetime model |
| `bexp` | number | Yes | — | Temperature stress coefficient (Arrhenius exponent) |
| `deltaT0` | number | Yes | °C | Reference temperature differential ΔT0 for the lifetime model |
| `kfactor` | number | Yes | — | K factor (voltage derating exponent or scaling constant) |
| `vxfactor` | number | Yes | — | Vx factor for extended voltage lifetime model |
| `usefulLife` | number | Yes | hours | Useful life (IEC 62863 / IEC 61709: time to specified end-of-life criteria) |

CAS-specific additions:

| Field | Type | Nullable | Unit | Description |
|---|---|---|---|---|
| `endDefinitionC` | number | Yes | % | End-of-life capacitance change (decrease) |
| `endDefinitionEsr` | number | Yes | % | End-of-life ESR change (increase; e.g., 200 means ESR can increase to 3x initial) |
| `eoUsefulLifeC` | number | Yes | % | End-of-useful-life capacitance change (decrease) |
| `eoUsefulLifeR` | number | Yes | % | End-of-useful-life resistance change (increase) |
| `usefulLifeComment` | string | Yes | — | Additional comments about useful life conditions |

**Typical values by technology:**

| Technology | lifetimeEndurance | endDefinitionC | endDefinitionEsr |
|---|---|---|---|
| `aluminum-electrolytic-wet` | 1000--10000 h | 20% | 200% |
| `aluminum-electrolytic-polymer` | 2000--10000 h | 10% | 100% |
| `aluminum-hybrid-polymer` | 2000--10000 h | 15% | 150% |
| `film-*` | 100000 h | 5% | 50% |
| `ceramic-class-1/2` | null (wear-out not applicable) | null | null |

---

## modelParams

Circuit model parameters for SPICE simulation. **All fields are optional and nullable.** Represents a series RLC circuit with a parallel insulation resistance.

| Field | Type | Nullable | Unit | Description |
|---|---|---|---|---|
| `rs` | number | Yes | Ohms | Series resistance (ESR) |
| `cs` | number | Yes | Farads | Series capacitance |
| `ls` | number | Yes | Henries | Series inductance (ESL) |
| `riso` | number | Yes | Ohms | Insulation/isolation resistance (parallel path) |

**Circuit topology:**

```
     Terminal A                          Terminal B
         o                                  o
         |                                  |
         +---[Rs]---[Ls]---+---[Cs]---+-----+
         |                             |
         +----------[Riso]------------+
```

- Rs, Ls, and Cs are in series between the terminals
- Riso is in parallel across the terminals
- Typical Riso values: 1e8 to 1e12 Ohms (electrolytic to ceramic)

---

## factors

Derating factors as functions of frequency and temperature. **All fields are optional.**

| Field | Type | Description |
|---|---|---|
| `rippleCurrentFrequencyFactorFrequency` | number[] | Frequency breakpoints for ripple current derating (Hz) |
| `rippleCurrentFrequencyFactorAmplitude` | number[] | Derating multipliers at each frequency breakpoint (dimensionless) |
| `rippleCurrentTemperatureFactorTemperature` | number[] | Temperature breakpoints for ripple current derating (degrees C) |
| `rippleCurrentTemperatureFactorAmplitude` | number[] | Derating multipliers at each temperature breakpoint (dimensionless) |

**Usage:** To find the derated ripple current at a given frequency and temperature:

```
I_ripple_derated = I_ripple_rated * factor_freq(f_sw) * factor_temp(T_amb)
```

where `factor_freq` and `factor_temp` are obtained by interpolating the respective arrays.

**Example (aluminum electrolytic):**

```json
{
  "rippleCurrentFrequencyFactorFrequency": [120, 1000, 10000, 100000],
  "rippleCurrentFrequencyFactorAmplitude": [0.5, 0.65, 0.85, 1.0],
  "rippleCurrentTemperatureFactorTemperature": [60, 85, 105],
  "rippleCurrentTemperatureFactorAmplitude": [1.5, 1.0, 0.0]
}
```

This means:
- At 120 Hz, ripple current capability is 50% of the rated value
- At 100 kHz, ripple current capability is 100% (the reference frequency)
- At 60 degrees C, the capacitor can handle 150% of rated ripple (because it runs cooler than rated temperature)
- At 105 degrees C (maximum rated), derating reaches 0% (no ripple allowed at max temp)

---

## outputs (outputs.json)

Computed results for **one operating point**; the top-level CAS document holds an **array** of these, aligned positionally with `inputs.operatingPoints`. Each named block is independently optional so partial computations validate; every block is an `allOf` over the PEAS `outputBase` provenance shell — `origin` (`manufacturer`/`measurement`/`simulation`) and `methodUsed` are **required** in every block — and is sealed with `unevaluatedProperties: false`.

| Block | Required field(s) inside | Description |
|---|---|---|
| `esrLosses` | `totalLosses` (W) | Power dissipated by the ESR under the ripple current; optional `esr`, `rippleCurrentRms`, `lossesPerHarmonic`, `conditions` |
| `temperature` | `hotSpotTemperature` (°C) | Self-heating; optional `ambientTemperature`, `temperatureRise` (K), `thermalResistance` (K/W) |
| `effectiveCapacitance` | `effectiveCapacitance` (dimensionWithTolerance, F) | Capacitance after DC-bias and temperature derating; optional `deratingFactor` (0..1], `ratedCapacitance`, `conditions` |
| `impedance` | `impedanceMatrix` | \|Z\| and phase vs. frequency (array of PEAS `complexMatrixAtFrequency`, 1x1 for a two-terminal cap); optional `selfResonantFrequency` (Hz), `esrAtSelfResonance` (Ohm), `esl` (H) |
| `rippleVoltage` | — | Ripple voltage across the terminals: `peakToPeak` (V), `rms` (V), `perHarmonic` |
| `lifetime` | `predictedHours` (dimensionWithTolerance, h) | Predicted lifetime under this stress; optional `predictedYears`, `accelerationFactor`, `ratedLifetime`, `endOfLifeReached`, `endOfLifeMode` (`capacitanceDrop`/`esrRise`/`openCircuit`/`shortCircuit`/`electrolyteDryOut`/`dielectricBreakdown`), `conditions` |
| `reliability` | — | `fit` (failures / 10^9 device-hours), `mtbf` (h), `confidenceLevel` (0..1] |
| `insulation` | — | Insulation coordination figures for film safety / Y-class capacitors (`$ref` to PEAS `outputs/insulationCoordination.json`) |

---

## Utility Types

The canonical shared primitives live in `PEAS/schemas/utils.json` (referenced by absolute `$id` `https://psma.com/peas/utils.json`). `CAS/schemas/utils.json` is only a redirect shim to the PEAS file.

### dimensionWithTolerance

A physical quantity with minimum, nominal, and maximum values. At least one of `minimum`/`nominal`/`maximum` must be present. Closed object.

| Field | Type | Required | Description |
|---|---|---|---|
| `minimum` | number | At least one of min/nom/max | Minimum value |
| `nominal` | number | At least one of min/nom/max | Nominal (typical) value |
| `maximum` | number | At least one of min/nom/max | Maximum value |
| `excludeMinimum` | boolean | No | True if the minimum value is excluded from the range (default false) |
| `excludeMaximum` | boolean | No | True if the maximum value is excluded from the range (default false) |
| `unit` | string | No | Optional SI unit string (e.g. `'F'`, `'V'`, `'m'`); when absent, the unit is implied by the field name |

Examples:

```json
{"nominal": 10e-6}
{"minimum": 8e-6, "nominal": 10e-6, "maximum": 12e-6}
{"minimum": -55, "maximum": 125}
```

### curve

X-Y data points for characteristic curves, optionally labelled and annotated with measurement conditions.

| Field | Type | Description |
|---|---|---|
| `xData` | number[] | X-axis values |
| `yData` | number[] | Y-axis values (same length as xData) |
| `xLabel` | string | Human-readable X-axis label incl. unit (e.g. `"Frequency [Hz]"`) |
| `yLabel` | string | Human-readable Y-axis label incl. unit (e.g. `"ESR [Ω]"`) |
| `conditions` | object | Measurement conditions, e.g. `{"temperature": 25, "voltage": 5}` |

Example:

```json
{
  "xData": [100, 1000, 10000, 100000],
  "yData": [0.5, 0.7, 1.0, 1.2]
}
```

### numberArray

A simple array of numbers.

```json
[120, 1000, 10000, 100000]
```

Used internally by the `factors` section for derating curve breakpoints.

## Provenance (data-source trail)

Every `datasheetInfo` carries an optional `provenance` array recording where its data
came from. Optional and closed, so records without it remain valid. Each entry:

| field | meaning |
|---|---|
| `source` | `manufacturerDatasheet` · `manufacturerParametric` · `manufacturerDatabase` · `distributor` · `librarianEnrichment` · `scrape` · `manual` (required) |
| `sourceName` | human-readable source, e.g. `"TI parametric API"`, `"WE - Passive Components.mdb"`, `"DigiKey"` |
| `sourceUrl` | URL the value came from (optional) |
| `retrievedDate` | `YYYY-MM-DD` (optional) |
| `fields` | which `datasheetInfo` fields this source supplied — for mixed-source records (optional) |

It is a **list**: a record may combine sources (e.g. specs from the datasheet, a rated
voltage from a distributor, a missing field back-filled by librarian enrichment). The
canonical definition lives in `PEAS/schemas/utils.json#/$defs/provenance`.
