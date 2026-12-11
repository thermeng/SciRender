#pragma once

#include "cfd/cfd_types.h"

#include <QByteArray>
#include <QDataStream>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

#include <functional>
#include <string>
#include <vector>

namespace cfd {
namespace detail {

// A single serialized field: its JSON name plus how to read it from a struct
// into JSON and how to write it back from JSON into the struct. One table per
// struct is shared by both serialize and deserialize, so a field added (or
// renamed) here is automatically mirrored in both directions -- the previous
// mirror-pair drift surface is closed.

template<typename Struct>
struct Field {
    const char* name;
    std::function<QJsonValue(const Struct&)> toJson;
    std::function<bool(Struct&, const QJsonValue&)> fromJson;
};

// ---------- field factories (one per C++ type) ----------

// double: QJsonValue(double); toDouble(default=current).
template<typename Struct, typename T>
inline Field<Struct> dbl(const char* name, T Struct::*m) {
    return Field<Struct>{
        name,
        [m](const Struct& s) { return QJsonValue(s.*m); },
        [m](Struct& s, const QJsonValue& v) {
            if (!v.isDouble()) return false;
            s.*m = v.toDouble(s.*m);
            return true;
        }};
}

// integral stored as qint64 (size_t): toVariant().toULongLong() (no default,
// matches legacy behaviour of 0 for a missing key).
template<typename Struct, typename T>
inline Field<Struct> num(const char* name, T Struct::*m) {
    return Field<Struct>{
        name,
        [m](const Struct& s) { return QJsonValue(static_cast<qint64>(s.*m)); },
        [m](Struct& s, const QJsonValue& v) {
            if (!v.isDouble()) return false;
            s.*m = static_cast<T>(v.toVariant().toULongLong());
            return true;
        }};
}

// bool: toBool(default=current).
template<typename Struct, typename T>
inline Field<Struct> flg(const char* name, T Struct::*m) {
    return Field<Struct>{
        name,
        [m](const Struct& s) { return QJsonValue(s.*m); },
        [m](Struct& s, const QJsonValue& v) {
            if (!v.isBool()) return false;
            s.*m = static_cast<T>(v.toBool(static_cast<bool>(s.*m)));
            return true;
        }};
}

// int: toInt(default=current).
template<typename Struct, typename T>
inline Field<Struct> i32(const char* name, T Struct::*m) {
    return Field<Struct>{
        name,
        [m](const Struct& s) { return QJsonValue(static_cast<int>(s.*m)); },
        [m](Struct& s, const QJsonValue& v) {
            // A missing key keeps the struct's current value so case
            // files written before the field existed still load.
            if (!v.isUndefined() && !v.isDouble()) return false;
            if (v.isDouble())
            s.*m = static_cast<T>(v.toInt(static_cast<int>(s.*m)));
            return true;
        }};
}

// enum stored as int: toInt(default=current) cast back to enum.
template<typename Struct, typename T>
inline Field<Struct> enm(const char* name, T Struct::*m) {
    return Field<Struct>{
        name,
        [m](const Struct& s) { return QJsonValue(static_cast<int>(s.*m)); },
        [m](Struct& s, const QJsonValue& v) {
            // A missing key keeps the current value so case files
            // written before the field existed still load.
            if (!v.isUndefined() && !v.isDouble()) return false;
            if (v.isDouble())
                s.*m = static_cast<T>(v.toInt(static_cast<int>(s.*m)));
            return true;
        }};
}

// std::string: from/to QString; toString(default=current).
template<typename Struct, typename T>
inline Field<Struct> str(const char* name, T Struct::*m) {
    return Field<Struct>{
        name,
        [m](const Struct& s) { return QJsonValue(QString::fromUtf8(s.*m)); },
        [m](Struct& s, const QJsonValue& v) {
            if (!v.isString()) return false;
            s.*m = v.toString(QString::fromUtf8(s.*m)).toStdString();
            return true;
        }};
}

// ---------- generic object helpers ----------

template<typename Struct>
inline QJsonObject writeObject(const Struct& s,
                               const std::vector<Field<Struct>>& fields) {
    QJsonObject o;
    for (const auto& f : fields) o[QString::fromUtf8(f.name)] = f.toJson(s);
    return o;
}

template<typename Struct>
inline bool readObject(Struct& s, const QJsonObject& o,
                       const std::vector<Field<Struct>>& fields) {
    bool ok = true;
    for (const auto& f : fields) {
        const QJsonValue v = o.value(QString::fromUtf8(f.name));
        // A key that a newer build added is absent from older case files.
        // Skipping it keeps the struct's current (default) value, which is what
        // keeps existing files loadable across schema changes. Treating absence
        // as a parse failure made every added field reject every old file.
        if (v.isUndefined()) continue;
        if (!f.fromJson(s, v)) ok = false;
    }
    return ok;
}

// ---------- TransientSettings ----------

inline const std::vector<Field<TransientSettings>>& transientFields() {
    using F = detail::Field<TransientSettings>;
    static const std::vector<F> fields{
        flg("enabled", &TransientSettings::enabled),
        dbl("dt", &TransientSettings::dt),
        enm("timeScheme", &TransientSettings::timeScheme),
        flg("adaptiveCfl", &TransientSettings::adaptiveCfl),
        dbl("cfl", &TransientSettings::cfl),
        dbl("minDt", &TransientSettings::minDt),
        dbl("maxDt", &TransientSettings::maxDt),
        i32("writeInterval", &TransientSettings::writeInterval),
        i32("pressureCorrectors", &TransientSettings::pressureCorrectors),
        str("pvdFile", &TransientSettings::pvdFile),
    };
    return fields;
}

inline QJsonObject serializeTransient(const TransientSettings& s) {
    return writeObject(s, transientFields());
}

inline bool deserializeTransient(const QJsonObject& o, TransientSettings& s) {
    return readObject(s, o, transientFields());
}

// ---------- AmgSettings ----------
//
// Stored as a nested object under "pressureAmg" / "momentumAmg". A missing key
// keeps the struct's current value (the field factories default to it), so
// case files written before the AMG properties existed still load.

inline const std::vector<Field<AmgSettings>>& amgFields() {
    using F = detail::Field<AmgSettings>;
    static const std::vector<F> fields{
        i32("maxIterations", &AmgSettings::maxIterations),
        dbl("tolerance", &AmgSettings::tolerance),
        enm("verbosity", &AmgSettings::verbosity),
        enm("cycleType", &AmgSettings::cycleType),
        enm("acceleration", &AmgSettings::acceleration),
        i32("preSweeps", &AmgSettings::preSweeps),
        i32("postSweeps", &AmgSettings::postSweeps),
        i32("maxLevels", &AmgSettings::maxLevels),
        i32("coarseningGroupSize", &AmgSettings::coarseningGroupSize),
        dbl("stagnationFactor", &AmgSettings::stagnationFactor),
        i32("stagnationMinIter", &AmgSettings::stagnationMinIter),
        dbl("stagnationLooseFactor", &AmgSettings::stagnationLooseFactor),
        dbl("flexResidualReduction", &AmgSettings::flexResidualReduction),
        dbl("flexTerminationTol", &AmgSettings::flexTerminationTol),
        i32("flexMaxSweeps", &AmgSettings::flexMaxSweeps),
        flg("smoothedProlongation", &AmgSettings::smoothedProlongation),
        dbl("saOmega", &AmgSettings::saOmega),
        i32("saDegree", &AmgSettings::saDegree)
    };
    return fields;
}
inline QJsonObject serializeAmg(const AmgSettings& s) {
    return writeObject(s, amgFields());
}

inline bool deserializeAmg(const QJsonObject& o, AmgSettings& s) {
    return readObject(s, o, amgFields());
}

// ---------- StoppingCriteria ----------
//
// Stored as a nested object under "stopping". A missing key keeps the struct's
// current value (defaults), so case files written before stopping criteria
// existed still load.
inline QJsonObject serializeStopping(const StoppingCriteria& s) {
    QJsonObject o;
    o["defaultTolerance"] = s.defaultTolerance;
    QJsonArray eqArr;
    for (const auto& eq : s.equations) {
        QJsonObject e;
        e["enabled"] = eq.enabled;
        if (eq.tolerance) e["tolerance"] = *eq.tolerance;
        eqArr.append(e);
    }
    o["equations"] = eqArr;
    QJsonObject steady;
    steady["maxIterations"] = QJsonValue(static_cast<qint64>(s.steady.maxIterations));
    if (s.steady.fixedIterations)
        steady["fixedIterations"] = QJsonValue(static_cast<qint64>(*s.steady.fixedIterations));
    steady["convergenceHoldIterations"] = s.steady.convergenceHoldIterations;
    o["steady"] = steady;
    QJsonObject trans;
    trans["tEnd"] = s.transient.tEnd;
    trans["maxTimeSteps"] = QJsonValue(static_cast<qint64>(s.transient.maxTimeSteps));
    o["transient"] = trans;
    return o;
}

inline bool deserializeStopping(const QJsonObject& o, StoppingCriteria& s) {
    // Older files carry fewer equations (e.g. 6 before Energy): pad with
    // default criteria so index-based access stays in bounds.
    if (s.equations.size() < kResidualEquationCount)
        s.equations.resize(kResidualEquationCount);
    if (o.value("defaultTolerance").isDouble())
        s.defaultTolerance = o.value("defaultTolerance").toDouble();
    if (o.value("equations").isArray()) {
        QJsonArray eqArr = o.value("equations").toArray();
        for (int i = 0; i < eqArr.size() && i < (int)kResidualEquationCount; ++i) {
            QJsonObject e = eqArr[i].toObject();
            s.equations[i].enabled = e.value("enabled").toBool(true);
            if (e.value("tolerance").isDouble())
                s.equations[i].tolerance = e.value("tolerance").toDouble();
        }
    }
    if (o.value("steady").isObject()) {
        QJsonObject st = o.value("steady").toObject();
        if (st.value("maxIterations").isDouble())
            s.steady.maxIterations = static_cast<std::size_t>(st.value("maxIterations").toVariant().toULongLong());
        if (st.value("fixedIterations").isDouble())
            s.steady.fixedIterations = static_cast<std::size_t>(st.value("fixedIterations").toVariant().toULongLong());
        if (st.value("convergenceHoldIterations").isDouble())
            s.steady.convergenceHoldIterations = st.value("convergenceHoldIterations").toInt();
    }
    if (o.value("transient").isObject()) {
        QJsonObject tr = o.value("transient").toObject();
        if (tr.value("tEnd").isDouble()) s.transient.tEnd = tr.value("tEnd").toDouble();
        if (tr.value("maxTimeSteps").isDouble())
            s.transient.maxTimeSteps = static_cast<std::size_t>(
                tr.value("maxTimeSteps").toVariant().toULongLong());
    }
    return true;
}

// ---------- PatchBC ----------

inline const std::vector<Field<PatchBC>>& patchBCFields() {
    using F = detail::Field<PatchBC>;
    static const std::vector<F> fields{
        str("patchName", &PatchBC::patchName),
        enm("type", &PatchBC::type),
        dbl("u", &PatchBC::u),
        dbl("v", &PatchBC::v),
        dbl("w", &PatchBC::w),
        enm("velocitySpec", &PatchBC::velocitySpec),
        dbl("normalVelocity", &PatchBC::normalVelocity),
        dbl("pressure", &PatchBC::pressure),
        flg("suppressBackflow", &PatchBC::suppressBackflow),
        dbl("backflowU", &PatchBC::backflowU),
        dbl("backflowV", &PatchBC::backflowV),
        dbl("backflowW", &PatchBC::backflowW),
        dbl("backflowK", &PatchBC::backflowK),
        dbl("backflowOmega", &PatchBC::backflowOmega),
        dbl("kInlet", &PatchBC::kInlet),
        dbl("omegaInlet", &PatchBC::omegaInlet),
        dbl("turbulenceIntensity", &PatchBC::turbulenceIntensity),
        dbl("turbulentViscosityRatio", &PatchBC::turbulentViscosityRatio),
        Field<PatchBC>{
            "temperature",
            [](const PatchBC& p) {
                return p.temperature ? QJsonValue(*p.temperature) : QJsonValue(QJsonValue::Null);
            },
            [](PatchBC& p, const QJsonValue& v) {
                if (v.isDouble()) p.temperature = v.toDouble();
                else p.temperature.reset();
                return true;
            },
        },
    };
    return fields;
}

// ---------- CaseSettings ----------

inline const std::vector<Field<CaseSettings>>& caseSettingsFields() {
    using F = detail::Field<CaseSettings>;
    static const std::vector<F> fields{
        dbl("rho", &CaseSettings::rho),
        dbl("nu", &CaseSettings::nu),
        str("materialName", &CaseSettings::materialName),
        Field<CaseSettings>{
            "stopping",
            [](const CaseSettings& s) { return serializeStopping(s.stopping); },
            [](CaseSettings& s, const QJsonValue& v) {
                return deserializeStopping(v.toObject(), s.stopping);
            },
        },
        flg("normalizeResiduals", &CaseSettings::normalizeResiduals),
        num("residualNormalizationIterations", &CaseSettings::residualNormalizationIterations),
        dbl("alphaU", &CaseSettings::alphaU),
        dbl("alphaP", &CaseSettings::alphaP),
        flg("simplec", &CaseSettings::simplec),
        i32("scheme", &CaseSettings::scheme),
        i32("gradientScheme", &CaseSettings::gradientScheme),
        i32("limiterKind", &CaseSettings::limiterKind),
        i32("limiterAggregation", &CaseSettings::limiterAggregation),
        i32("limiterSpan", &CaseSettings::limiterSpan),
        dbl("limiterK", &CaseSettings::limiterK),
        dbl("cubicTransition", &CaseSettings::cubicTransition),
        flg("turbulence", &CaseSettings::turbulence),
        flg("wallFunction", &CaseSettings::wallFunction),
        i32("wallTreatment", &CaseSettings::wallTreatment),
        dbl("alphaK", &CaseSettings::alphaK),
        dbl("alphaOmega", &CaseSettings::alphaOmega),
        flg("energy", &CaseSettings::energy),
        dbl("cp", &CaseSettings::cp),
        dbl("conductivity", &CaseSettings::conductivity),
        dbl("alphaT", &CaseSettings::alphaT),
        flg("buoyancy", &CaseSettings::buoyancy),
        dbl("gravityX", &CaseSettings::gravityX),
        dbl("gravityY", &CaseSettings::gravityY),
        dbl("gravityZ", &CaseSettings::gravityZ),
        dbl("beta", &CaseSettings::beta),
        dbl("tRef", &CaseSettings::tRef),
        num("pressureRefCell", &CaseSettings::pressureRefCell),
        flg("limitPressureCorrection", &CaseSettings::limitPressureCorrection),
        dbl("pressureCorrectionLimit", &CaseSettings::pressureCorrectionLimit),
        num("printFrequency", &CaseSettings::printFrequency),
        num("residualHistoryWindow", &CaseSettings::residualHistoryWindow),
        flg("printResidentSet", &CaseSettings::printResidentSet),
        flg("printIterationTime", &CaseSettings::printIterationTime),
        flg("printTotalTime", &CaseSettings::printTotalTime),
        i32("numThreads", &CaseSettings::numThreads),
        i32("visualizationInterval", &CaseSettings::visualizationInterval),
        enm("resultUpdateMode", &CaseSettings::resultUpdateMode),
        dbl("resultUpdateTimeInterval", &CaseSettings::resultUpdateTimeInterval),
        i32("pressureAmgPreconditionerCycles", &CaseSettings::pressureAmgPreconditionerCycles),
        flg("momentumAmgAsSolver", &CaseSettings::momentumAmgAsSolver),
        i32("momentumAmgCycles", &CaseSettings::momentumAmgCycles),
        dbl("momentumAmgMaxResidual", &CaseSettings::momentumAmgMaxResidual),
        i32("turbulenceAmgCycles", &CaseSettings::turbulenceAmgCycles),
        dbl("turbulenceAmgMaxResidual", &CaseSettings::turbulenceAmgMaxResidual),
        flg("momentumSolverStats", &CaseSettings::momentumSolverStats),
        flg("pressureSolverStats", &CaseSettings::pressureSolverStats),
        Field<CaseSettings>{
            "transient",
            [](const CaseSettings& s) { return serializeTransient(s.transient); },
            [](CaseSettings& s, const QJsonValue& v) {
                return deserializeTransient(v.toObject(), s.transient);
            },
        },
        Field<CaseSettings>{
            "pressureAmg",
            [](const CaseSettings& s) { return serializeAmg(s.pressureAmg); },
            [](CaseSettings& s, const QJsonValue& v) {
                return deserializeAmg(v.toObject(), s.pressureAmg);
            },
        },
        Field<CaseSettings>{
            "momentumAmg",
            [](const CaseSettings& s) { return serializeAmg(s.momentumAmg); },
            [](CaseSettings& s, const QJsonValue& v) {
                return deserializeAmg(v.toObject(), s.momentumAmg);
            },
        },
        Field<CaseSettings>{
            "turbulenceAmg",
            [](const CaseSettings& s) { return serializeAmg(s.turbulenceAmg); },
            [](CaseSettings& s, const QJsonValue& v) {
                return deserializeAmg(v.toObject(), s.turbulenceAmg);
            },
        },
    };
    return fields;
}

} // namespace detail

// Qt-based case settings/BC codec. Keeps the SCFD file format's JSON payload
// in one place so CfdController only handles file I/O and thread orchestration.
// Serialize and deserialize share a single field table (see detail::*), so a
// field added here is automatically mirrored in both directions.
inline QByteArray serializeCaseSettings(const CaseSettings& s,
                                        const std::vector<PatchBC>& patchBCs) {
    QJsonObject o = detail::writeObject(s, detail::caseSettingsFields());

    QJsonArray bcArr;
    for (const auto& pbc : patchBCs) {
        bcArr.append(detail::writeObject(pbc, detail::patchBCFields()));
    }
    o["patchBCs"] = bcArr;

    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

inline bool deserializeCaseSettings(const QByteArray& settings, CaseSettings& s,
                                    std::vector<PatchBC>& patchBCs) {
    QJsonDocument doc = QJsonDocument::fromJson(settings);
    if (!doc.isObject()) return false;
    const QJsonObject o = doc.object();

    if (!detail::readObject(s, o, detail::caseSettingsFields())) return false;

    const QJsonArray bcArr = o.value("patchBCs").toArray();
    patchBCs.clear();
    if (!bcArr.isEmpty()) {
        for (const auto& v : bcArr) {
            cfd::PatchBC pbc;
            detail::readObject(pbc, v.toObject(), detail::patchBCFields());
            patchBCs.push_back(pbc);
        }
    }
    return true;
}

} // namespace cfd
