#pragma once
// Power intent in a test's design, a UPF command at a time.

#include "design_fixture.hpp"

#include <upf/reader.hpp>

#include <gtest/gtest.h>

#include <string_view>
#include <vector>

namespace sta::test
{
    inline void upf_lines(DesignFixture &f, const std::vector<std::string_view> &lines)
    {
        upf::Messages messages;
        le::ext::WriteView view = f.session.write("upf");
        for (const std::string_view line : lines)
        {
            const auto done = upf::exec(view, line, "t.upf:1", messages);
            ASSERT_TRUE(done) << line << ": " << upf::describe(done.error());
        }
    }
}
