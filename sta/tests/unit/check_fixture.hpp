#pragma once
// A timed design whose checks are read by pin and kind.

#include "path_listing.hpp"

#include "model/analysis.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

namespace sta::test
{
    struct Checks : Paths
    {
        using Paths::Paths;

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(sta::model::set_option(view, name, value));
        }
        void undo() { ASSERT_TRUE(session.write().undo()); }
        std::vector<Check> at(const char *pin, CheckKind kind)
        {
            std::vector<Check> out;
            const Slacks &s = slacks();
            s.for_each_check(s.arrivals().graph().vertex(netlist->find_pin(pin), false),
                             [&](const Check &c)
                             {
                                 if (c.kind == kind)
                                     out.push_back(c);
                             });
            return out;
        }
        Check worst(const char *pin, CheckKind kind)
        {
            const auto all = at(pin, kind);
            EXPECT_FALSE(all.empty()) << pin;
            return all.empty() ? Check{} : *std::ranges::min_element(all, {}, &Check::slack);
        }
        double slack(const char *pin, CheckKind kind) { return worst(pin, kind).slack(); }
    };
}
