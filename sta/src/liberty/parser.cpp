#include "liberty/parser.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(STA_HAVE_ZLIB)
#include <zlib.h>
#endif

// Message ids (docs/MESSAGES.md):
//   STA-LIB-001 syntax error            STA-LIB-002 unterminated string or comment
//   STA-LIB-003 can't read a file       STA-LIB-004 too many errors
//   STA-LIB-005 include_file problem    STA-LIB-006 bad define/define_group

namespace sta::liberty
{
    namespace
    {
        // --- File contents ------------------------------------------------

        // A file's bytes: mapped, or held in a string (gzip, empty files).
        class Buffer
        {
        public:
            Buffer() = default;
            Buffer(const Buffer &) = delete;
            Buffer &operator=(const Buffer &) = delete;
            ~Buffer()
            {
                if (map_)
                    ::munmap(map_, size_);
            }

            static Result<std::unique_ptr<Buffer>> read(const std::string &path)
            {
                auto buffer = std::make_unique<Buffer>();
                if (path.ends_with(".gz"))
                {
#if defined(STA_HAVE_ZLIB)
                    gzFile file = ::gzopen(path.c_str(), "rb");
                    if (!file)
                        return fail("STA-LIB-003", std::format("can't open {}", path));
                    char chunk[1 << 16];
                    int n;
                    while ((n = ::gzread(file, chunk, sizeof chunk)) > 0)
                        buffer->owned_.append(chunk, static_cast<std::size_t>(n));
                    const bool failed = n < 0;
                    ::gzclose(file);
                    if (failed)
                        return fail("STA-LIB-003", std::format("can't decompress {}", path));
                    return buffer;
#else
                    return fail("STA-LIB-003", std::format("can't read {}: this build has no zlib", path));
#endif
                }
                const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
                if (fd < 0)
                    return fail("STA-LIB-003", std::format("can't open {}", path));
                struct stat st{};
                if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
                {
                    ::close(fd);
                    return fail("STA-LIB-003", std::format("can't read {}: not a regular file", path));
                }
                if (st.st_size > 0)
                {
                    void *map = ::mmap(nullptr, static_cast<std::size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
                    if (map == MAP_FAILED)
                    {
                        ::close(fd);
                        return fail("STA-LIB-003", std::format("can't map {}", path));
                    }
                    ::madvise(map, static_cast<std::size_t>(st.st_size), MADV_SEQUENTIAL);
                    buffer->map_ = map;
                    buffer->size_ = static_cast<std::size_t>(st.st_size);
                }
                ::close(fd);
                return buffer;
            }

            std::string_view text() const
            {
                return map_ ? std::string_view(static_cast<const char *>(map_), size_) : std::string_view(owned_);
            }

        private:
            void *map_ = nullptr;
            std::size_t size_ = 0;
            std::string owned_;
        };

        // --- Lexer --------------------------------------------------------

        enum class Tok
        {
            end,
            word,    // identifiers, numbers, unquoted values
            string,  // "..."
            lparen,
            rparen,
            lbrace,
            rbrace,
            comma,
            semicolon,
            colon,
        };

        struct Token
        {
            Tok kind = Tok::end;
            std::string_view text;
            int line = 0;
        };

        bool word_char(char c)
        {
            switch (c)
            {
            case ' ':
            case '\t':
            case '\r':
            case '\n':
            case '\f':
            case '\v':
            case '(':
            case ')':
            case '{':
            case '}':
            case ',':
            case ';':
            case ':':
            case '"':
                return false;
            default:
                return true;
            }
        }

        class Lexer
        {
        public:
            Lexer(std::string_view text, std::string_view file, std::deque<std::string> &arena, std::vector<Error> &errors)
                : text_(text), file_(file), arena_(arena), errors_(errors)
            {
            }

            const Token &peek()
            {
                if (!peeked_)
                {
                    next_ = scan();
                    peeked_ = true;
                }
                return next_;
            }

            Token take()
            {
                peek();
                peeked_ = false;
                return next_;
            }

