#include "app.hpp"
#include "lisp-samples.hpp"
#include "lisp/types.hpp"
#include "lisp/heap-tree.hpp"
#include "compat/any-of.hpp"
#include "compat/array-size.hpp"
#include "compat/contains.hpp"
#include "compat/heap-array.inl"
#include "compat/valgrind.hpp"
#include <cr/Algorithms.h>

namespace floormat::Test {

namespace {

using namespace floormat::lisp;

constexpr bool starts_with(StringView s, StringView prefix)
{
    return s.size() >= prefix.size() && s.prefix(prefix.size()) == prefix;
}

struct written_text
{
    std::array<char, 600> chars{};
    usize length = 0;
    constexpr void add(StringView s)
    {
        for (char ch : s)
            chars[length++] = ch;
    }
    constexpr void add(char ch) { chars[length++] = ch; }
    constexpr StringView view() const { return {chars.data(), length}; }
};
constexpr void write_quoted(written_text& out, char quote, StringView s)
{
    out.add(quote);
    for (char ch : s)
    {
        if (ch == quote || ch == '\\')
            out.add('\\');
        out.add(ch);
    }
    out.add(quote);
}
constexpr void write_character(written_text& out, char32_t character)
{
    out.add("#\\"_s);
    for (auto& named : named_characters)
        if (named.character == character)
            return out.add(named.name);
    if (character < 0x20)
    {
        out.add('x');
        if (character > 15)
            out.add('1');
        out.add("0123456789abcdef"[character % 16]);
    }
    else
        out.add(encode_utf8_character(character).view());
}
constexpr void write_number(written_text& out, fixed_point x)
{
    u64 magnitude = x.magnitude(), whole = magnitude >> 32;
    if (x.is_negative())
        out.add('-');
    for (u64 power = 1'000'000'000; power; power /= 10)
        if (whole >= power || power == 1)
            out.add(char('0' + whole / power % 10));
    // Ten digits are enough to tell any two fractions apart.
    u64 first_five = u64{u32(magnitude)} * 100'000, last_five = u64{u32(first_five)} * 100'000 + (u64{1} << 31);
    u64 digits = (first_five >> 32) * 100'000 + (last_five >> 32);
    if (digits)
        out.add('.');
    for (u64 power = 1'000'000'000; digits; digits %= power, power /= 10)
        out.add(char('0' + digits / power));
}
constexpr void write_items(written_text& out, const auto& tree, const item& list)
{
    auto items = tree.items_of(list);
    for (usize i = 0; i < items.size(); i++)
    {
        if (i)
            out.add(' ');
        if (list.is_dotted_list() && i + 1 == items.size())
            out.add(". "_s);
        auto& x = items[i];
        if (x.kind == item_kind::list)
        {
            out.add(x.list.opener);
            write_items(out, tree, x);
            out.add(closer_of(x.list.opener));
        }
        else if (x.kind == item_kind::string)
            write_quoted(out, '"', tree.text_of(x));
        else if (x.kind == item_kind::number)
            write_number(out, x.number);
        else if (x.kind == item_kind::boolean)
            out.add(x.is_true ? "#t"_s : "#f"_s);
        else if (x.kind == item_kind::character)
            write_character(out, x.character);
        else
        {
            auto name = tree.text_of(x);
            if (x.kind == item_kind::variable)
                out.add('$');
            if (name.isEmpty() || contains("$#'."_s, name.front()) || name.back() == '.' || has_number_prefix(name.data(), u32(name.size()))
                || any_of(name, [](char ch) { return is_delimiter(ch) || ch == '|' || ch == '\\'; }))
                write_quoted(out, '|', name);
            else
                out.add(name);
        }
    }
}
constexpr written_text write_tree(const auto& tree)
{
    written_text out;
    if (tree.has_error())
        out.add(message_of(tree));
    else
        write_items(out, tree, tree.top);
    return out;
}
constexpr written_text write_again(StringView text) { return write_tree(read_text<200>(text)); }
constexpr bool is_read_as(StringView text, StringView expected) { return write_again(text).view() == expected; }
constexpr bool has_message(const auto& tree, StringView expected) { return StringView{message_of(tree)} == expected; }
// Returns true when text has an error at that position because of what follows a #.
constexpr bool is_hash_wrong(StringView text, StringView position)
{
    written_text expected;
    expected.add(position);
    expected.add(": only #t, #f, a character like #\\a, #; and a comment in #| |# can start with '#'"_s);
    return is_read_as(text, expected.view());
}
// Returns true when the error for text is at that position and names the character as an invalid dispatch character.
constexpr bool is_dispatch_character_invalid(StringView text, StringView position, StringView character)
{
    written_text expected;
    expected.add(position);
    expected.add(": only t, f, \\, ; and | can follow this '#'; invalid dispatch character: "_s);
    expected.add(character);
    return is_read_as(text, expected.view());
}

static_assert(is_read_as(""_s, ""_s));
static_assert(is_read_as(";"_s, ""_s));
static_assert(is_read_as("  ; only a comment"_s, ""_s));
static_assert(is_read_as("a"_s, "a"_s));
static_assert(is_read_as("()"_s, "()"_s));
static_assert(is_read_as("( [ ]{ } )"_s, "([] {})"_s));
static_assert(is_read_as("(a(b)c)d"_s, "(a (b) c) d"_s));
static_assert(is_read_as("(a ; not (this\n\tb)"_s, "(a b)"_s));
static_assert(is_read_as("(a;b)\n)"_s, "(a)"_s));
static_assert(is_read_as("([$t . $up] {who $l} (!= $l -12))"_s, "([$t . $up] {who $l} (!= $l -12))"_s));
static_assert(is_read_as("(- + -a c.d |.b| e\\.)"_s, "(- + -a c.d |.b| |e.|)"_s));
static_assert(is_read_as(R"(a.|b| a.\b)"_s, "a.b a.b"_s));
static_assert(is_read_as("(a\r\n b\r)"_s, "(a b)"_s));

static_assert(is_read_as("|sym|"_s, "sym"_s));
static_assert(is_read_as("($xʹ $x |xʹ| object_gridʹ zażółć)"_s, "($xʹ $x xʹ object_gridʹ zażółć)"_s));
static_assert(read_literal("($xʹ $x |xʹ| object_gridʹ zażółć)").num_symbols == 4);
static_assert(is_read_as(R"((?x X $X $x a$b |$x| \$x $|a b| $12 $a\.))"_s, "(?x X $X $x a$b |$x| |$x| $|a b| $|12| $|a.|)"_s));
static_assert(is_read_as("$x$y $$ $#t $- $a'$b"_s, "$x$y $|$| $|#t| $- $a'$b"_s));
static_assert(is_read_as("(a\n $)"_s, "2:2: a variable's name has to follow the '$'"_s));
static_assert(is_read_as("$ x"_s, "1:1: a variable's name has to follow the '$'"_s));
static_assert(is_read_as("$'x"_s, "1:1: a variable's name has to follow the '$'"_s));
static_assert(is_read_as("(a $. b)"_s, "1:4: a name can't start or end with '.': ."_s));
static_assert(is_read_as("[$t. $up]"_s, "1:2: a name can't start or end with '.': t."_s));

static_assert(is_read_as("(a 'b `(c ,d ,@e) ''f)"_s,
                         "(a (quote b) (quasiquote (c (unquote d) (unquote-splicing e))) (quote (quote f)))"_s));
static_assert(is_read_as("' ; c\n [a . 'b] ,#t`\"s\"'7 '$x"_s,
                         "(quote [a . (quote b)]) (unquote #t) (quasiquote \"s\") (quote 7) (quote $x)"_s));
static_assert(is_read_as(", @a ,|@a| @ a@b"_s, "(unquote @a) (unquote @a) @ a@b"_s));
static_assert(is_read_as("'(a)b"_s, "(quote (a)) b"_s) && is_read_as("(a,b)"_s, "(a (unquote b))"_s));
static_assert(is_read_as("(x' don't a'b' 'x' |'x| \\'x $x' $a'b -' b''c)"_s, "(x' don't a'b' (quote x') |'x| |'x| $x' $a'b -' b''c)"_s));
static_assert(is_read_as("(a)'b' \"c\"'d"_s, "(a) (quote b') \"c\" (quote d)"_s));
static_assert(is_read_as("12'"_s, "|12'|"_s));
static_assert(is_hash_wrong("#t'"_s, "1:1"_s));
static_assert(is_read_as("(a ')"_s, "1:4: nothing follows the character '"_s));
static_assert(is_read_as("(a (b) ,@"_s, "1:8: nothing follows the characters ,@"_s));
static_assert(is_read_as("`',"_s, "1:3: nothing follows the character ,"_s));
static_assert(is_read_as("(a . 'b c)"_s, "1:9: only one item may follow the '.'"_s));
static_assert(is_read_as("(a ' . b)"_s, "1:6: a '.' goes before the last item of a list of two or more"_s));

static_assert(is_read_as("(a #| b\n (] \" |# c)#||#|d|"_s, "(a c) d"_s) && is_read_as("#|#|a|#b|#c '#|d|#e"_s, "c (quote e)"_s));
static_assert(is_read_as("#|\n|# )"_s, "2:4: this ')' closes nothing"_s));
static_assert(is_read_as("(#|#|a|#"_s, "1:2: this '#|' is never closed"_s));

static_assert(is_read_as("(a #;b c) #;(d [e \"f\"] . 'g) h#t #;i"_s, "(a c) h#t"_s) && is_read_as("#;a"_s, ""_s));
static_assert(is_read_as("#;\"s\"#;1 #;#t #;#\\a #;$x #;() (#;a)#;a"_s, "()"_s) && is_read_as("#; ; a\n #|b|# c d"_s, "d"_s));
static_assert(is_read_as("#;#;a b c #;#;#;a b c d"_s, "c d"_s) && is_read_as("#;(a #;(b) #;c d) e"_s, "e"_s));
static_assert(is_read_as("'#;a b #;'a `#;'a #;,@(b) c #;''a"_s, "(quote b) (quasiquote c)"_s));
static_assert(is_read_as("(a . #;b c) (a #;b . c) (a . b #;c #;(d)) (a . (b) #;(c))"_s, "(a . c) (a . c) (a . b) (a b)"_s));
static_assert(is_read_as("(a #;|x| b . #;(y . z) (c #;[d] . #;e f)) #;(a . (b) #;(c . (d)))"_s, "(a b c . f)"_s));
static_assert(is_read_as("(a\n #;)"_s, "2:2: nothing follows the characters #;"_s) && is_read_as("(a)#; ; b"_s, "1:4: nothing follows the characters #;"_s));
static_assert(is_read_as("#;#;a"_s, "1:1: nothing follows the characters #;"_s) && is_read_as("'#;a"_s, "1:1: nothing follows the character '"_s));
static_assert(is_read_as("(#;')"_s, "1:4: nothing follows the character '"_s) && is_read_as("(a . #;b)"_s, "1:9: nothing follows the '.'"_s));
static_assert(is_read_as("(a . #;b c d)"_s, "1:12: only one item may follow the '.'"_s));
static_assert(is_read_as("(a #;. b)"_s, "1:6: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("(#;a . b)"_s, "1:6: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("#;(a]"_s, "1:5: expected ')' but found ']'; the '(' is at 1:3"_s) && is_read_as("#;1."_s, "1:3: this is no number: 1."_s));
// Inside a name, the # belongs to the name.
static_assert(is_read_as("(a#;b)\n c)"_s, "(a# c)"_s));

constexpr auto with_skipped_items = read_literal("c #;(a c \"s\" 'b (d . (e))) b #;b (a) #;'(\"t\" f)");
static_assert(with_skipped_items.num_symbols == 3 && with_skipped_items.num_chars == 3 && with_skipped_items.num_items == 4);
static_assert(with_skipped_items.symbols().find("c"_s) == 0 && with_skipped_items.symbols().find("b"_s) == 1);
static_assert(with_skipped_items.symbols().find("a"_s) == 2 && with_skipped_items.symbols().find("quote"_s) == no_symbol);
static_assert(is_read_as("(1+ 1- 12b+ - +)"_s, "(|1+| |1-| |12b+| - +)"_s));
static_assert(is_read_as("2k+1 12b 1-2 1.2.3 1.2b 1e 1e+ 1/ 1/2/3 1e5.5 1é"_s,
                         "|2k+1| |12b| |1-2| |1.2.3| |1.2b| |1e| |1e+| |1/| |1/2/3| |1e5.5| |1é|"_s));
static_assert(is_read_as("1/2"_s, "1:1: this is no number: 1/2"_s) && is_read_as("-1e5"_s, "1:1: this is no number: -1e5"_s));
static_assert(is_read_as("1.5E-3"_s, "1:1: this is no number: 1.5E-3"_s) && is_read_as(".5e+3"_s, "1:1: this is no number: .5e+3"_s));
static_assert(is_read_as("(X x Alice alice X)"_s, "(X x Alice alice X)"_s) && read_literal("(X x Alice alice X)").num_symbols == 4);
static_assert(is_read_as(R"(\|sym\'\|)"_s, R"(|\|sym'\||)"_s));
static_assert(is_read_as("|two words| a|b c|d"_s, "|two words| |ab cd|"_s));
static_assert(is_read_as(R"(|a\|b\\c| \(\) \.)"_s, R"(|a\|b\\c| |()| |.|)"_s));
static_assert(is_read_as(R"(|| |12| \-3 1\2 |.5| -5)"_s, "|| |12| |-3| |12| |.5| -5"_s));
static_assert(is_read_as("(|a\nb|)c"_s, "(|a\nb|) c"_s));
static_assert(is_read_as("(|;|;|\n)"_s, "(|;|)"_s));

static_assert(is_read_as(R"x((say "hi (Bob)" "" "\"\\"))x"_s, R"x((say "hi (Bob)" "" "\"\\"))x"_s));
static_assert(is_read_as(R"(a"b"c"|;'")"_s, R"(a "b" c "|;'")"_s));
static_assert(is_read_as(R"("1\n2\t3")"_s, "\"1\n2\t3\""_s));

static_assert(is_read_as("0.5 .5 -.5 +2.50 -0 007 1."_s, "1:25: this is no number: 1."_s));
static_assert(is_read_as("0.5 .5 -.5 +2.50 -0 007"_s, "0.5 0.5 -0.5 2.5 0 7"_s));

static_assert(is_read_as("(#t #f . #t)#f"_s, "(#t #f . #t) #f"_s) && is_read_as("#t(#f)#t\"\"#f;#x"_s, "#t (#f) #t \"\" #f"_s));
static_assert(is_read_as(R"(\#t |#f| |#|t a#t a# a|#|)"_s, "|#t| |#f| |#t| a#t a# a#"_s));
static_assert(is_hash_wrong("(a\n #true)"_s, "2:2"_s) && is_hash_wrong("#ft"_s, "1:1"_s));
static_assert(is_hash_wrong("#"_s, "1:1"_s) && is_hash_wrong("# t"_s, "1:1"_s) && is_hash_wrong("#\n"_s, "1:1"_s));
static_assert(is_hash_wrong("#\x01"_s, "1:1"_s));
static_assert(is_dispatch_character_invalid("#T"_s, "1:1"_s, "T"_s) && is_dispatch_character_invalid("(a\n #x41)"_s, "2:2"_s, "x"_s));
static_assert(is_dispatch_character_invalid("(#(a))"_s, "1:2"_s, "("_s) && is_dispatch_character_invalid("#[a]"_s, "1:1"_s, "["_s));
static_assert(is_dispatch_character_invalid("#'a"_s, "1:1"_s, "'"_s) && is_dispatch_character_invalid("##t"_s, "1:1"_s, "#"_s));
static_assert(is_dispatch_character_invalid("#żab"_s, "1:1"_s, "ż"_s) && is_dispatch_character_invalid("#😀"_s, "1:1"_s, "😀"_s));
static_assert(is_hash_wrong("#t|"_s, "1:1"_s) && is_hash_wrong("#t#f"_s, "1:1"_s) && is_read_as("#|t|"_s, "1:1: this '#|' is never closed"_s));

constexpr bool is_read_unchanged(StringView text) { return is_read_as(text, text); }
static_assert(is_read_unchanged(R"(#\a #\A (#\() [#\)] #\; #\" #\' #\# #\\ #\$ #\. #\1 #\- #\| #\, #\` #\x #\~)"_s));
static_assert(is_read_unchanged(R"(#\alarm #\backspace #\delete #\escape #\newline #\null #\return #\space #\tab)"_s));
static_assert(is_read_unchanged("#\\é #\\ż #\\ʹ #\\😀 #\\\xf4\x8f\xbf\xbf"_s));
static_assert(is_read_as(R"('#\a(#\t . #\f)#\x"s"#\b;c)"_s, R"((quote #\a) (#\t . #\f) #\x "s" #\b)"_s));
static_assert(is_read_as(R"(a#\b |#\c| \#\d)"_s, "a#b |#c| |#d|"_s));
static_assert(is_read_as(R"(#\Space #\NEWLINE #\Rubout #\Page #\Linefeed #\nul #\Esc #\vtab #\Alarm)"_s,
                         R"(#\space #\newline #\delete #\page #\newline #\null #\escape #\vtab #\alarm)"_s));
static_assert(is_read_as(R"(#\x41 #\x17C #\x17c #\x000061 #\x0 #\xa #\x1 #\x1F #\x20 #\x7f #\x1F600)"_s,
                         R"(#\A #\ż #\ż #\a #\null #\newline #\x1 #\x1f #\space #\delete #\😀)"_s));
static_assert(is_read_as("(#\\ ) #\\\t #\\ "_s, "(#\\space) #\\tab #\\space"_s) && is_read_as("(#\\\n b)"_s, "(#\\newline b)"_s));
static_assert(is_read_as("(#\\\n\n ]"_s, "3:2: expected ')' but found ']'; the '(' is at 1:1"_s));
static_assert(is_read_as("(#\\ a)"_s, "1:2: the white space after this '#\\' is the character, so a name can't follow it"_s));
static_assert(is_read_as("(a\n #\\spcae)"_s, "2:2: this is no character: #\\spcae"_s) && is_read_as("#\\spac"_s, "1:1: this is no character: #\\spac"_s));
static_assert(is_read_as("#\\xD800"_s, "1:1: this is no character: #\\xD800"_s) && is_read_as("#\\x110000"_s, "1:1: this is no character: #\\x110000"_s));
static_assert(is_read_as("#\\x100000041"_s, "1:1: this is no character: #\\x100000041"_s) && is_read_as("#\\x4g"_s, "1:1: this is no character: #\\x4g"_s));
static_assert(is_read_as("#\\X41"_s, "1:1: this is no character: #\\X41"_s) && is_read_as("#\\x4G"_s, "1:1: this is no character: #\\x4G"_s));
static_assert(is_read_as("#\\ab"_s, "1:1: this is no character: #\\ab"_s) && is_read_as("#\\a'b"_s, "1:1: this is no character: #\\a'b"_s));
static_assert(is_read_as("#\\(a"_s, "1:1: this is no character: #\\(a"_s) && is_read_as("#\\|a|"_s, "1:1: this is no character: #\\|a|"_s));
static_assert(is_read_as("#\\\xff"_s, "1:1: this is no character: #\\\xff"_s));
static_assert(is_read_as("(#\\)"_s, "1:1: this '(' is never closed"_s) && is_read_as("(a . b #\\c)"_s, "1:8: only one item may follow the '.'"_s));
static_assert(is_read_as("a #\\"_s, "1:3: a character has to follow this '#\\'"_s));
static_assert(is_read_as("#\\\x01"_s, "1:3: the control character 1 has no meaning here"_s));
static_assert(is_read_as("#\\a\x7f"_s, "1:4: the control character 127 has no meaning here"_s));

constexpr bool is_encoded_as(char32_t character, StringView expected) { return encode_utf8_character(character).view() == expected; }
static_assert(is_encoded_as(U'\0', "\0"_s) && is_encoded_as(U'a', "a"_s) && is_encoded_as(U'\x7f', "\x7f"_s) && is_encoded_as(0x80, "\xc2\x80"_s));
static_assert(is_encoded_as(0x17c, "ż"_s) && is_encoded_as(0x7ff, "\xdf\xbf"_s) && is_encoded_as(0x800, "\xe0\xa0\x80"_s) && is_encoded_as(0x20ac, "€"_s));
static_assert(is_encoded_as(0xffff, "\xef\xbf\xbf"_s) && is_encoded_as(0x10000, "\xf0\x90\x80\x80"_s) && is_encoded_as(0x1f600, "😀"_s));
static_assert(is_encoded_as(0x10ffff, "\xf4\x8f\xbf\xbf"_s) && is_encoded_as(0xd7ff, "\xed\x9f\xbf"_s) && is_encoded_as(0xe000, "\xee\x80\x80"_s));
template<char32_t C> concept can_be_encoded = requires { typename std::integral_constant<u32, encode_utf8_character(C).size>; };
static_assert(can_be_encoded<U'a'> && !can_be_encoded<0xd800> && !can_be_encoded<0xdfff> && !can_be_encoded<0x110000> && !can_be_encoded<no_character>);

constexpr auto strings_and_character = read_literal(R"("by " #\ż "aneta")");
constexpr bool is_joined_as(const auto& tree, StringView expected)
{
    written_text joined;
    for (auto& x : tree.items_of(tree.top))
        if (x.kind == item_kind::character)
            joined.add(encode_utf8_character(x.character).view());
        else
            joined.add(tree.text_of(x));
    return joined.view() == expected;
}
static_assert(is_joined_as(strings_and_character, "by żaneta"_s));

static_assert(decode_utf8_character("\0"_s) == U'\0' && decode_utf8_character("\x7f"_s) == U'\x7f' && decode_utf8_character(""_s) == no_character);
static_assert(decode_utf8_character("\xc2\x80"_s) == 0x80 && decode_utf8_character("\xdf\xbf"_s) == 0x7ff && decode_utf8_character("\xc1\xbf"_s) == no_character);
static_assert(decode_utf8_character("\xe0\xa0\x80"_s) == 0x800 && decode_utf8_character("\xef\xbf\xbf"_s) == 0xffff && decode_utf8_character("\xe0\x9f\xbf"_s) == no_character);
static_assert(decode_utf8_character("\xf0\x90\x80\x80"_s) == 0x10000 && decode_utf8_character("\xf4\x8f\xbf\xbf"_s) == 0x10ffff);
static_assert(decode_utf8_character("\xf0\x8f\xbf\xbf"_s) == no_character && decode_utf8_character("\xf4\x90\x80\x80"_s) == no_character);
static_assert(decode_utf8_character("\xed\x9f\xbf"_s) == 0xd7ff && decode_utf8_character("\xee\x80\x80"_s) == 0xe000);
static_assert(decode_utf8_character("\xed\xa0\x80"_s) == no_character && decode_utf8_character("\xed\xbf\xbf"_s) == no_character);
static_assert(decode_utf8_character("\x80"_s) == no_character && decode_utf8_character("\xc3"_s) == no_character && decode_utf8_character("\xc3\xa9\xa9"_s) == no_character);
static_assert(decode_utf8_character("\xf8\x88\x80\x80\x80"_s) == no_character && decode_utf8_character("\xff\x80\x80\x80\x80\x80\x80\x80"_s) == no_character);
static_assert(decode_utf8_character("\xc3\x29"_s) == no_character && decode_utf8_character("\xc3\xe9"_s) == no_character && decode_utf8_character("\xf8\x90\x80\x80"_s) == no_character);

static_assert(is_read_as("1#t"_s, "|1#t|"_s) && is_read_as("(a . b #t)"_s, "1:8: only one item may follow the '.'"_s));
constexpr char two_chars[]{'#', 't'}; // Has no terminating zero, so reading past it doesn't compile.
static_assert(write_tree(read_text<2>({two_chars, 2})).view() == "#t"_s && read_text<1>({two_chars + 1, 1}).num_symbols == 1);
template<char... Text> constexpr bool is_error_at_end()
{
    constexpr char chars[]{Text...};
    return read_text<sizeof...(Text)>({chars, sizeof...(Text)}).has_error();
}
static_assert(is_error_at_end<'#'>() && is_error_at_end<'$'>() && is_error_at_end<','>() && is_error_at_end<'\''>());
static_assert(is_error_at_end<'#', ';'>() && is_error_at_end<'#', ';', '#'>() && !is_error_at_end<'#', ';', 'a'>());
static_assert(is_error_at_end<'#', '|'>() && is_error_at_end<'#', '|', '#'>() && is_error_at_end<'#', '|', '|'>());
static_assert(is_error_at_end<'#', '\\'>() && !is_error_at_end<'#', '\\', 'a'>() && !is_error_at_end<'#', '\\', '\\'>());

static_assert(is_read_as("([foo)]"_s, "1:6: expected ']' but found ')'; the '[' is at 1:2"_s));
static_assert(is_read_as("(a\n  {b)"_s, "2:5: expected '}' but found ')'; the '{' is at 2:3"_s));
static_assert(is_read_as("(a))"_s, "1:4: this ')' closes nothing"_s));
static_assert(is_read_as("(a\n [b"_s, "2:2: this '[' is never closed"_s));
static_assert(is_read_as("(a ; b)"_s, "1:1: this '(' is never closed"_s));
static_assert(is_read_as("(a . )"_s, "1:6: nothing follows the '.'"_s));
static_assert(is_read_as("(a . b c)"_s, "1:8: only one item may follow the '.'"_s));
static_assert(is_read_as("(a . b . c)"_s, "1:8: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("(. a)"_s, "1:2: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("a . b"_s, "1:3: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("(a . b (c))"_s, "1:8: only one item may follow the '.'"_s));
static_assert(is_read_as("(a . () ())"_s, "1:9: only one item may follow the '.'"_s));
static_assert(is_read_as("(a . (b) . c)"_s, "1:10: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("(a . (. b))"_s, "1:7: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("(a . (b . ))"_s, "1:11: nothing follows the '.'"_s) && is_read_as("(a . #|b|#)"_s, "1:11: nothing follows the '.'"_s));
static_assert(is_read_as("'a . b"_s, "1:4: a '.' goes before the last item of a list of two or more"_s));
static_assert(is_read_as("(a . (b]"_s, "1:8: expected ')' but found ']'; the '(' is at 1:6"_s));
static_assert(is_read_as("(a . (b)"_s, "1:1: this '(' is never closed"_s));
static_assert(is_read_as("(a .'b)"_s, "1:4: a name can't start or end with '.': .'b"_s) && is_read_as("(a .#|b|# c)"_s, "1:4: a name can't start or end with '.': .#b#"_s));
static_assert(is_read_as("[$t .$up]"_s, "1:5: a name can't start or end with '.': .$up"_s));
static_assert(is_read_as("(a\0b)"_s, "1:3: the control character 0 has no meaning here"_s));
static_assert(is_read_as("\"\f\""_s, "1:2: the control character 12 has no meaning here"_s));
static_assert(is_read_as("|\\\x7f|"_s, "1:3: the control character 127 has no meaning here"_s));
static_assert(is_read_as("\x1f"_s, "1:1: the control character 31 has no meaning here"_s));
static_assert(is_read_as("\"\\\x1b\""_s, "1:3: the control character 27 has no meaning here"_s));
static_assert(is_read_as("(\x80 \xff)"_s, "(\x80 \xff)"_s));
static_assert(is_read_as("; \0\x7f\n(a)"_s, "(a)"_s));
static_assert(is_read_as("[$t .|x|]"_s, "1:5: a name can't start or end with '.': .x"_s));
static_assert(is_read_as("|x|."_s, "1:1: a name can't start or end with '.': x."_s));
static_assert(is_read_as("(a\n1e5)"_s, "2:1: this is no number: 1e5"_s));
static_assert(is_read_as("(a |b\nc) d"_s, "1:4: this '|' is never closed"_s));
static_assert(is_read_as("(\"a\nb\" \"c)"_s, "2:4: this '\"' is never closed"_s));
static_assert(is_read_as("(a b\\"_s, "1:5: nothing follows this '\\'"_s));
static_assert(is_read_as("\"a\\"_s, "1:3: nothing follows this '\\'"_s));
static_assert(is_read_as(R"("a\d")"_s, R"(1:3: this '\' has no meaning in a string)"_s));
static_assert(is_read_as(R"("\r")"_s, R"(1:2: this '\' has no meaning in a string)"_s));
static_assert(is_read_as("\"\\\xc5\xbc\""_s, R"(1:2: this '\' has no meaning in a string)"_s));
static_assert(is_read_as("\"a\\\nb\""_s, "1:3: this '\\' has no meaning in a string"_s));
static_assert(is_read_as("(ab a abc |a| ab b)"_s, "(ab a abc a ab b)"_s) && read_text<20>("(ab a abc |a| ab b)"_s).num_symbols == 4);
static_assert(is_read_as("2147483648"_s, "1:1: this number is out of range: 2147483648"_s));
static_assert(is_read_as("0.12345678901234567890"_s, "1:1: more than 19 digits after the point: 0.12345678901234567890"_s));
static_assert(has_message(read_text<3>("(a) "_s), "1:1: there is room for 3 characters, and the text is longer"_s));
constexpr auto three_items = read_text<9>("a 12 \"c\""_s);
static_assert(three_items.items_of(three_items.top)[1].position.column == 3 && three_items.items_of(three_items.top)[2].position.column == 6);
static_assert(write_tree(read_text<11>("(a()b()c())"_s)).view() == "(a () b () c ())"_s);
static_assert(write_tree(read_text<13>("a(b(c(d)e)f)g"_s)).view() == "a (b (c (d) e) f) g"_s);
static_assert(sizeof(item) == 24);
static_assert(read_text<3>("a b"_s).symbols().find("c"_s) == no_symbol);
constexpr bool is_long_number_printed_whole()
{
    constexpr auto start = "1:1: this number is out of range: "_s;
    std::array<char, 290> digits;
    digits.fill('7');
    StringView number{digits.data(), digits.size()};
    auto message = message_of(read_text<290>(number));
    return starts_with(message, start) && StringView{message}.exceptPrefix(start.size()) == number;
}
static_assert(is_long_number_printed_whole());

constexpr fixed_point to_number(StringView token) { return parse_number(token).value; }
constexpr bool is_out_of_range(StringView token) { return starts_with(parse_number(token).error, "this number is out of range"_s); }
static_assert(to_number("0.7"_s) == fixed_point{0, 3006477107} && to_number("-0.7"_s) == fixed_point{-1, 1288490189});
static_assert(to_number("2147483647"_s) == fixed_point{INT32_MAX} && to_number("-2147483648"_s) == fixed_point{INT32_MIN});
static_assert(to_number("0.0000000001"_s) == fixed_point{} && to_number("0.0000000002"_s) == fixed_point{0, 1});
static_assert(to_number("0.9999999999"_s) == fixed_point{1} && to_number("0.9999999999999999999"_s) == fixed_point{1});
static_assert(is_out_of_range("2147483647.9999999999"_s) && !is_out_of_range("2147483647.9999999998"_s));
static_assert(is_out_of_range("-2147483648.1"_s) && is_out_of_range("99999999999999999999999999"_s));
static_assert(is_out_of_range("18446744073709551617"_s));
static_assert(!parse_number(""_s).error.isEmpty() && !parse_number("-"_s).error.isEmpty() && !parse_number("+"_s).error.isEmpty());
static_assert(to_number("2.5"_s) * to_number("-1.5"_s) == to_number("-3.75"_s) && to_number("7"_s) / to_number("-2"_s) == to_number("-3.5"_s));
static_assert(to_number("0.7"_s) + to_number("-1"_s) == to_number("-0.3"_s) && -to_number("0.25"_s) - to_number("1"_s) == to_number("-1.25"_s));
static_assert(to_number("-0.5"_s) < to_number("-0.25"_s) && to_number("-0.25"_s) < to_number("0"_s) && double(to_number("-1.25"_s)) == -1.25);
static_assert(fixed_point{INT32_MIN} / fixed_point{1} == fixed_point{INT32_MIN} && -fixed_point{INT32_MAX} == fixed_point{-INT32_MAX});

constexpr fixed_point largest{INT32_MAX, UINT32_MAX}, smallest{INT32_MIN}, least{0, 1};
static_assert(largest - fixed_point{} == largest && smallest + fixed_point{} == smallest);
static_assert(fixed_point{-65536} * fixed_point{32768} == smallest);
static_assert(least / fixed_point{2} == least && -least / fixed_point{2} == -least && least * to_number("0.5"_s) == least);

template<auto Compute> concept is_constant = requires { typename std::bool_constant<(Compute(), true)>; };
static_assert(is_constant<[] { return largest + fixed_point{}; }>);
static_assert(!is_constant<[] { return largest + least; }> && !is_constant<[] { return smallest - least; }>);
static_assert(!is_constant<[] { return -smallest; }> && !is_constant<[] { return smallest / fixed_point{-1}; }>);
static_assert(!is_constant<[] { return fixed_point{65536} * fixed_point{32768}; }>);
static_assert(!is_constant<[] { return fixed_point{65536} * fixed_point{65536}; }>);
static_assert(!is_constant<[] { return fixed_point{1} / fixed_point{}; }> && !is_constant<[] { return fixed_point{4} / least; }>);

constexpr u64 next_random(u64& state) { return (state = state * 6364136223846793005u + 1442695040888963407u) >> 24; }

constexpr i64 signed_bits(fixed_point x) { return x.whole * (i64{1} << 32) + x.fraction; }
constexpr double magnitude_of(double x) { return x < 0 ? -x : x; }

// Returns the fraction 0.digits in units of 2^-32, rounded to nearest and ties up. Takes at most 19 digits.
constexpr u64 rounded_fraction(StringView digits)
{
    std::array<char, 19> digit_values{};
    for (usize i = 0; i < digits.size(); i++)
        digit_values[i] = char(digits[i] - '0');
    u64 bits = 0;
    for (int num_bits = 0; num_bits < 33; num_bits++)
    {
        bool has_carry = false;
        for (usize i = digits.size(); i-- > 0; )
        {
            int doubled_digit = digit_values[i] * 2 + has_carry;
            has_carry = doubled_digit >= 10;
            digit_values[i] = char(doubled_digit % 10);
        }
        bits = bits * 2 + has_carry;
    }
    return (bits + 1) / 2;
}

// Returns true when compute() is a * b / divisor, rounded to nearest with ties away from zero, or out of range.
constexpr bool is_quotient_right(i64 a, i64 b, i64 divisor, auto compute)
{
    double estimate = double(a) * double(b) / double(divisor);
    if (magnitude_of(estimate) >= 0x1p63 - 0x1p14)
        return true;
    i64 quotient = signed_bits(compute());
    if (magnitude_of(estimate - double(quotient)) > 1 + magnitude_of(estimate) * 0x1p-50)
        return false;
    // The remainder is exact modulo 2^64. The estimate excluded the other quotients that leave the same one.
    i64 remainder = i64(u64(a) * u64(b) - u64(quotient) * u64(divisor));
    u64 size = remainder < 0 ? -u64(remainder) : u64(remainder), divisor_size = divisor < 0 ? -u64(divisor) : u64(divisor);
    bool is_away_from_zero = ((remainder < 0) != (divisor < 0)) == (estimate > 0);
    return size < divisor_size && (size < divisor_size - size || size == divisor_size - size && is_away_from_zero);
}
constexpr bool is_sum_right(i64 whole, u32 fraction, auto compute)
{
    return whole < INT32_MIN || whole > INT32_MAX || compute() == fixed_point{i32(whole), fraction};
}
constexpr bool is_arithmetic_right(int num_pairs)
{
    u64 state = 1;
    for (int n = 0; n < num_pairs; n++)
    {
        auto a = fixed_point::from_bits(next_random(state) << 32 | u32(next_random(state)));
        auto b = fixed_point::from_bits(next_random(state) << 32 | u32(next_random(state)));
        a.whole >>= next_random(state) % 32;
        b.whole >>= next_random(state) % 32;
        i64 x = signed_bits(a), y = signed_bits(b), one = i64{1} << 32;
        u32 fraction_sum = a.fraction + b.fraction, fraction_difference = a.fraction - b.fraction;
        i64 whole_sum = i64{a.whole} + b.whole + (fraction_sum < a.fraction);
        i64 whole_difference = i64{a.whole} - b.whole - (a.fraction < b.fraction);
        if (!is_sum_right(whole_sum, fraction_sum, [&] { return a + b; })
            || !is_sum_right(whole_difference, fraction_difference, [&] { return a - b; })
            || !is_quotient_right(x, y, one, [&] { return a * b; })
            || (y && !is_quotient_right(x, one, y, [&] { return a / b; })) || (a < b) != (x < y))
            return false;
    }
    return true;
}
constexpr bool is_every_fraction_right(int num_fractions)
{
    u64 state = 1;
    for (int n = 0; n < num_fractions; n++)
    {
        usize num_digits = 1 + next_random(state) % 19;
        std::array<char, 21> token{'0', '.'};
        for (usize i = 0; i < num_digits; i++)
            token[i + 2] = char('0' + next_random(state) % 10);
        if (to_number({token.data(), num_digits + 2}).bits() != rounded_fraction({token.data() + 2, num_digits}))
            return false;
    }
    return true;
}

constexpr auto rule = read_literal(R"(
    ; somebody one level removed tells a friend
    (<- (claims $l $event $suspect [$t $x])
        (claims $t $event $suspect [$x])
        (acquainted $t $l)
        (!= $l $x))
)");
static_assert(!rule.has_error(), message_of(rule));
static_assert(rule.num_items == 25 && rule.num_symbols == 9);
static_assert(rule.symbols().name(rule.symbols().find("claims"_s)) == "claims"_s && rule.symbols().find("clams"_s) == no_symbol);
static_assert(rule.items_of(rule.top).size() == 1);
constexpr auto goals = rule.items_of(rule.items_of(rule.top)[0]);
static_assert(goals.size() == 5 && rule.text_of(goals[0]) == "<-"_s && goals[3].position.column == 9);
static_assert(rule.items_of(goals[1])[4].list.opener == '[' && rule.text_of(rule.items_of(rule.items_of(goals[1])[4])[1]) == "x"_s);
static_assert(rule.items_of(goals[1])[0].symbol_index == rule.items_of(goals[2])[0].symbol_index);

constexpr auto two_spellings = read_literal(R"(a|b c| \a\b\ c "ab c")");
static_assert(two_spellings.num_symbols == 1 && two_spellings.num_items == 3);
static_assert(two_spellings.items_of(two_spellings.items_of(two_spellings.top)[2]).isEmpty() && two_spellings.text_of(two_spellings.top).isEmpty());
static_assert(read_literal("a").top.position.line == __LINE__);
static_assert(read_text<2>("a"_s, {}, 700).top.position.line == 700);
static_assert(has_message(read_text<2>("(]"_s, "rules.lisp"_s, 12), "rules.lisp:12:2: expected ')' but found ']'; the '(' is at 12:1"_s));
static_assert(starts_with(message_of(read_literal(")")), __FILE__ ":"_s) && read_literal("a").file_name == __FILE__ ""_s);

constexpr auto tree_of_temporary_text = [] {
    written_text text;
    text.add("(told \"by Bob\")"_s);
    return read_text<20>(text.view());
}();
static_assert(write_tree(tree_of_temporary_text).view() == "(told \"by Bob\")"_s);
static_assert(!is_constant<[] { return rule.top.number; }> && !is_constant<[] { return goals[0].list.opener; }>);

constexpr auto small_rule = shrink_to_fit<rule>();
static_assert(small_rule.items.size() == 25 && small_rule.symbol_ranges.size() == 9 && small_rule.sorted_symbols.size() == 9);
static_assert(StringView{small_rule.chars.data(), small_rule.chars.size()} == "<-claimsleventsuspecttxacquainted!="_s);
static_assert(write_tree(small_rule).view() == write_tree(rule).view() && small_rule.symbols().find("x"_s) == rule.symbols().find("x"_s));

constexpr auto short_rule = read_literal(R"((<- (told $l [$t . $up]) (heard $t 7 "no \"way\"" 0.5)))");
constexpr auto same_rule = read_literal(R"(
    (<- (told $l [$|t| . $up])   ; written elsewhere, with other spaces
        (heard $t 7.0 "no \"way\"" .50))
)");
constexpr int no_positions = 0;
template<typename T> struct type_without_positions
{
    using type = T;
};
template<char Opener, auto P, typename... Items> struct type_without_positions<list_type<Opener, P, Items...>>
{
    using type = list_type<Opener, no_positions, typename type_without_positions<Items>::type...>;
};
template<char Opener, auto P, typename Rest, typename... Items>
struct type_without_positions<dotted_list_type<Opener, P, Rest, Items...>>
{
    using type = dotted_list_type<Opener, no_positions, typename type_without_positions<Rest>::type,
                                  typename type_without_positions<Items>::type...>;
};
template<const auto& Tree> using bare_type_of = type_without_positions<type_of<Tree>>::type;

constexpr bool has_positions_of(const auto&, const item&, const atom&) { return true; }
template<char Opener, auto P, typename Rest, typename... Items>
constexpr bool has_positions_of(const auto& tree, const item& x, dotted_list_type<Opener, P, Rest, Items...>);
template<char Opener, auto P, typename... Items>
constexpr bool has_positions_of(const auto& tree, const item& x, list_type<Opener, P, Items...>)
{
    auto items = tree.items_of(x);
    u32 i = 0;
    auto has_position_of_next = [&](auto type) {
        u32 at = i++;
        return items[at].position.line == P.of_item[at].line && items[at].position.column == P.of_item[at].column
            && has_positions_of(tree, items[at], type);
    };
    return items.size() == sizeof...(Items) && (has_position_of_next(Items{}) && ...);
}
template<char Opener, auto P, typename Rest, typename... Items>
constexpr bool has_positions_of(const auto& tree, const item& x, dotted_list_type<Opener, P, Rest, Items...>)
{
    return has_positions_of(tree, x, list_type<Opener, P, Items..., Rest>{});
}

using up = variable_type<"up">;
using teller = variable_type<"t">;
using told = list_type<'(', no_positions, symbol_type<"told">, variable_type<"l">, dotted_list_type<'[', no_positions, up, teller>>;
using heard = list_type<'(', no_positions, symbol_type<"heard">, teller, number_type<fixed_point{7}>, string_type<"no \"way\"">,
                        number_type<fixed_point{0, 1u << 31}>>;
static_assert(std::is_same_v<bare_type_of<short_rule>, list_type<0, no_positions, list_type<'(', no_positions, symbol_type<"<-">, told, heard>>>);
static_assert(std::is_same_v<bare_type_of<short_rule>, bare_type_of<same_rule>>);
static_assert(!std::is_same_v<type_of<short_rule>, type_of<same_rule>>);
static_assert(has_positions_of(same_rule, same_rule.top, type_of<same_rule>{}));
static_assert(!has_positions_of(same_rule, same_rule.top, type_of<short_rule>{}));
constexpr auto small_short_rule = shrink_to_fit<short_rule>();
constexpr auto copied_again = shrink_to_fit<small_short_rule>();
static_assert(std::is_same_v<bare_type_of<small_short_rule>, bare_type_of<short_rule>> && std::is_same_v<bare_type_of<copied_again>, bare_type_of<short_rule>>);
static_assert(small_short_rule.items.size() == 14 && sizeof(small_short_rule) * 4 < sizeof(short_rule) * 3);
static_assert(StringView{small_short_rule.chars.data(), small_short_rule.chars.size()} == R"(<-toldltupheardno "way")"_s);
constexpr auto no_items = read_literal(" ; nothing");
constexpr auto small_no_items = shrink_to_fit<no_items>();
static_assert(small_no_items.items.empty() && std::is_same_v<bare_type_of<small_no_items>, list_type<0, no_positions>>);

constexpr auto empty_texts = read_literal("|| \"\" ()");
static_assert(std::is_same_v<bare_type_of<empty_texts>, list_type<0, no_positions, symbol_type<"">, string_type<"">, list_type<'(', no_positions>>>);

constexpr auto mixed = read_literal("{-5 [a b . c]} ({})");
using mixed_type = list_type<0, no_positions, list_type<'{', no_positions, number_type<fixed_point{-5}>,
                                          dotted_list_type<'[', no_positions, symbol_type<"c">, symbol_type<"a">, symbol_type<"b">>>,
                             list_type<'(', no_positions, list_type<'{', no_positions>>>;
static_assert(std::is_same_v<bare_type_of<mixed>, mixed_type>);

constexpr auto round_and_dotted = read_literal("(a . b) [c] \"nine char\"");
static_assert(std::is_same_v<bare_type_of<round_and_dotted>, list_type<0, no_positions, dotted_list_type<'(', no_positions, symbol_type<"b">, symbol_type<"a">>,
                                                                  list_type<'[', no_positions, symbol_type<"c">>, string_type<"nine char">>>);

constexpr auto booleans = read_literal("(alive $x #t) #f");
using alive = list_type<'(', no_positions, symbol_type<"alive">, variable_type<"x">, boolean_type<true>>;
static_assert(std::is_same_v<bare_type_of<booleans>, list_type<0, no_positions, alive, boolean_type<false>>>);
static_assert(booleans.items_of(booleans.top)[1].is_true == false && booleans.text_of(booleans.items_of(booleans.top)[1]).isEmpty());

constexpr auto characters = read_literal(R"((#\a . #\space) #\ż a "a")");
using a_and_space = dotted_list_type<'(', no_positions, character_type<U' '>, character_type<U'a'>>;
static_assert(std::is_same_v<bare_type_of<characters>, list_type<0, no_positions, a_and_space, character_type<U'\u017c'>, symbol_type<"a">, string_type<"a">>>);
static_assert(characters.num_chars == 2 && characters.items_of(characters.top)[1].character == 0x17c);
static_assert(characters.text_of(characters.items_of(characters.top)[1]).isEmpty());

constexpr auto abbreviated = read_literal("('a [`$b] ,(c) ,@d ''a)");
constexpr auto written_out = read_literal("((quote a) [(quasiquote $b)] (unquote (c)) (unquote-splicing d) (quote (quote a)))");
static_assert(std::is_same_v<bare_type_of<abbreviated>, bare_type_of<written_out>>);
static_assert(abbreviated.num_items == 20 && abbreviated.num_symbols == 8);

constexpr bool is_same_but_for_positions(const auto& a, const auto& b)
{
    if (a.num_items != b.num_items || a.num_symbols != b.num_symbols || a.top.list.range.size != b.top.list.range.size)
        return false;
    for (u32 i = 1; i <= a.num_items; i++)
    {
        auto &x = a.items[a.items.size() - i], &y = b.items[b.items.size() - i];
        if (x.kind != y.kind || a.text_of(x) != b.text_of(y) || x.has_name() && x.symbol_index != y.symbol_index)
            return false;
        else if (x.kind == item_kind::list)
            if (x.list.opener != y.list.opener || x.list.is_dotted != y.list.is_dotted || x.list.range.size != y.list.range.size
                || a.items.size() - x.list.range.first != b.items.size() - y.list.range.first)
                return false;
    }
    return true;
}
static_assert(is_same_but_for_positions(abbreviated, written_out));
static_assert(!is_same_but_for_positions(abbreviated, read_literal("('a [`$b] ,(c) ,@d ''b)")));

constexpr bool is_same_data(StringView a, StringView b)
{
    auto tree = read_text<100>(a), other = read_text<100>(b);
    return !tree.has_error() && !other.has_error() && is_same_but_for_positions(tree, other) && write_tree(tree).view() == write_tree(other).view();
}
static_assert(is_same_data("(foo . (bar . (baz . ())))"_s, "(foo bar baz)"_s));
static_assert(is_same_data("(foo . (bar . baz))"_s, "(foo bar . baz)"_s));
static_assert(!is_same_data("(foo . (bar . baz))"_s, "(foo bar baz)"_s));
static_assert(is_same_data("(a . ())"_s, "(a)"_s) && is_same_data("(() . ())"_s, "(())"_s) && !is_same_data("(a . b)"_s, "(a b)"_s));
static_assert(is_same_data("((a . b) . (c . d))"_s, "((a . b) c . d)"_s) && is_same_data("(((a . (b)) . (c)) . (d))"_s, "(((a b) c) d)"_s));
static_assert(is_same_data("(a b . (c d . (e f)))"_s, "(a b c d e f)"_s) && is_same_data("((a) . ((b) (c d)))"_s, "((a) (b) (c d))"_s));
static_assert(is_same_data("(a (b c) . (d (e . (f)) . g))"_s, "(a (b c) d (e f) . g)"_s));
static_assert(is_same_data("[a . [b . [c]]] {a . {b . c}}"_s, "[a b c] {a b . c}"_s));

// With other brackets, the rest stays a list of its own.
static_assert(is_read_unchanged("(a . [b]) [a . (b . {c d})] {a . (())}"_s) && is_same_data("(a . [b . [c]])"_s, "(a . [b c])"_s));
static_assert(is_same_data("(a . (b . [c]))"_s, "(a b . [c])"_s) && is_same_data("(a . [b . (c . (d))])"_s, "(a . [b . (c d)])"_s));
// An empty one ends the list, whatever its brackets.
static_assert(is_same_data("[a . ()] {a . (b . [])} (a . []) (a . [b . ()]) (a . [()])"_s, "[a] {a . (b)} (a) (a . [b]) (a . [()])"_s));

// A ' after the '.' starts a list with the name quote, which is joined too.
static_assert(is_same_data("(foo . (bar . (baz . '())))"_s, "(foo bar baz quote ())"_s));
static_assert(is_same_data("(a . 'b)"_s, "(a quote b)"_s) && is_same_data("(a . ,(b))"_s, "(a unquote (b))"_s));
static_assert(is_same_data("(a . `(b . ,@c))"_s, "(a quasiquote (b unquote-splicing c))"_s));
static_assert(is_same_data("(quote . (a))"_s, "'a"_s) && is_same_data("'(a . (b))"_s, "(quote (a b))"_s) && is_same_data("('a . 'b)"_s, "((quote a) quote b)"_s));

static_assert(is_same_data("(a .(b)) (a .\n(b)) (a . ; c)\n (b))"_s, "(a b) (a b) (a b)"_s));
static_assert(is_same_data("(a . #|(|# (b) #|x|# ) (a #|.|# b) (a #|b|# . c)"_s, "(a b) (a b) (a . c)"_s));
static_assert(is_same_data("(a . .5) (a .5) (a . -.5) (a . 0.5)"_s, "(a . 0.5) (a 0.5) (a . -0.5) (a . .5)"_s));
static_assert(is_same_data(R"((a.b . (c.d)) (a |.| (b)) (a \. b) (a . |.|) (a #\. b) (a . #\.))"_s,
                           R"((a.b c.d) (a |.| (b)) (a |.| b) (a . \.) (a #\. b) (a . #\.))"_s));
static_assert(is_same_data(R"((a ."b") (a .,b) (a . #f) (a . #\() (a . $b))"_s, R"((a . "b") (a unquote b) (a . #f) (a . #\() (a . $b))"_s));

constexpr auto nested_dots = read_literal("(foo . (bar . (baz . ()))) (foo . (bar . baz))");
constexpr auto without_nested_dots = read_literal("(foo bar baz) (foo bar . baz)");
static_assert(std::is_same_v<bare_type_of<nested_dots>, bare_type_of<without_nested_dots>> && nested_dots.num_items == 8);
static_assert(has_positions_of(nested_dots, nested_dots.top, type_of<nested_dots>{}));
constexpr bool is_joined_item_at(u32 i, u32 column)
{
    return nested_dots.items_of(nested_dots.items_of(nested_dots.top)[0])[i].position.column == column;
}
static_assert(is_joined_item_at(0, 2) && is_joined_item_at(1, 9) && is_joined_item_at(2, 16));

// Each text fills one of the arrays that read_text() allocates.
static_assert(has_message(read_text<3>("'''"_s), "1:3: nothing follows the character '"_s));
static_assert(has_message(read_text<7>("'`,,@,@"_s), "1:6: nothing follows the characters ,@"_s));
static_assert(has_message(read_text<5>("#;'''"_s), "1:5: nothing follows the character '"_s));
static_assert(read_text<9>("'a`b,c,@d"_s).num_symbols == 8 && read_text<9>("'a`b,c,@d"_s).symbol_ranges.size() == 8);
// The items of the innermost list overlap the place they are moved to.
static_assert(write_tree(read_text<4>("'''a"_s)).view() == "(quote (quote (quote a)))"_s);

constexpr auto small_abbreviated = shrink_to_fit<abbreviated>();
static_assert(std::is_same_v<bare_type_of<small_abbreviated>, bare_type_of<written_out>> && small_abbreviated.file_name == __FILE__ ""_s);
constexpr auto two_kinds = read_literal("($x x)");
using variable_and_symbol = list_type<0, no_positions, list_type<'(', no_positions, variable_type<"x">, symbol_type<"x">>>;
static_assert(two_kinds.num_symbols == 1 && std::is_same_v<bare_type_of<two_kinds>, variable_and_symbol>);

template<typename T> constexpr int num_goals = -1;
template<auto P, auto Q, typename Head, typename... Goals>
constexpr int num_goals<list_type<0, P, list_type<'(', Q, symbol_type<"<-">, Head, Goals...>>> = sizeof...(Goals);
static_assert(num_goals<type_of<rule>> == 3 && num_goals<type_of<short_rule>> == 1);

constexpr bool is_nested_correctly(StringView text)
{
    std::array<char, 16> expected{};
    usize depth = 0;
    for (char ch : text)
        if (ch == '(' || ch == '[' || ch == '{')
            expected[depth++] = ch == '(' ? ')' : char(ch + 2);
        else if (ch != 'a' && (!depth || expected[--depth] != ch))
            return false;
    return !depth;
}
template<usize Length> constexpr int count_valid_texts()
{
    constexpr StringView alphabet = "()[]{}a"_s;
    std::array<usize, Length> digits{};
    for (int num_valid = 0;;)
    {
        std::array<char, Length> chars{};
        for (usize i = 0; i < Length; i++)
            chars[i] = alphabet[digits[i]];
        StringView text{chars.data(), Length};
        bool is_valid = !read_text<Length>(text).has_error();
        if (is_valid != is_nested_correctly(text))
            return -1;
        num_valid += is_valid;
        usize i = 0;
        while (i < Length && ++digits[i] == alphabet.size())
            digits[i++] = 0;
        if (i == Length)
            return num_valid;
    }
}

constexpr bool is_every_random_text_read_the_same_twice(int num_texts)
{
    constexpr StringView pieces[] = {"("_s, ")"_s, "["_s, "]"_s, "{"_s, "}"_s, "a"_s, "$x"_s, " "_s, "\n"_s, "."_s, "12"_s, "-"_s, ";"_s, "\""_s, "|"_s,
                                      "\\"_s, "n"_s, "\"a\""_s, "|b|"_s, "0.7"_s, "'"_s, "`"_s, ",@"_s, ","_s, "@"_s, "$"_s, "#|"_s, "|#"_s, "#;"_s, "1-"_s, "() "_s, "[b] "_s, "#"_s, "#f"_s,
                                      "#\\"_s, "#\\tab"_s, "#\\\xc5\xbc"_s, "#\\ "_s, "#\\x"_s, "1f"_s};
    u64 state = 1;
    int num_valid = 0;
    for (int n = 0; n < num_texts; n++)
    {
        written_text text;
        for (int i = 0; i < 7; i++)
            text.add(pieces[next_random(state) % array_size(pieces)]);
        auto tree = read_text<30>(text.view());
        if (tree.has_error())
            continue;
        auto once = write_again(text.view());
        auto again = read_text<200>(once.view());
        if (write_again(once.view()).view() != once.view() || again.num_items != tree.num_items || again.num_symbols != tree.num_symbols)
            return false;
        num_valid++;
    }
    return num_valid > num_texts / 50;
}

constexpr bool is_every_spelling_read_as_the_name(int num_names)
{
    constexpr StringView alphabet = "ab1.-$@#|\\\"'(); \nn"_s;
    u64 state = 1;
    for (int n = 0; n < num_names; n++)
    {
        written_text name, symbol, string;
        string.add('"');
        bool is_in_bars = false;
        for (u64 i = 0, size = next_random(state) % 8; i < size; i++)
        {
            char ch = alphabet[next_random(state) % alphabet.size()];
            name.add(ch);
            if (ch == '"' || ch == '\\')
                string.add('\\');
            string.add(ch);
            if (next_random(state) % 3 == 0)
            {
                symbol.add('|');
                is_in_bars = !is_in_bars;
            }
            if (ch == '|' || ch == '\\' || (!is_in_bars && ch != 'a') || next_random(state) % 4 == 0)
                symbol.add('\\');
            symbol.add(ch);
        }
        symbol.add(is_in_bars ? "|"_s : "||"_s);
        string.add('"');
        auto symbols = read_text<40>(symbol.view());
        auto strings = read_text<40>(string.view());
        if (symbols.num_items != 1 || strings.num_items != 1)
            return false;
        auto &read_symbol = symbols.items_of(symbols.top)[0], &read_string = strings.items_of(strings.top)[0];
        if (read_symbol.kind != item_kind::symbol || read_string.kind != item_kind::string
            || symbols.text_of(read_symbol) != name.view() || strings.text_of(read_string) != name.view())
            return false;
    }
    return true;
}

constexpr bool is_every_character_decoded_again(u32 distance)
{
    for (char32_t character = 0; character <= 0x10ffff; character += distance)
        if (is_unicode_scalar_value(character) && decode_utf8_character(encode_utf8_character(character).view()) != character)
            return false;
    return true;
}
constexpr bool is_every_hex_code_read(u32 distance)
{
    for (char32_t code = 0; code < 0x120000; code += distance)
        for (auto digits : {"0123456789abcdef"_s, "0123456789ABCDEF"_s})
        {
            written_text text;
            text.add('x');
            for (u32 shift = 24; shift; shift -= 4)
                if (code >> (shift - 4) || shift == 4)
                    text.add(digits[code >> (shift - 4) & 15]);
            if (parse_character(text.view()) != (is_unicode_scalar_value(code) ? code : no_character))
                return false;
        }
    return true;
}
// Counts the valid characters among the texts made of any byte and then of num_later_bytes out of later_bytes.
constexpr u32 count_characters(StringView later_bytes, u32 num_later_bytes)
{
    u32 num_endings = 1, num_valid = 0;
    for (u32 i = 0; i < num_later_bytes; i++)
        num_endings *= u32(later_bytes.size());
    for (u32 first_byte = 0; first_byte < 256; first_byte++)
        for (u32 n = 0; n < num_endings; n++)
        {
            std::array<char, 5> text{char(first_byte)};
            for (u32 i = 0, digits = n; i < num_later_bytes; i++, digits /= u32(later_bytes.size()))
                text[i + 1] = later_bytes[digits % later_bytes.size()];
            num_valid += decode_utf8_character({text.data(), num_later_bytes + 1}) != no_character;
        }
    return num_valid;
}
constexpr bool is_every_byte_sequence_checked()
{
    std::array<char, 256> bytes{};
    for (u32 i = 0; i < 256; i++)
        bytes[i] = char(i);
    StringView all_bytes{bytes.data(), bytes.size()};
    // Four bytes that start with F0 have 4 valid second bytes among these, F1 to F3 have 6 each, and F4 has 2.
    constexpr auto some_bytes = "\x7f\x80\x8f\x90\x9f\xa0\xbf\xc0"_s;
    return count_characters(all_bytes, 0) == 128 && count_characters(all_bytes, 1) == 0x800 - 0x80
           && count_characters(all_bytes, 2) == 0x10000 - 0x800 - 0x800
           && count_characters(some_bytes, 3) == (4 + 3 * 6 + 2) * 6 * 6 && count_characters(some_bytes, 4) == 0;
}

constexpr bool is_every_name_found(u32 num_names)
{
    constexpr u32 num_different = 50;
    std::array<char, num_different * 2> chars{};
    std::array<index_range, num_different> ranges{};
    std::array<u32, num_different> sorted{}, index_of{};
    for (u32 i = 0; i < num_different; i++)
    {
        chars[i * 2] = char('a' + i % 7);
        chars[i * 2 + 1] = char('a' + i / 7);
        index_of[i] = no_symbol;
    }
    symbol_table table{chars.data(), ranges.data(), sorted.data()};
    u64 state = 1;
    for (u32 n = 0; n < num_names; n++)
    {
        u32 i = u32(next_random(state) % num_different), num_before = table.num_symbols;
        symbol_names names{{chars.data(), chars.size()}, {ranges.data(), num_before}, {sorted.data(), num_before}};
        if (names.find({&chars[i * 2], 2}) != index_of[i])
            return false;
        u32 index = table.find_or_add({i * 2, 2});
        if (index_of[i] == no_symbol ? index != num_before || table.num_symbols != num_before + 1 : index != index_of[i])
            return false;
        index_of[i] = index;
    }
    return true;
}

bool is_same_range(index_range a, index_range b, u32 shift = 0) { return a.first == b.first + shift && a.size == b.size; }

bool is_same_item(const item& a, const item& b, u32 shift)
{
    if (a.kind != b.kind || a.position.line != b.position.line || a.position.column != b.position.column)
        return false;
    else if (a.has_name())
        return a.symbol_index == b.symbol_index;
    else if (a.kind == item_kind::number)
        return a.number == b.number;
    else if (a.kind == item_kind::boolean)
        return a.is_true == b.is_true;
    else if (a.kind == item_kind::character)
        return a.character == b.character;
    else if (a.kind == item_kind::string)
        return is_same_range(a.char_range, b.char_range);
    else
        return a.list.opener == b.list.opener && a.list.is_dotted == b.list.is_dotted
               && is_same_range(a.list.range, b.list.range, shift);
}

template<usize N> bool is_same_tree(StringView text)
{
    auto a = read_text<N>(text, "a file"_s, 7);
    auto b = read_text(text, "a file"_s, 7);
    if (a.has_error() || b.has_error())
        return StringView{message_of(a)} == message_of(b) && !b.items.size() && !b.chars.size();
    u32 shift = u32(a.items.size()) - a.num_items;
    bool is_same = a.num_items == b.items.size() && a.num_chars == b.chars.size() && a.num_symbols == b.symbol_ranges.size()
                   && a.num_symbols == b.sorted_symbols.size() && is_same_item(a.top, b.top, shift);
    for (u32 i = 0; is_same && i < a.num_items; i++)
        is_same = is_same_item(a.items[shift + i], b.items[i], shift);
    for (u32 i = 0; is_same && i < a.num_chars; i++)
        is_same = a.chars[i] == b.chars[i];
    for (u32 i = 0; is_same && i < a.num_symbols; i++)
        is_same = is_same_range(a.symbol_ranges[i], b.symbol_ranges[i]) && a.sorted_symbols[i] == b.sorted_symbols[i];
    return is_same && write_tree(a).view() == write_tree(b).view();
}

template<usize Length> bool is_every_short_text_same()
{
    constexpr auto alphabet = "()[]{}a"_s;
    u32 num_texts = 1;
    for (u32 i = 0; i < Length; i++)
        num_texts *= u32(alphabet.size());
    for (u32 n = 0; n < num_texts; n++)
    {
        char chars[Length];
        for (u32 i = 0, digits = n; i < Length; i++, digits /= u32(alphabet.size()))
            chars[i] = alphabet[digits % alphabet.size()];
        if (!is_same_tree<Length>({chars, Length}))
            return false;
    }
    return true;
}

bool is_every_random_text_same(int num_texts)
{
    constexpr StringView pieces[] = {"("_s, ")"_s, "["_s, "]"_s, "a"_s, "$x"_s, "$"_s, "'"_s, "`"_s, ",@"_s, "#|"_s, "|#"_s, "#;"_s, " "_s, "\n"_s, "."_s, "12"_s, ";"_s, "\""_s, "|"_s, "\\"_s,
                                     "\"a\""_s, "|b c|"_s, "0.7"_s, "() "_s, "[b] "_s, "(a . b)"_s, "\"\\n\""_s, " cd "_s, " c"_s, "{e}"_s, "#t "_s, "#f"_s, "#\\"_s, "#\\a "_s};
    u64 state = 5;
    int num_valid = 0;
    for (int n = 0; n < num_texts; n++)
    {
        written_text text;
        for (int i = 0; i < 8; i++)
            text.add(pieces[next_random(state) % array_size(pieces)]);
        if (!is_same_tree<64>(text.view()))
            return false;
        num_valid += !read_text(text.view()).has_error();
    }
    return num_valid > num_texts / 50;
}

bool is_old_tree_kept()
{
    auto rules = read_text("(a |two words| \"b\")"_s);
    auto& list = rules.items_of(rules.top)[0];
    auto name = rules.text_of(rules.items_of(list)[1]);
    if (auto typo = read_text("(a c"_s); !typo.has_error())
        rules = move(typo);
    auto moved = move(rules);
    bool is_kept = write_tree(moved).view() == "(a |two words| \"b\")"_s && name == "two words"_s
                   && name.data() == moved.text_of(moved.items_of(list)[1]).data();
    if (auto fixed = read_text("(a c)"_s); !fixed.has_error())
        moved = move(fixed);
    return is_kept && write_tree(moved).view() == "(a c)"_s;
}

bool is_long_text_read()
{
    constexpr auto line =
        "(<- (claims $l $event $suspect [$t $x]) (claims $t $event $suspect [$x]) (acquainted $t $l) (!= $l 10))\n"_s;
    HeapArray<char[]> text{DefaultInit, 10'000 * line.size()};
    for (u32 i = 0; i < text.size(); i++)
        text[i] = line[i % line.size()];
    auto tree = read_text({text.get(), text.size()});
    constexpr u32 depth = 500'000;
    HeapArray<char[]> nested{DefaultInit, 2 * depth};
    for (u32 i = 0; i < nested.size(); i++)
        nested[i] = i < depth ? '(' : ')';
    auto unfinished = read_text({nested.get(), depth}), finished = read_text({nested.get(), nested.size()});
    return !tree.has_error() && tree.items.size() == 25 * 10'000 && finished.items.size() == depth
           && message_of(unfinished) == "1:500000: this '(' is never closed"_s;
}

bool is_life_read()
{
    auto tree = read_text(text_of_sample(life_cl), "life.cl"_s);
    auto num_items_of_kind = [&](item_kind kind) {
        u32 num_items = 0;
        for (const auto& x : tree.items)
            num_items += x.kind == kind;
        return num_items;
    };
    // The numbers of items that Guile's read returns, with 'x as (quote x).
    return !tree.has_error() && num_items_of_kind(item_kind::symbol) == 385 && num_items_of_kind(item_kind::number) == 18
           && num_items_of_kind(item_kind::string) == 5 && num_items_of_kind(item_kind::list) == 219 && tree.items.size() == 385 + 18 + 5 + 219;
}

constexpr usize max_rule_size = 600;

struct rule_writer
{
    written_text out;
    u64 state;

    u32 random_below(u32 n) { return u32(next_random(state) % n); }
    template<usize N> void add_any_of(const StringView (&texts)[N]) { out.add(texts[random_below(N)]); }
    void add_count(u32 n) { write_number(out, {i32(n), 0}); }
    void add_fraction()
    {
        write_number(out, fixed_point::from_bits(next_random(state) % (u64{2} << 32) - (u64{1} << 32)));
    }
    void add_line(u32 depth)
    {
        out.add('\n');
        for (u32 i = 0; i < depth * 2; i++)
            out.add(' ');
    }
    void add_name()
    {
        constexpr StringView first_parts[] = {"bogu"_s, "brzeti"_s, "dobro"_s, "jaro"_s, "kazi"_s, "ludo"_s, "mści"_s, "prze"_s,
                                              "raci"_s, "sobie"_s, "stani"_s, "świeto"_s, "wielo"_s, "włodzi"_s, "zdzi"_s, "żeli"_s};
        constexpr StringView last_parts[] = {"bor"_s, "chna"_s, "gniew"_s, "mir"_s, "mysł"_s, "rad"_s, "sław"_s, "wit"_s};
        constexpr StringView places[] = {"łęczna"_s, "młyn"_s, "nowy-dwór"_s, "rzeszów"_s, "stary-sącz"_s, "żnin"_s};
        add_any_of(first_parts);
        add_any_of(last_parts);
        if (random_below(3))
        {
            out.add("-z-"_s);
            add_any_of(places);
        }
    }
    void add_sentence()
    {
        constexpr StringView openings[] = {"Psst."_s, "By the gods!"_s, "You didn't hear this from me;"_s, "(whispers)"_s,
                                           "\\o/"_s, "Źle, bardzo źle."_s};
        constexpr StringView claims[] = {"the miller's \"flour\" is chalk"_s, "somebody sold the bell; again"_s,
                                         "#| nobody |# saw the knife"_s, "he owes me 12.5 crowns"_s,
                                         "the well\n\tis talking"_s, "ask the one-eyed goose"_s};
        written_text sentence;
        sentence.add(openings[random_below(array_size(openings))]);
        sentence.add(' ');
        sentence.add(claims[random_below(array_size(claims))]);
        write_quoted(out, '"', sentence.view());
    }
    void add_npc()
    {
        constexpr StringView trades[] = {"smith"_s, "gravedigger"_s, "|rat catcher|"_s, "beekeeper"_s,
                                         "|witch (retired)|"_s, "tax\\ collector"_s};
        constexpr char32_t initials[] = {U'ż', U'(', U' ', U'Q', U'\n', U';'};
        out.add("(npc "_s);
        add_name();
        out.add(" {trade "_s);
        add_any_of(trades);
        out.add(" age "_s);
        add_count(16 + random_below(80));
        out.add(" courage "_s);
        add_fraction();
        out.add(" initial "_s);
        write_character(out, initials[random_below(array_size(initials))]);
        out.add(random_below(2) ? " sober #t}"_s : " sober #f}"_s);
        add_line(1);
        out.add("(knows "_s);
        add_name();
        out.add(" . ("_s);
        add_name();
        out.add(random_below(2) ? " . $others)))"_s : ")))"_s);
    }
    void add_gossip()
    {
        u32 event = random_below(1'000);
        out.add("(<- (claims $l event-"_s);
        add_count(event);
        out.add(" $suspect [$t . $tellers])"_s);
        add_line(1);
        out.add("(claims $t event-"_s);
        add_count(event);
        out.add(" $suspect $tellers)"_s);
        add_line(1);
        out.add(random_below(2) ? "#;(rivals $l [$t #;'never . $suspect]) (acquainted $t $l)"_s : "(acquainted $t $l)"_s);
        add_line(1);
        out.add("(!= $l "_s);
        add_name();
        out.add(") (> (trust $l $t) "_s);
        add_fraction();
        out.add("))"_s);
    }
    void add_conversation()
    {
        u32 depth = 0, max_depth = 1 + random_below(8);
        out.add("(conversation "_s);
        add_name();
        while (depth < max_depth && out.length < max_rule_size - 200)
        {
            add_line(++depth);
            out.add(depth % 2 ? "[reply "_s : "{answer "_s);
            add_sentence();
            out.add(" (mood . "_s);
            add_fraction();
            out.add(')');
        }
        for (; depth; depth--)
            out.add(depth % 2 ? ']' : '}');
        out.add(')');
    }
    void add_quest()
    {
        out.add("`(quest ,(pick-thief '"_s);
        add_name();
        out.add(") ,@(rewards "_s);
        add_count(random_below(100'000));
        out.add(") 'urgent "_s);
        add_sentence();
        out.add(')');
    }
    void add_rule(u32 number)
    {
        out.add("; "_s);
        add_count(number);
        out.add('\n');
        u32 kind = random_below(9);
        if (!kind)
            out.add("#| Cut from the game. #| Too \"grim\". |# |# #;"_s);
        if (kind < 3)
            add_npc();
        else if (kind < 5)
            add_gossip();
        else if (kind < 8)
            add_conversation();
        else
            add_quest();
        out.add('\n');
    }
};
written_text write_rule(u32 number)
{
    rule_writer w{.out = {}, .state = number};
    w.add_rule(number);
    fm_assert(w.out.length <= max_rule_size);
    return w.out;
}

bool is_same_subtree(const auto& tree_a, const item& a, const auto& tree_b, const item& b)
{
    if (a.kind != b.kind || a.position.line != b.position.line || a.position.column != b.position.column)
        return false;
    else if (a.has_name() || a.kind == item_kind::string)
        return tree_a.text_of(a) == tree_b.text_of(b);
    else if (a.kind == item_kind::list)
    {
        auto items_a = tree_a.items_of(a), items_b = tree_b.items_of(b);
        bool is_same = a.list.opener == b.list.opener && a.list.is_dotted == b.list.is_dotted && items_a.size() == items_b.size();
        for (usize i = 0; is_same && i < items_a.size(); i++)
            is_same = is_same_subtree(tree_a, items_a[i], tree_b, items_b[i]);
        return is_same;
    }
    else
        return is_same_item(a, b, 0);
}

// Returns true when every rule of a long text gives the same items as it does when read alone.
bool is_every_rule_read(u32 min_text_size)
{
    HeapArray<char[]> text{DefaultInit, min_text_size + max_rule_size};
    u32 text_size = 0, num_rules = 0;
    for (; text_size < min_text_size; num_rules++)
    {
        auto rule = write_rule(num_rules);
        Utility::copy(rule.view(), MutableStringView{text.get() + text_size, rule.length});
        text_size += u32(rule.length);
    }
    auto tree = read_text({text.get(), text_size});
    if (tree.has_error())
        return false;
    auto top_items = tree.items_of(tree.top);
    usize num_top_items = 0, num_items = 0;
    u32 line = 1;
    for (u32 i = 0; i < num_rules; i++)
    {
        auto rule = write_rule(i);
        auto rule_tree = read_text<max_rule_size>(rule.view(), {}, line);
        if (rule_tree.has_error())
            return false;
        for (const auto& x : rule_tree.items_of(rule_tree.top))
            if (num_top_items == top_items.size() || !is_same_subtree(rule_tree, x, tree, top_items[num_top_items++]))
                return false;
        num_items += rule_tree.num_items;
        for (char ch : rule.view())
            line += ch == '\n';
    }
    return num_top_items == top_items.size() && num_items == tree.items.size();
}

} // namespace

void test_lisp_reader()
{
    // Clang tries to evaluate constexpr calls in conditions and assignments while compiling, which took 19 s here.
    int num_valid = count_valid_texts<6>();
    bool is_same_twice = is_every_random_text_read_the_same_twice(40'000);
    bool is_spelling_read = is_every_spelling_read_as_the_name(100'000);
    bool is_name_found = is_every_name_found(20'000);
    bool is_character_decoded = is_every_character_decoded_again(1);
    bool is_byte_sequence_checked = is_every_byte_sequence_checked();
    bool is_hex_code_read = is_every_hex_code_read(7);
    bool is_sum_and_product_right = is_arithmetic_right(300'000);
    bool is_fraction_right = is_every_fraction_right(100'000);
    fm_assert(num_valid == 1 + 15 * 3 + 15 * 2 * 9 + 5 * 27);
    fm_assert(is_same_twice);
    fm_assert(is_spelling_read);
    fm_assert(is_name_found);
    fm_assert(is_character_decoded);
    fm_assert(is_byte_sequence_checked);
    fm_assert(is_hex_code_read);
    fm_assert(is_sum_and_product_right);
    fm_assert(is_fraction_right);
}

void test_lisp_heap_tree()
{
    fm_assert(is_same_tree<1>(""_s) && is_same_tree<9>("; nothing"_s) && is_same_tree<2>("  "_s));
    fm_assert(is_same_tree<1>("a"_s) && is_same_tree<9>("'a`b,c,@d"_s));
    fm_assert(is_same_tree<3>("'''"_s) && is_same_tree<7>("'`,,@,@"_s));
    fm_assert(is_every_short_text_same<5>());
    fm_assert(is_every_random_text_same(20'000));
    fm_assert(is_old_tree_kept());
    fm_assert(is_long_text_read());
    fm_assert(is_life_read());
}

void test_lisp_long_text()
{
    fm_assert(is_every_rule_read(is_valgrind() ? 64 << 10 : 32 << 20));
}

namespace {

#line 500
constexpr auto text_on_line_500 = read_literal(R"(
    (<- (acquainted $a $b)
        (acquainted $b $a])
)");
static_assert(has_message(text_on_line_500, __FILE__ ":502:26: expected ')' but found ']'; the '(' is at 502:9"_s));

} // namespace

} // namespace floormat::Test
