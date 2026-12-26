#include "util/match.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <vector>

namespace sta::util
{
    namespace
    {
        char fold(char c, bool nocase) { return nocase ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : c; }

        bool iequal(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (std::size_t i = 0; i < a.size(); ++i)
                if (fold(a[i], true) != fold(b[i], true))
                    return false;
            return true;
        }

        // Matches pattern[p..] against text[t..], as Tcl_StringCaseMatch does:
        // iterative, backtracking only to the last `*`.
        bool glob(std::string_view pattern, std::string_view text, bool nocase)
        {
            std::size_t p = 0, t = 0;
            std::size_t star_p = std::string_view::npos, star_t = 0;
            while (t < text.size())
            {
                if (p < pattern.size())
                {
                    const char pc = pattern[p];
                    if (pc == '*')
                    {
                        while (p < pattern.size() && pattern[p] == '*')
                            ++p;
                        if (p == pattern.size())
                            return true;
                        star_p = p;
                        star_t = t;
                        continue;
                    }
                    if (pc == '?')
                    {
                        ++p;
                        ++t;
                        continue;
                    }
                    if (pc == '[')
                    {
                        const char tc = fold(text[t], nocase);
                        std::size_t q = p + 1;
                        bool found = false;
                        while (q < pattern.size() && pattern[q] != ']')
                        {
                            char lo = pattern[q];
                            if (lo == '\\' && q + 1 < pattern.size())
                                lo = pattern[++q];
                            char hi = lo;
                            if (q + 2 < pattern.size() && pattern[q + 1] == '-' && pattern[q + 2] != ']')
                            {
                                hi = pattern[q + 2];
                                if (hi == '\\' && q + 3 < pattern.size())
                                    hi = pattern[++q + 2];
                                q += 2;
                            }
                            lo = fold(lo, nocase);
                            hi = fold(hi, nocase);
                            if (lo > hi)
                                std::swap(lo, hi);
                            if (tc >= lo && tc <= hi)
                                found = true;
                            ++q;
                        }
                        if (found)
                        {
                            p = q < pattern.size() ? q + 1 : q;
                            ++t;
                            continue;
                        }
                    }
                    else
                    {
                        char want = pc;
                        std::size_t width = 1;
                        if (pc == '\\' && p + 1 < pattern.size())
                        {
                            want = pattern[p + 1];
                            width = 2;
                        }
                        if (fold(want, nocase) == fold(text[t], nocase))
                        {
                            p += width;
                            ++t;
                            continue;
                        }
                    }
                }
                if (star_p == std::string_view::npos)
                    return false;
                p = star_p;
                t = ++star_t;
            }
            while (p < pattern.size() && pattern[p] == '*')
                ++p;
            return p == pattern.size();
        }
    }

    namespace
    {
        // std::regex calls itself for each term after another and each parenthesis in another: how
        // deep that gets, about. It has no limit of its own, and the stack has.
        std::size_t regexp_depth(std::string_view text)
        {
            std::vector<std::size_t> groups{0}; // the depth where each open one starts
            std::size_t here = 0, most = 0;
            for (std::size_t i = 0; i < text.size(); ++i)
            {
                switch (text[i])
                {
                case '(':
                    groups.push_back(here += 3);
                    break;
                case ')':
                    if (groups.size() > 1)
                    {
                        here = groups.back() - 2;
                        groups.pop_back();
                    }
                    break;
                case '|':
                    here = groups.back();
                    break;
                case '\\':
                    ++i;
                    [[fallthrough]];
                default:
                    ++here;
                }
                most = std::max(most, here);
            }
            return most;
        }
        constexpr std::size_t max_regexp_depth = 5000;
    }

    bool glob_match(std::string_view pattern, std::string_view text, bool nocase) { return glob(pattern, text, nocase); }

    bool has_glob(std::string_view pattern) { return pattern.find_first_of("*?[\\") != std::string_view::npos; }

    Result<Pattern> Pattern::make(std::string_view text, bool regexp, bool nocase)
    {
        Pattern pattern;
        pattern.text_ = std::string(text);
        pattern.nocase_ = nocase;
        if (regexp)
        {
            if (regexp_depth(text) > max_regexp_depth)
                return fail("STA-API-002", std::format("bad regular expression '{}...': it is too long or nested too deep", text.substr(0, 200)));
            auto flags = std::regex::ECMAScript | std::regex::optimize;
            if (nocase)
                flags |= std::regex::icase;
            try
            {
                pattern.regex_ = std::make_shared<const std::regex>(pattern.text_, flags);
            }
            catch (const std::regex_error &e)
            {
                return fail("STA-API-002", std::format("bad regular expression '{}{}': {}", text.substr(0, 200), text.size() > 200 ? "..." : "", e.what()));
            }
            pattern.kind_ = Kind::regexp;
        }
        else
            pattern.kind_ = has_glob(text) ? Kind::glob : Kind::exact;
        return pattern;
    }

    bool Pattern::matches(std::string_view name) const
    {
        switch (kind_)
        {
        case Kind::exact: return nocase_ ? iequal(text_, name) : text_ == name;
        case Kind::glob: return glob(text_, name, nocase_);
        case Kind::regexp: return std::regex_match(name.begin(), name.end(), *regex_);
        }
        return false;
    }
}
