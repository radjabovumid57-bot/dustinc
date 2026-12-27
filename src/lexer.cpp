#include "lexer.hpp"

#include <array>
#include <string_view>

namespace dust {
namespace {

bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

int digit_value(char c) {
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 99;
}

// Longest first, so that "<<=" wins over "<<" and "<".
constexpr std::array<std::string_view, 39> kPuncts = {
    "<<=", ">>=", "->", "..", "==", "!=", "<=", ">=", "<<", ">>", "+=", "-=", "*=",
    "/=", "%=", "&=", "|=", "^=", "+", "-", "*", "/", "%", "&", "|", "^", "~",
    "<", ">", "=", "(", ")", "[", "]", ":", ",", ".", ";", "?"};

class Lexer {
public:
    Lexer(const std::string& source, int file) : src_(source), file_(file) {}

    std::vector<Token> run() {
        if (src_.compare(0, 3, "\xEF\xBB\xBF") == 0) pos_ = line_start_ = 3;
        bool at_line_start = true;
        while (pos_ < src_.size()) {
            if (at_line_start && depth_ == 0) {
                if (!indentation()) continue;  // blank or comment-only line
                at_line_start = false;
            }
            char c = src_[pos_];
            if (c == ' ' || c == '\r' || c == '\t') {
                ++pos_;
            } else if (c == '#') {
                while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
            } else if (c == '\n') {
                if (depth_ == 0) add(Tok::Newline, "");
                new_line();
                at_line_start = true;
            } else if (is_alpha(c)) {
                name();
            } else if (is_digit(c)) {
                number();
            } else if (c == '"') {
                string();
            } else {
                punct();
            }
        }
        if (depth_ != 0) fail(here(), "unclosed bracket at end of file");
        if (!out_.empty() && out_.back().kind != Tok::Newline) add(Tok::Newline, "");
        while (indents_.size() > 1) {
            indents_.pop_back();
            add(Tok::Dedent, "");
        }
        add(Tok::End, "");
        return std::move(out_);
    }

private:
    const std::string& src_;
    int file_;
    std::size_t pos_ = 0;
    std::size_t line_start_ = 0;
    int line_ = 1;
    int depth_ = 0;  // bracket nesting: newlines inside brackets are ignored
    std::vector<std::size_t> indents_{0};
    std::vector<Token> out_;

    Loc here() const { return {line_, static_cast<int>(pos_ - line_start_) + 1, file_}; }

    void add(Tok kind, std::string text) { out_.push_back({kind, std::move(text), 0, here()}); }

    void new_line() {
        ++pos_;
        ++line_;
        line_start_ = pos_;
    }

    bool indentation() {
        std::size_t p = pos_;
        while (p < src_.size() && src_[p] == ' ') ++p;
        if (p < src_.size() && (src_[p] == '\n' || src_[p] == '\r' || src_[p] == '#')) {
            while (p < src_.size() && src_[p] != '\n') ++p;
            pos_ = p;
            if (pos_ < src_.size()) new_line();
            return false;
        }
        if (p >= src_.size()) {
            pos_ = p;
            return false;
        }
        std::size_t width = p - pos_;
        pos_ = p;
        if (src_[p] == '\t') fail(here(), "tabs are not allowed in indentation, use spaces");
        if (width > indents_.back()) {
            indents_.push_back(width);
            add(Tok::Indent, "");
        } else {
            while (width < indents_.back()) {
                indents_.pop_back();
                add(Tok::Dedent, "");
            }
            if (width != indents_.back()) fail(here(), "indentation does not match any outer block");
        }
        return true;
    }

    void name() {
        Loc start = here();
        std::size_t begin = pos_;
        while (pos_ < src_.size() && (is_alpha(src_[pos_]) || is_digit(src_[pos_]))) ++pos_;
        out_.push_back({Tok::Name, src_.substr(begin, pos_ - begin), 0, start});
    }

    char peek(std::size_t ahead = 0) const {
        return pos_ + ahead < src_.size() ? src_[pos_ + ahead] : '\0';
    }

    void digits(std::string& into, int base) {
        while (digit_value(peek()) < base || peek() == '_') {
            if (peek() != '_') into += peek();
            ++pos_;
        }
    }

    void number() {
        Loc start = here();
        int base = 10;
        if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) base = 16;
        if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) base = 2;
        if (base != 10) pos_ += 2;
        std::string text;
        digits(text, base);
        bool is_float = false;
        if (base == 10) {
            // "0..10" is a range, so a dot needs a digit after it to start a fraction.
            if (peek() == '.' && is_digit(peek(1))) {
                is_float = true;
                text += '.';
                ++pos_;
                digits(text, 10);
            }
            if ((peek() == 'e' || peek() == 'E') &&
                (is_digit(peek(1)) || ((peek(1) == '+' || peek(1) == '-') && is_digit(peek(2))))) {
                is_float = true;
                text += 'e';
                ++pos_;
                if (peek() == '+' || peek() == '-') text += src_[pos_++];
                digits(text, 10);
            }
        }
        if (text.empty() || is_alpha(peek()) || is_digit(peek())) fail(start, "malformed number");
        Token t{is_float ? Tok::Float : Tok::Int, text, 0, start};
        if (!is_float) {
            for (char c : text) {
                auto d = static_cast<std::uint64_t>(digit_value(c));
                if (t.value > (UINT64_MAX - d) / static_cast<std::uint64_t>(base))
                    fail(start, "integer literal is too large");
                t.value = t.value * static_cast<std::uint64_t>(base) + d;
            }
        }
        out_.push_back(std::move(t));
    }

    void string() {
        Loc start = here();
        ++pos_;
        std::string value;
        for (;;) {
            if (pos_ >= src_.size() || peek() == '\n') fail(start, "unterminated string");
            char c = src_[pos_++];
            if (c == '"') break;
            if (c == '\\') {
                char e = pos_ < src_.size() ? src_[pos_++] : '\0';
                if (e == 'n') value += '\n';
                else if (e == 't') value += '\t';
                else if (e == 'r') value += '\r';
                else if (e == '"' || e == '\\') value += e;
                else fail(start, "unknown escape sequence in string");
            } else if (c == '\0') {
                fail(start, "zero byte in string");
            } else {
                value += c;
            }
        }
        out_.push_back({Tok::String, value, 0, start});
    }

    void punct() {
        for (std::string_view p : kPuncts) {
            if (src_.compare(pos_, p.size(), p) == 0) {
                add(Tok::Punct, std::string(p));
                if (p == "(" || p == "[") ++depth_;
                if (p == ")" || p == "]") {
                    if (depth_ == 0) fail(here(), "unmatched closing bracket");
                    --depth_;
                }
                pos_ += p.size();
                return;
            }
        }
        fail(here(), "unexpected character");
    }
};

}  // namespace

std::vector<Token> lex(const std::string& source, int file) {
    return Lexer(source, file).run();
}

}  // namespace dust
