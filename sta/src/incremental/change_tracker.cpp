#include "incremental/change_tracker.hpp"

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
        case K::StaAnalysis:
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
        return klass == K::StaCorner || klass == K::StaSupplyVoltage || klass == K::StaScenario;
    }

    bool is_library_class(le::ChangeKlass klass)
    {
        using K = le::ChangeKlass;
        switch (klass)
        {
        case K::StaLibrary:
        case K::StaLibOperatingConditions:
        case K::StaWireLoad:
        case K::StaWireLoadSelection:
        case K::StaLibCell:
        case K::StaLibPin:
        case K::StaLibPinGroup:
        case K::StaLibPgPin:
        case K::StaLibArc:
        case K::StaLibTable:
        case K::StaLibSequential:
        case K::StaLibMode:
        case K::StaLibOcvDerate:
        case K::StaLibCcsnStage:
        case K::StaLibVoltage:
            return true;
        default:
            return false;
        }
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
