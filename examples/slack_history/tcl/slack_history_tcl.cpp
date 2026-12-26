#include "slack_history/slack_history.hpp"

#include <le/extension_tcl.hpp>

#include <algorithm>
#include <format>
#include <string>

namespace
{
    struct Text
    {
        std::string text;
    };
    le::ext::ExtensionContext context() { return le::ext::ExtensionContext(le::ext::tcl_session(), "slack_history"); }
}

int slack_history_start_cmd()
{
    le::ext::ExtensionContext ctx = context();
    const auto started = slack_history::start(ctx);
    ctx.data<Text>().text = started ? "" : started.error().text;
    return started ? 0 : 1;
}

const char *slack_history_get_cmd()
{
    le::ext::ExtensionContext ctx = context();
    std::string &text = ctx.data<Text>().text;
    text.clear();
    for (const double slack : slack_history::history(ctx))
        text += std::format("{}{:.4f}", text.empty() ? "" : " ", slack * 1e9);
    return text.c_str();
}

int slack_history_worst_cmd(int count)
{
    le::ext::ExtensionContext ctx = context();
    const auto worst = slack_history::worst(ctx, static_cast<std::size_t>(std::max(count, 0)));
    std::string &text = ctx.data<Text>().text;
    text = worst ? "" : worst.error().text;
    if (worst)
        for (const slack_history::Endpoint &e : *worst)
            text += std::format("{}{{{}}} {:.4f}", text.empty() ? "" : " ", e.pin, e.slack * 1e9);
    return worst ? 0 : 1;
}

const char *slack_history_text_cmd() { return context().data<Text>().text.c_str(); }
