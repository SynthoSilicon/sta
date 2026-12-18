#include "model/command_names.hpp"

#include <algorithm>
#include <array>
#include <numeric>

namespace sta::model
{
    namespace
    {
        // The words of a command, without `sta`.
        std::vector<std::string_view> words(std::string_view name)
        {
            std::vector<std::string_view> result;
            std::size_t start = 0;
            while (start <= name.size())
            {
                std::size_t end = name.find('_', start);
                if (end == std::string_view::npos)
                    end = name.size();
                const std::string_view word = name.substr(start, end - start);
                if (!word.empty() && word != "sta")
                    result.push_back(word);
                start = end + 1;
            }
            return result;
        }

        // Whether some order of `b` matches `a` word for word. Commands have a
        // handful of words, so trying every order is cheap.
        bool same_words(const std::vector<std::string_view> &a, const std::vector<std::string_view> &b)
        {
            if (a.size() != b.size() || a.empty())
                return false;
            std::vector<std::size_t> order(b.size());
            std::iota(order.begin(), order.end(), 0);
            do
            {
                bool all = true;
                for (std::size_t i = 0; i < a.size() && all; ++i)
                    all = same_word(a[i], b[order[i]]);
                if (all)
                    return true;
            } while (std::next_permutation(order.begin(), order.end()));
            return false;
        }
    }

    bool same_word(std::string_view a, std::string_view b)
    {
        if (a == b)
            return true;
        std::size_t common = 0;
        while (common < a.size() && common < b.size() && a[common] == b[common])
            ++common;
        if (common < 3)
            return false;
        // English plurals of the nouns STA's classes use.
        static constexpr std::array<std::string_view, 6> endings{"", "s", "es", "is", "y", "ies"};
        const auto is_ending = [](std::string_view tail)
        { return std::ranges::find(endings, tail) != endings.end(); };
        return is_ending(a.substr(common)) && is_ending(b.substr(common));
    }

    std::optional<std::string> check_command_name(std::string_view command, std::span<const std::string> generated)
    {
        const std::string name(command);
        if (!command.starts_with("sta_"))
            return name + ": STA's commands start with sta_";
        if (command.starts_with("sta_get_"))
            return name + ": reading is LE's generated get_sta_<type>s and get_properties, never sta_get_";
        if (command.starts_with("sta_create_"))
            return name + ": simple inputs are made with LE's generated create_sta_<type>, never sta_create_";
        const auto mine = words(command);
        for (const std::string &other : generated)
            if (other != command && same_words(mine, words(other)))
                return name + ": has the same words as the generated command " + other;
        return std::nullopt;
    }

    std::vector<std::string> check_command_names(std::span<const std::string> commands,
                                                 std::span<const std::string> generated)
    {
        std::vector<std::string> problems;
        for (const std::string &command : commands)
            if (auto problem = check_command_name(command, generated))
                problems.push_back(std::move(*problem));
        return problems;
    }
}