            std::string_view file() const { return file_; }
            int line() const { return line_; }

        private:
            void error(int line, std::string id, std::string text)
            {
                errors_.push_back({std::move(id), std::format("{}:{}: {}", file_, line, text)});
            }

            // Skips whitespace, comments and backslash-newlines.
            void skip()
            {
                while (pos_ < text_.size())
                {
                    const char c = text_[pos_];
                    if (c == '\n')
                    {
                        ++line_;
                        ++pos_;
                    }
                    else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v')
                        ++pos_;
                    else if (c == '\\' && pos_ + 1 < text_.size() && (text_[pos_ + 1] == '\n' || text_[pos_ + 1] == '\r'))
                    {
                        // A continuation: the next line goes on this one.
                        pos_ += 1;
                        if (text_[pos_] == '\r')
                            ++pos_;
                        if (pos_ < text_.size() && text_[pos_] == '\n')
                        {
                            ++line_;
                            ++pos_;
                        }
                    }
                    else if (c == '/' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '*')
                    {
                        const int start = line_;
                        const std::size_t close = text_.find("*/", pos_ + 2);
                        const std::size_t stop = close == std::string_view::npos ? text_.size() : close + 2;
                        line_ += static_cast<int>(std::count(text_.begin() + static_cast<std::ptrdiff_t>(pos_),
                                                             text_.begin() + static_cast<std::ptrdiff_t>(stop), '\n'));
                        pos_ = stop;
                        if (close == std::string_view::npos)
                            error(start, "STA-LIB-002", "unterminated comment");
                    }
                    else if (c == '/' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '/')
                    {
                        const std::size_t eol = text_.find('\n', pos_);
                        pos_ = eol == std::string_view::npos ? text_.size() : eol;
                    }
                    else
                        break;
                }
            }

            Token scan()
            {
                skip();
                Token token;
                token.line = line_;
                if (pos_ >= text_.size())
                    return token;
                const char c = text_[pos_];
                const auto single = [&](Tok kind)
                {
                    token.kind = kind;
                    token.text = text_.substr(pos_, 1);
                    ++pos_;
                    return token;
                };
                switch (c)
                {
                case '(': return single(Tok::lparen);
                case ')': return single(Tok::rparen);
                case '{': return single(Tok::lbrace);
                case '}': return single(Tok::rbrace);
                case ',': return single(Tok::comma);
                case ';': return single(Tok::semicolon);
                case ':': return single(Tok::colon);
                case '"': return string(token);
                default: break;
                }
                // A word. Inside [...] a ':' belongs to the word (A[3:0]).
                const std::size_t start = pos_;
                int brackets = 0;
                while (pos_ < text_.size())
                {
                    const char d = text_[pos_];
                    if (d == '[')
                        ++brackets;
                    else if (d == ']' && brackets > 0)
                        --brackets;
                    else if (d == ':' && brackets > 0)
                    {
                        ++pos_;
                        continue;
                    }
                    if (!word_char(d))
                        break;
                    if (d == '/' && pos_ + 1 < text_.size() && (text_[pos_ + 1] == '*' || text_[pos_ + 1] == '/'))
                        break;
                    if (d == '\\' && pos_ + 1 < text_.size() && (text_[pos_ + 1] == '\n' || text_[pos_ + 1] == '\r'))
                        break;
                    ++pos_;
                }
                token.kind = Tok::word;
                token.text = text_.substr(start, pos_ - start);
                return token;
            }

