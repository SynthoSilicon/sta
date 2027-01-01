#include "results/supply_properties.hpp"

#include "util/tcl_list.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace sta::results
{
    using le::ComputedValue;
    using le::ext::ExtensionContext;
    using le::ext::ReadView;
    using netlist::Index;
    using netlist::none;
    using power::Supplies;

    namespace
    {
        // Null when the design can't be linked: the engine's messages say why, once.
        std::shared_ptr<const Supplies> supplies(ExtensionContext &ctx, const ReadView &view)
        {
            const auto engine = sta::engine(ctx);
            auto found = engine->supplies(view);
            if (found)
                return std::move(*found);
            const util::MessageLog &log = engine->messages();
            if (!log.count(found.error().id))
                engine->messages().report(found.error().id, util::Severity::error, found.error().text + "; supply properties have no value");
            return nullptr;
        }
        ComputedValue named(const Supplies &s, Index supply) { return supply == none ? ComputedValue() : ComputedValue(std::string(s.name(supply))); }

        // A power pin's own supply, whichever side it is; else the side of a signal pin's.
        ComputedValue of_pin(const Supplies &s, const le::OccurrenceOf<le::PinId> &id, const ReadView &view, bool power)
        {
            if (const Index pin = s.netlist()->pin(id); pin != none)
            {
                const power::Rails rails = s.rails(pin);
                return named(s, power ? rails.power : rails.ground);
            }
            const le::PinData *data = view.root().get_pin(id.id);
            const Index leaf = data ? s.netlist()->instance({data->instance, id.occurrence}) : none;
            const le::liberty::CompiledCell *cell = leaf == none ? nullptr : s.cells()->leaves[leaf].cell;
            if (!cell)
                return std::monostate{};
            const auto pg = std::ranges::find(cell->pg_pins, data->name, &le::liberty::CompiledPgPin::name);
            if (pg == cell->pg_pins.end() || power::is_ground(*pg) == power)
                return std::monostate{};
            return named(s, s.pg_supply(leaf, static_cast<std::size_t>(pg - cell->pg_pins.begin())));
        }
    }

    void register_supply_properties(le::ext::Registry &registry)
    {
        for (const bool power : {true, false})
        {
            const std::string name = power ? "sta_power_supply" : "sta_ground_supply";
            registry.add_property<le::PinId>({.name = name, .description = power ? "The supply that a high signal has the voltage of" : "The supply that a low signal has the voltage of"},
                                             [power](ExtensionContext &ctx, const ReadView &view, le::PinId id, const le::Occurrence &where) -> ComputedValue
                                             {
                                                 const auto s = supplies(ctx, view);
                                                 return s ? of_pin(*s, {id, where}, view, power) : ComputedValue();
                                             });
            registry.add_property<le::PortId>({.name = name, .description = power ? "The power supply of what is outside" : "The ground of what is outside"},
                                              [power](ExtensionContext &ctx, const ReadView &view, le::PortId id, const le::Occurrence &where) -> ComputedValue
                                              {
                                                  // The top design's only: a block's is a point of a net.
                                                  const auto s = where.empty() ? supplies(ctx, view) : nullptr;
                                                  const Index port = s ? s->netlist()->port(id) : none;
                                                  if (port == none)
                                                      return std::monostate{};
                                                  const power::Rails rails = s->rails(port);
                                                  return named(*s, power ? rails.power : rails.ground);
                                              });
        }
        registry.add_property<le::InstanceId>({.name = "sta_power_domain", .description = "The power domain it is in"},
                                              [](ExtensionContext &ctx, const ReadView &view, le::InstanceId id, const le::Occurrence &where) -> ComputedValue
                                              {
                                                  const auto s = supplies(ctx, view);
                                                  if (!s)
                                                      return std::monostate{};
                                                  Index domain = none;
                                                  if (const Index leaf = s->netlist()->instance({id, where}); leaf != none)
                                                      domain = s->domain(leaf);
                                                  else
                                                  {
                                                      le::Occurrence inside = where;
                                                      inside.path.push_back(id);
                                                      if (const Index hier = s->netlist()->hier_instance(inside); hier != none)
                                                          domain = s->hier_domain(hier);
                                                  }
                                                  return domain == none ? ComputedValue() : ComputedValue(view.format_token(s->domains()[domain].id));
                                              });
        registry.add_property<le::InstanceId>({.name = "sta_supplies", .description = "Its power pins and their supplies, as a list of names in turn"},
                                              [](ExtensionContext &ctx, const ReadView &view, le::InstanceId id, const le::Occurrence &where) -> ComputedValue
                                              {
                                                  const auto s = supplies(ctx, view);
                                                  const Index leaf = s ? s->netlist()->instance({id, where}) : none;
                                                  const le::liberty::CompiledCell *cell = leaf == none ? nullptr : s->cells()->leaves[leaf].cell;
                                                  if (!cell)
                                                      return std::monostate{};
                                                  std::vector<std::string> out;
                                                  for (std::size_t pg = 0; pg < cell->pg_pins.size(); ++pg)
                                                      if (const Index supply = s->pg_supply(leaf, pg); supply != none)
                                                      {
                                                          out.push_back(cell->pg_pins[pg].name);
                                                          out.emplace_back(s->name(supply));
                                                      }
                                                  return out.empty() ? ComputedValue() : ComputedValue(util::join_tcl_list(out));
                                              });
    }
}
