#include "spice/chain.hpp"

#include <format>

namespace sta::spice
{
    namespace
    {
        // Goes through the phases with the cells' logic: whether every cell ends with
        // its arc's transition, from the other level; else the one that doesn't.
        int first_wrong(std::span<const Link> links, const Chain &chain)
        {
            const auto bit = [](Level level) { return level == Level::low ? Bit(false) : level == Level::high ? Bit(true) : Bit{}; };
            std::vector<CellLogic::Inputs> inputs;
            std::vector<CellLogic::State> states;
            std::vector<Level> before(links.size()), now(links.size());
            Bit drive = chain.start;
            for (std::size_t i = 0; i < links.size(); ++i)
            {
                const Link &link = links[i];
                inputs.push_back(link.way.start);
                inputs[i][link.from_pin] = drive;
                states.push_back(link.logic->settle(inputs[i]));
                now[i] = link.logic->level(link.to_pin, inputs[i], states[i]);
                drive = bit(now[i]);
            }
            for (const Phase &phase : chain.phases)
            {
                before = now;
                drive = phase.link < 0 ? Bit(phase.rise) : drive;
                for (std::size_t i = phase.link < 0 ? 0 : static_cast<std::size_t>(phase.link); i < links.size(); ++i)
                {
                    const Link &link = links[i];
                    CellLogic::Inputs after = inputs[i];
                    if (static_cast<int>(i) == phase.link)
                        after[phase.pin] = phase.rise;
                    else
                        after[link.from_pin] = drive;
                    states[i] = link.logic->next(states[i], inputs[i], after);
                    inputs[i] = std::move(after);
                    now[i] = link.logic->level(link.to_pin, inputs[i], states[i]);
                    drive = bit(now[i]);
                }
            }
            for (std::size_t i = 0; i < links.size(); ++i)
                if (const auto &levels = links[i].way.levels; before[i] != levels[levels.size() - 2] || now[i] != levels.back())
                    return static_cast<int>(i);
            return -1;
        }
    }

    bool follows(const Link &link, bool start)
    {
        CellLogic::Inputs inputs = link.way.start;
        inputs[link.from_pin] = start;
        CellLogic::State state = link.logic->settle(inputs);
        for (int change = 0; change < 4; ++change)
        {
            const bool high = (*inputs[link.from_pin] == link.from_rise) == link.to_rise;
            if (link.logic->level(link.to_pin, inputs, state) != (high ? Level::high : Level::low))
                return false;
            CellLogic::Inputs after = inputs;
            after[link.from_pin] = !*after[link.from_pin];
            state = link.logic->next(state, inputs, after);
            inputs = std::move(after);
        }
        return true;
    }

    Result<Chain> chain(std::span<const Link> links, bool rise)
    {
        Chain out;
        out.start = !rise;
        // Whether the source is as after its measured change. The cells before one pass
        // both its levels on, so that cell's from pin is then as after its own.
        bool after = false;
        const auto toggle = [&]
        {
            after = !after;
            out.phases.push_back({.rise = after == rise});
        };
        for (std::size_t i = 0; i < links.size(); ++i)
        {
            const Link &link = links[i];
            if (link.way.changes.size() == 1)
                continue;
            if (const bool wanted = link.way.start[link.from_pin] == Bit(link.from_rise); wanted != after)
            {
                if (out.phases.empty())
                {
                    after = wanted;
                    out.start = after == rise;
                }
                else
                    toggle();
            }
            for (std::size_t c = 0; c + 1 < link.way.changes.size(); ++c)
            {
                const Change &change = link.way.changes[c];
                if (change.pin == link.from_pin)
                    toggle();
                else
                    out.phases.push_back({static_cast<int>(i), change.pin, change.rise});
            }
        }
        if (after)
            toggle();
        toggle();
        if (const int wrong = first_wrong(links, out); wrong >= 0)
            return fail("STA-SPC-011", std::format("{} can't be made ready to switch together with the cells around it", links[wrong].name));
        return out;
    }
}