            Token string(Token &token)
            {
                const std::size_t start = ++pos_;  // after the quote
                bool continued = false;
                while (pos_ < text_.size() && text_[pos_] != '"')
                {
                    if (text_[pos_] == '\\' && pos_ + 1 < text_.size())
                    {
                        if (text_[pos_ + 1] == '\n' || text_[pos_ + 1] == '\r')
                            continued = true;
                        ++pos_;  // an escaped character never ends the string
                    }
                    if (text_[pos_] == '\n')
                        ++line_;
                    ++pos_;
                }
                token.kind = Tok::string;
                if (pos_ >= text_.size())
                {
                    error(token.line, "STA-LIB-002", "unterminated string");
                    token.text = text_.substr(start);
                    return token;
                }
                token.text = text_.substr(start, pos_ - start);
                ++pos_;  // the closing quote
                if (continued)
                {
                    // Drop each backslash-newline (and a CR before the newline).
                    std::string &clean = arena_.emplace_back();
                    clean.reserve(token.text.size());
                    for (std::size_t i = 0; i < token.text.size(); ++i)
                    {
                        if (token.text[i] == '\\' && i + 1 < token.text.size() && (token.text[i + 1] == '\n' || token.text[i + 1] == '\r'))
                        {
                            ++i;
                            if (token.text[i] == '\r' && i + 1 < token.text.size() && token.text[i + 1] == '\n')
                                ++i;
                            continue;
                        }
                        clean += token.text[i];
                    }
                    token.text = clean;
                }
                return token;
            }

            std::string_view text_;
            std::string_view file_;
            std::deque<std::string> &arena_;
            std::vector<Error> &errors_;
            std::size_t pos_ = 0;
            int line_ = 1;
            Token next_;
            bool peeked_ = false;
        };

        // --- Parser -------------------------------------------------------

        struct Stop  // thrown inside the parser only, caught by parse()
        {
        };

        class Parser
        {
        public:
            Parser(Visitor &visitor, const ParseOptions &options) : visitor_(visitor), options_(options) {}

            ParseResult result;

            void parse(std::string_view text, std::string_view file)
            {
                try
                {
                    parse_buffer(text, file, 0);
                }
                catch (const Stop &)
                {
                }
            }

            // The top file's buffer, read by parse_file.
            std::vector<std::unique_ptr<Buffer>> buffers;
            std::deque<std::string> names;  // file names, for locations

        private:
            void error(std::string_view file, int line, std::string id, std::string text)
            {
                result.errors.push_back({std::move(id), std::format("{}:{}: {}", file, line, text)});
                check_limit();
            }

            void check_limit()
            {
                if (result.errors.size() >= options_.max_errors && !stopped_)
                {
                    stopped_ = true;
                    result.errors.push_back({"STA-LIB-004", std::format("too many errors ({}); parsing stopped", options_.max_errors)});
                    throw Stop{};
                }
            }

            void parse_buffer(std::string_view text, std::string_view file, int depth)
            {
                result.bytes += text.size();
                Lexer lexer(text, file, arena_, result.errors);
                // Statements until the end of the buffer; a stray '}' at top
                // level is an error, then skipped.
                int open = 0;
                while (true)
                {
                    const Token &token = lexer.peek();
                    if (token.kind == Tok::end)
                        break;
                    if (token.kind == Tok::rbrace)
                    {
                        const Token close = lexer.take();
                        if (open > 0)
                        {
                            --open;
                            visitor_.end_group({file, close.line});
                        }
                        else
                            error(file, close.line, "STA-LIB-001", "'}' with no open group");
                        continue;
                    }
                    open += statement(lexer, depth);
                    check_limit();
                }
                if (open > 0)
                {
                    error(file, lexer.line(), "STA-LIB-001", std::format("end of file with {} group(s) still open", open));
                    for (; open > 0; --open)
                        visitor_.end_group({file, lexer.line()});
                }
            }

            // Skips to the next ';' (taken) or '}' (left), or past a {...} block.
            void recover(Lexer &lexer)
            {
                int depth = 0;
                while (true)
                {
                    const Token &token = lexer.peek();
                    if (token.kind == Tok::end)
                        return;
                    if (token.kind == Tok::rbrace && depth == 0)
                        return;
                    const Token taken = lexer.take();
                    if (taken.kind == Tok::lbrace)
                        ++depth;
                    else if (taken.kind == Tok::rbrace && --depth == 0)
                        return;
                    else if (taken.kind == Tok::semicolon && depth == 0)
                        return;
                }
            }

