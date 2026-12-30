#include "incremental/change_tracker.hpp"

#include "liberty/session.hpp"

#include <algorithm>
#include <utility>

namespace sta::incremental
{
    bool is_netlist_class(le::ChangeKlass klass)
    {
        using K = le::ChangeKlass;
        switch (klass)
        {
        case K::Library:
        case K::Design:
        case K::Schematic:
        case K::Instance:
        case K::Pin:
        case K::Port:
        case K::PortBus:
        case K::Net:
        case K::NetBus:
        case K::Layout:
        case K::Placement:
            return true;
        default:
            return false;
        }
    }

    bool is_constraint_class(le::ChangeKlass klass)
    {
        using K = le::ChangeKlass;
        switch (klass)
        {
        case K::StaMode:
        case K::StaClock:
        case K::StaClockLatency:
        case K::StaClockUncertainty:
        case K::StaClockTransition:
        case K::StaPropagatedClock:
        case K::StaClockGroups:
        case K::StaClockSense:
        case K::StaIdealNetwork:
        case K::StaIdealLatency:
        case K::StaIdealTransition:
        case K::StaClockGatingCheck:
        case K::StaMinPulseWidth:
        case K::StaMaxTimeBorrow:
        case K::StaClockJitter:
        case K::StaIoDelay:
        case K::StaPortLoad:
        case K::StaDrivingCell:
        case K::StaDrive:
        case K::StaInputTransition:
        case K::StaFanoutLoad:
        case K::StaPortFanoutNumber:
        case K::StaResistance:
        case K::StaDrvLimit:
        case K::StaCaseAnalysis:
        case K::StaDisableTiming:
        case K::StaDataCheck:
        case K::StaDerate:
        case K::StaException:
        case K::StaExceptionPoint:
        case K::StaPathGroup:
        case K::StaOperatingConditions:
        case K::StaWireLoadSetting:
        case K::StaVoltage:
        case K::StaVoltageArea:
        case K::StaLevelShifterRule:
        case K::StaDesignLimit:
            return true;
        default:
            return false;
        }
    }

    bool is_scenario_class(le::ChangeKlass klass)
    {
        using K = le::ChangeKlass;
        return klass == K::StaCorner || klass == K::StaSupplyVoltage || klass == K::StaVoltageException || klass == K::StaCellVariation || klass == K::StaDepthDerate || klass == K::StaScenario || klass == K::StaCrosstalkIgnore ||
               klass == K::StaDelayOverride || klass == K::StaTransitionOverride || klass == K::StaCheckOverride;
    }

    bool is_place_class(le::ChangeKlass klass)
    {
        using K = le::ChangeKlass;
        return klass == K::Placement || klass == K::Layout || klass == K::Technology;
    }

    bool is_library_class(le::ChangeKlass klass) { return liberty::is_library_class(klass); }

    bool is_parasitics_class(le::ChangeKlass klass) { return klass == le::ChangeKlass::RcCorner || klass == le::ChangeKlass::NetParasitics; }

    bool is_power_intent_class(le::ChangeKlass klass)
    {
        using K = le::ChangeKlass;
        switch (klass)
        {
        case K::UpfPowerIntent:
        case K::UpfPowerDomain:
        case K::UpfIsolation:
        case K::UpfLevelShifter:
        case K::UpfRetention:
        case K::UpfSupplyPort:
        case K::UpfSupplyNet:
        case K::UpfSupplySet:
        case K::UpfSupplyFunction:
        case K::UpfSupplyConnection:
        case K::UpfPowerSwitch:
        case K::UpfPortAttribute:
        case K::UpfControlSignal:
        case K::UpfSupplyState:
        case K::UpfPowerState:
        case K::UpfStateTerm:
        case K::UpfPst:
        case K::UpfPstState:
            return true;
        default:
            return false;
        }
    }

    bool is_result_class(le::ChangeKlass klass) { return std::ranges::find(result_classes, klass) != std::ranges::end(result_classes); }

    bool is_input_class(le::ChangeKlass klass)
    {
        return klass == le::ChangeKlass::StaAnalysis || klass == le::ChangeKlass::StaVoltageModel || is_netlist_class(klass) || is_place_class(klass) || is_constraint_class(klass) || is_scenario_class(klass) || is_library_class(klass) ||
               is_parasitics_class(klass) || is_power_intent_class(klass);
    }

    void ChangeTracker::note(const le::ext::MutationEvent &event)
    {
        std::lock_guard lock(mutex_);
        if (pending_.everything)
            return;
        // STA's own classes are classified as they arrive, so the flag survives
        // the entries being dropped below.
        for (const le::ChangeLogEntry &change : event.changes)
        {
            if (change.klass == le::ChangeKlass::StaAnalysis)
                pending_.options_changed = true;
            else if (is_library_class(change.klass))
                pending_.libraries_changed = true;
            else if (is_constraint_class(change.klass))
                pending_.constraints_changed = true;
            else if (is_scenario_class(change.klass))
                pending_.scenarios_changed = true;
        }
        if (event.everything || pending_.entries.size() + event.changes.size() > max_entries)
        {
            pending_.everything = true;
            pending_.options_changed = true;
            pending_.libraries_changed = true;
            pending_.constraints_changed = true;
            pending_.scenarios_changed = true;
            pending_.entries = {};
            return;
        }
        pending_.entries.insert(pending_.entries.end(), event.changes.begin(), event.changes.end());
    }

    Changes ChangeTracker::take()
    {
        std::lock_guard lock(mutex_);
        return std::exchange(pending_, Changes{});
    }

    bool ChangeTracker::empty() const
    {
        std::lock_guard lock(mutex_);
        return !pending_.everything && pending_.entries.empty();
    }

    std::size_t ChangeTracker::size() const
    {
        std::lock_guard lock(mutex_);
        return pending_.entries.size();
    }
}
