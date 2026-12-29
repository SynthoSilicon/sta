#include "incremental/invalidation.hpp"

namespace sta::incremental
{
    std::optional<Scope> invalidation(le::ChangeKlass klass)
    {
        using K = le::ChangeKlass;
        switch (klass)
        {
        case K::StaAnalysis:
        case K::StaMode:
        case K::StaScenario:
            return Scope::everything;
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
            return Scope::clock_network;
        case K::StaIoDelay:
        case K::StaPortLoad:
        case K::StaDrivingCell:
        case K::StaDrive:
        case K::StaInputTransition:
        case K::StaFanoutLoad:
        case K::StaPortFanoutNumber:
            return Scope::port_fanout;
        case K::StaCaseAnalysis:
        case K::StaDisableTiming:
            return Scope::edge_enables;
        case K::StaException:
        case K::StaExceptionPoint:
        case K::StaPathGroup:
            return Scope::exception_cones;
        case K::StaDataCheck:
        case K::StaDrvLimit:
            return Scope::checks;
        case K::StaResistance:
        case K::StaDerate:
        case K::StaOperatingConditions:
        case K::StaWireLoadSetting:
        case K::StaVoltage:
        case K::StaVoltageModel: // for voltage_scaling interpolate
        case K::StaCrosstalkIgnore:
        case K::StaDelayOverride:
        case K::StaTransitionOverride:
        case K::StaCheckOverride:
        case K::StaCellVariation:
        case K::StaDepthDerate:
            return Scope::delays;
        case K::StaVoltageArea:
        case K::StaLevelShifterRule:
        case K::StaDesignLimit:
        case K::StaSpiceSetup:
        case K::StaSpiceModel:
        case K::StaSpiceCorner:
        case K::StaSpiceSupply:
        case K::StaSpicePinMap:
        case K::StaSnapshot:
        case K::StaSummary:
        case K::StaPath:
        case K::StaClockCheck:
        case K::StaPathStep:
        case K::StaGlitch:
        case K::StaNeighbour:
        case K::StaCorrelationRun:
        case K::StaCorrelationResult:
        case K::StaMessage:
        case K::StaDelayCalculation:
        case K::StaDelayNeighbour:
        case K::StaViolation:
            return Scope::none;
        case K::StaCorner:
        case K::StaSupplyVoltage:
        case K::StaVoltageException:
        case K::LibertyLibrary:
        case K::LibertyVoltage:
        case K::LibertyOperatingConditions:
        case K::LibertyWireLoad:
        case K::LibertyWireLoadSelection:
        case K::LibertyCell:
        case K::LibertyPin:
        case K::LibertyPinGroup:
        case K::LibertyPgPin:
        case K::LibertyArc:
        case K::LibertyTable:
        case K::LibertySequential:
        case K::LibertyMode:
        case K::LibertyOcvDerate:
        case K::LibertyCcsnStage:
            return Scope::rebind;
        default:
            return std::nullopt;
        }
    }

    std::string_view scope_name(Scope scope)
    {
        switch (scope)
        {
        case Scope::none:
            return "none";
        case Scope::clock_network:
            return "clock_network";
        case Scope::port_fanout:
            return "port_fanout";
        case Scope::edge_enables:
            return "edge_enables";
        case Scope::exception_cones:
            return "exception_cones";
        case Scope::checks:
            return "checks";
        case Scope::delays:
            return "delays";
        case Scope::rebind:
            return "rebind";
        case Scope::everything:
            return "everything";
        case Scope::ignored:
            return "ignored";
        }
        return "?";
    }
}