            static bool is_value(Tok kind) { return kind == Tok::word || kind == Tok::string; }

            // One statement. Returns 1 if it opened a group, else 0.
            int statement(Lexer &lexer, int depth)
            {
                const Token name = lexer.take();
                const std::string_view file = lexer.file();
                if (name.kind != Tok::word)
                {
                    error(file, name.line, "STA-LIB-001", std::format("expected an attribute or group name, found '{}'", name.text));
                    if (name.kind != Tok::semicolon)
                        recover(lexer);
                    return 0;
                }
                const Location loc{file, name.line};
                const Token &after = lexer.peek();
                if (after.kind == Tok::colon)
                {
                    lexer.take();
                    return simple(lexer, name, loc);
                }
                if (after.kind != Tok::lparen)
                {
                    error(file, after.line, "STA-LIB-001", std::format("expected ':' or '(' after '{}'", name.text));
                    recover(lexer);
                    return 0;
                }
                lexer.take();
                args_.clear();
                // Arguments: values separated by commas (or spaces).
                while (true)
                {
                    const Token token = lexer.take();
                    if (token.kind == Tok::rparen)
                        break;
                    if (token.kind == Tok::comma)
                        continue;
                    if (is_value(token.kind))
                    {
                        args_.push_back({token.text, token.kind == Tok::string});
                        continue;
                    }
                    error(file, token.line, "STA-LIB-001",
                          token.kind == Tok::end ? std::format("end of file in the arguments of '{}'", name.text)
                                                 : std::format("unexpected '{}' in the arguments of '{}'", token.text, name.text));
                    if (token.kind != Tok::end && token.kind != Tok::semicolon)
                        recover(lexer);
                    return 0;
                }
                if (lexer.peek().kind == Tok::lbrace)
                {
                    lexer.take();
                    visitor_.begin_group(name.text, args_, loc);
                    return 1;
                }
                if (lexer.peek().kind == Tok::semicolon)
                    lexer.take();
                complex(name.text, loc, depth);
                return 0;
            }

            int simple(Lexer &lexer, const Token &name, const Location &loc)
            {
                if (!is_value(lexer.peek().kind))
                {
                    const Token missing = lexer.peek();
                    error(loc.file, missing.line, "STA-LIB-001", std::format("missing value for '{}'", name.text));
                    if (missing.kind == Tok::semicolon)
                        lexer.take();
                    else if (missing.kind != Tok::rbrace && missing.kind != Tok::end)
                        recover(lexer);
                    return 0;
                }
                const Token value = lexer.take();
                // Unquoted values may run over several words on the same line
                // (`function : A & B ;`): join them as written.
                std::string_view text = value.text;
                if (value.kind == Tok::word)
                {
                    while (lexer.peek().kind == Tok::word && lexer.peek().line == value.line)
                    {
                        const Token more = lexer.take();
                        text = std::string_view(text.data(), static_cast<std::size_t>(more.text.data() + more.text.size() - text.data()));
                    }
                }
                if (lexer.peek().kind == Tok::semicolon)
                    lexer.take();
                else if (lexer.peek().kind != Tok::rbrace && lexer.peek().line == value.line && lexer.peek().kind != Tok::end)
                {
                    const Token stray = lexer.peek();
                    error(loc.file, stray.line, "STA-LIB-001", std::format("unexpected '{}' after the value of '{}'", stray.text, name.text));
                    recover(lexer);
                }
                visitor_.simple(name.text, {text, value.kind == Tok::string}, loc);
                return 0;
            }

            void complex(std::string_view name, const Location &loc, int depth)
            {
                if (name == "include_file")
                {
                    include(loc, depth);
                    return;
                }
                if (name == "define")
                {
                    if (args_.size() != 3)
                    {
                        error(loc.file, loc.line, "STA-LIB-006", std::format("define takes 3 arguments (attribute, group, type), not {}", args_.size()));
                        return;
                    }
                    visitor_.define(args_[0].text, args_[1].text, args_[2].text, loc);
                }
                else if (name == "define_group")
                {
                    if (args_.size() != 2)
                    {
                        error(loc.file, loc.line, "STA-LIB-006", std::format("define_group takes 2 arguments (group, parent), not {}", args_.size()));
                        return;
                    }
                    visitor_.define_group(args_[0].text, args_[1].text, loc);
                }
                visitor_.complex(name, args_, loc);
            }

            void include(const Location &loc, int depth)
            {
                if (args_.size() != 1)
                {
                    error(loc.file, loc.line, "STA-LIB-005", "include_file takes one file name");
                    return;
                }
                if (depth + 1 > options_.max_include_depth)
                {
                    error(loc.file, loc.line, "STA-LIB-005", std::format("include_file nested more than {} deep", options_.max_include_depth));
                    return;
                }
                std::filesystem::path path(std::string(args_[0].text));
                if (path.is_relative())
                    path = std::filesystem::path(std::string(loc.file)).parent_path() / path;
                auto buffer = Buffer::read(path.string());
                if (!buffer)
                {
                    error(loc.file, loc.line, "STA-LIB-005", std::format("include_file: {}", buffer.error().text));
                    return;
                }
                const std::string_view name = names.emplace_back(path.string());
                result.files.emplace_back(name);
                const std::string_view text = (*buffer)->text();
                buffers.push_back(std::move(*buffer));
                parse_buffer(text, name, depth + 1);
            }

            Visitor &visitor_;
            const ParseOptions &options_;
            std::deque<std::string> arena_;
            std::vector<Value> args_;
            bool stopped_ = false;
        };

        template <class T>
        bool numbers(std::string_view text, std::vector<T> &out)
        {
            out.clear();
            const char *p = text.data();
            const char *end = text.data() + text.size();
            while (true)
            {
                while (p < end && (*p == ',' || *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\\'))
                    ++p;
                if (p == end)
                    return true;
                if (*p == '+')
                    ++p;
                T value{};
                const auto [next, ec] = std::from_chars(p, end, value);
                if (ec != std::errc() || (next < end && !(*next == ',' || *next == ' ' || *next == '\t' || *next == '\n' || *next == '\r')))
                    return false;
                out.push_back(value);
                p = next;
            }
        }
    }

    std::optional<double> Value::number() const
    {
        std::string_view t = text;
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.front())))
            t.remove_prefix(1);
        while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back())))
            t.remove_suffix(1);
        if (!t.empty() && t.front() == '+')
            t.remove_prefix(1);
        double value = 0;
        const auto [next, ec] = std::from_chars(t.data(), t.data() + t.size(), value);
        if (t.empty() || ec != std::errc() || next != t.data() + t.size())
            return std::nullopt;
        return value;
    }

    Result<ParseResult> parse_file(const std::string &path, Visitor &visitor, const ParseOptions &options)
    {
        auto buffer = Buffer::read(path);
        if (!buffer)
            return std::unexpected(buffer.error());
        Parser parser(visitor, options);
        const std::string_view name = parser.names.emplace_back(path);
        parser.result.files.emplace_back(name);
        const std::string_view text = (*buffer)->text();
        parser.buffers.push_back(std::move(*buffer));
        parser.parse(text, name);
        return std::move(parser.result);
    }

    ParseResult parse_text(std::string_view text, std::string_view file, Visitor &visitor, const ParseOptions &options)
    {
        Parser parser(visitor, options);
        const std::string_view name = parser.names.emplace_back(file);
        parser.result.files.emplace_back(name);
        parser.parse(text, name);
        return std::move(parser.result);
    }

    bool parse_numbers(std::string_view text, std::vector<float> &out) { return numbers(text, out); }
    bool parse_numbers(std::string_view text, std::vector<double> &out) { return numbers(text, out); }

    bool have_gzip()
    {
#if defined(STA_HAVE_ZLIB)
        return true;
#else
        return false;
#endif
    }
}
