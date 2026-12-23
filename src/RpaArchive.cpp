#include "RpaArchive.h"

#include <array>
#include <cstring>
#include <string_view>
#include <unordered_map>

namespace {

constexpr size_t kMaxIndexSize = 16u << 20;  // compressed, and decompressed
constexpr size_t kMaxNodes = 2000000;        // values of the pickle; also limits its stack and its memo
constexpr size_t kMaxSegments = 1000000;
constexpr size_t kMaxNameSize = 4096;
// Files are not compressed: their total size cannot be much more than that of the archive, unless many entries
// share the same bytes to fill the disk.
constexpr std::uint64_t kMaxExpansion = 4;

// =================================================================================================
// zlib
// =================================================================================================

class Inflater {
public:
    Inflater(const std::string& in, size_t maxSize, std::string* out) : in_(in), max_(maxSize), out_(*out) {}

    bool Run() {
        if (in_.size() < 2) {
            return false;
        }
        const unsigned cmf = Byte(0);
        const unsigned flags = Byte(1);
        if ((cmf & 15) != 8 || (cmf >> 4) > 7 || (cmf * 256 + flags) % 31 != 0 || (flags & 0x20)) {
            return false;
        }
        pos_ = 2;
        bool last = false;
        while (!last) {
            last = Bits(1) != 0;
            const unsigned type = Bits(2);
            const bool ok = type == 0 ? Stored() : type == 1 ? Fixed() : type == 2 ? Dynamic() : false;
            if (!ok || bad_) {
                return false;
            }
        }
        // Adler-32, after the last whole byte used.
        if (in_.size() - pos_ < 4) {
            return false;
        }
        std::uint32_t expected = 0;
        for (int i = 0; i < 4; ++i) {
            expected = expected << 8 | Byte(pos_++);
        }
        std::uint32_t a = 1;
        std::uint32_t b = 0;
        for (const char c : out_) {
            a = (a + static_cast<unsigned char>(c)) % 65521;
            b = (b + a) % 65521;
        }
        return expected == (b << 16 | a);
    }

private:
    struct Codes {
        std::array<std::uint16_t, 16> count{};
        std::array<std::uint16_t, 288> symbol{};
    };

    unsigned Byte(size_t i) const { return static_cast<unsigned char>(in_[i]); }

    // At most 7 unused bits stay in the buffer: pos_ is always just after the last byte used.
    unsigned Bits(unsigned n) {
        while (bitCount_ < n) {
            if (pos_ >= in_.size()) {
                bad_ = true;
                return 0;
            }
            bits_ |= Byte(pos_++) << bitCount_;
            bitCount_ += 8;
        }
        const unsigned v = bits_ & ((1u << n) - 1);
        bits_ >>= n;
        bitCount_ -= n;
        return v;
    }

    // Canonical Huffman codes from their lengths. An incomplete set is only accepted with a single code.
    static bool Build(const std::uint8_t* lengths, size_t n, Codes* c) {
        *c = {};
        for (size_t i = 0; i < n; ++i) {
            ++c->count[lengths[i]];
        }
        const size_t used = n - c->count[0];
        c->count[0] = 0;
        int left = 1;
        std::array<std::uint16_t, 16> start{};
        for (size_t len = 1; len < 16; ++len) {
            left = left * 2 - c->count[len];
            if (left < 0) {
                return false;
            }
            start[len] = static_cast<std::uint16_t>(start[len - 1] + c->count[len - 1]);
        }
        for (size_t i = 0; i < n; ++i) {
            if (lengths[i]) {
                c->symbol[start[lengths[i]]++] = static_cast<std::uint16_t>(i);
            }
        }
        return left == 0 || used <= 1;
    }

    int Decode(const Codes& c) {
        int code = 0;
        int first = 0;
        int index = 0;
        for (size_t len = 1; len < 16; ++len) {
            code |= static_cast<int>(Bits(1));
            if (bad_) {
                return -1;
            }
            const int count = c.count[len];
            if (code - first < count) {
                return c.symbol[static_cast<size_t>(index + code - first)];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }

    bool Stored() {
        bits_ = 0;
        bitCount_ = 0;
        if (in_.size() - pos_ < 4) {
            return false;
        }
        const size_t n = Byte(pos_) | Byte(pos_ + 1) << 8;
        const size_t check = Byte(pos_ + 2) | Byte(pos_ + 3) << 8;
        pos_ += 4;
        if (n != (check ^ 0xFFFF) || in_.size() - pos_ < n || max_ - out_.size() < n) {
            return false;
        }
        out_.append(in_, pos_, n);
        pos_ += n;
        return true;
    }

    bool Fixed() {
        std::array<std::uint8_t, 288> lengths{};
        for (size_t i = 0; i < 288; ++i) {
            lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        }
        std::array<std::uint8_t, 32> distances{};
        distances.fill(5);
        Codes literal;
        Codes distance;
        return Build(lengths.data(), 288, &literal) && Build(distances.data(), 32, &distance) && Block(literal, distance);
    }

    bool Dynamic() {
        static constexpr std::uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        const size_t literals = Bits(5) + 257;
        const size_t distances = Bits(5) + 1;
        const size_t codes = Bits(4) + 4;
        if (bad_ || literals > 286 || distances > 30) {
            return false;
        }
        std::array<std::uint8_t, 320> lengths{};
        for (size_t i = 0; i < codes; ++i) {
            lengths[kOrder[i]] = static_cast<std::uint8_t>(Bits(3));
        }
        Codes meta;
        if (bad_ || !Build(lengths.data(), 19, &meta)) {
            return false;
        }
        lengths = {};
        const size_t total = literals + distances;
        for (size_t i = 0; i < total;) {
            const int symbol = Decode(meta);
            if (symbol < 0) {
                return false;
            }
            if (symbol < 16) {
                lengths[i++] = static_cast<std::uint8_t>(symbol);
                continue;
            }
            if (symbol == 16 && i == 0) {
                return false;
            }
            const std::uint8_t value = symbol == 16 ? lengths[i - 1] : std::uint8_t{0};
            const size_t repeat = symbol == 16 ? 3 + Bits(2) : symbol == 17 ? 3 + Bits(3) : 11 + Bits(7);
            if (bad_ || total - i < repeat) {
                return false;
            }
            for (size_t k = 0; k < repeat; ++k) {
                lengths[i++] = value;
            }
        }
        Codes literal;
        Codes distance;
        return lengths[256] != 0 && Build(lengths.data(), literals, &literal) &&
               Build(lengths.data() + literals, distances, &distance) && Block(literal, distance);
    }

    bool Block(const Codes& literal, const Codes& distance) {
        static constexpr std::uint16_t kLength[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr std::uint8_t kLengthBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                         2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr std::uint16_t kDistance[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                                        33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                                        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr std::uint8_t kDistanceBits[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                                           6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            const int symbol = Decode(literal);
            if (symbol < 0) {
                return false;
            }
            if (symbol == 256) {
                return true;
            }
            if (symbol < 256) {
                if (out_.size() >= max_) {
                    return false;
                }
                out_ += static_cast<char>(symbol);
                continue;
            }
            const size_t l = static_cast<size_t>(symbol) - 257;
            if (l >= 29) {
                return false;
            }
            const size_t length = kLength[l] + Bits(kLengthBits[l]);
            const int d = Decode(distance);
            if (d < 0 || d >= 30) {
                return false;
            }
            const size_t back = kDistance[d] + Bits(kDistanceBits[d]);
            if (bad_ || back > out_.size() || max_ - out_.size() < length) {
                return false;
            }
            for (size_t i = 0; i < length; ++i) {
                out_ += out_[out_.size() - back];  // may overlap what is being written
            }
        }
    }

    const std::string& in_;
    const size_t max_;
    std::string& out_;
    size_t pos_ = 0;
    unsigned bits_ = 0;
    unsigned bitCount_ = 0;
    bool bad_ = false;
};

// =================================================================================================
// Pickle
// =================================================================================================

void AppendUtf8(std::string* s, std::uint32_t c) {
    if (c < 0x80) {
        *s += static_cast<char>(c);
    } else if (c < 0x800) {
        *s += static_cast<char>(0xC0 | c >> 6);
        *s += static_cast<char>(0x80 | (c & 63));
    } else if (c < 0x10000) {
        *s += static_cast<char>(0xE0 | c >> 12);
        *s += static_cast<char>(0x80 | (c >> 6 & 63));
        *s += static_cast<char>(0x80 | (c & 63));
    } else {
        *s += static_cast<char>(0xF0 | c >> 18);
        *s += static_cast<char>(0x80 | (c >> 12 & 63));
        *s += static_cast<char>(0x80 | (c >> 6 & 63));
        *s += static_cast<char>(0x80 | (c & 63));
    }
}

bool ParseHex(std::string_view s, std::uint64_t* value) {
    if (s.empty() || s.size() > 16) {
        return false;
    }
    std::uint64_t v = 0;
    for (const char c : s) {
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) {
            return false;
        }
        v = v << 4 | static_cast<unsigned>(digit);
    }
    *value = v;
    return true;
}

// UTF-8 text whose characters are all below 256 -> one byte per character.
bool ToLatin1(std::string_view text, std::string* out) {
    out->clear();
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            *out += static_cast<char>(c);
        } else if ((c == 0xC2 || c == 0xC3) && i + 1 < text.size() && (static_cast<unsigned char>(text[i + 1]) & 0xC0) == 0x80) {
            *out += static_cast<char>((c & 3) << 6 | (static_cast<unsigned char>(text[++i]) & 63));
        } else {
            return false;
        }
    }
    return true;
}

// Values refer to each other by position and are never copied: neither sharing nor a cycle costs memory.
class Pickle {
public:
    using Ref = std::uint32_t;
    enum class Kind : std::uint8_t { None, Int, Bytes, Text, List, Tuple, Dict, BytesType, EncodeFunction };
    struct Node {
        Kind kind = Kind::None;
        std::int64_t number = 0;     // Int
        std::string_view text;       // Bytes, Text (UTF-8)
        std::vector<Ref> children;   // List, Tuple, Dict (key, value, key, value…)
    };

    explicit Pickle(std::string_view data) : data_(data) {}
    const Node& At(Ref r) const { return nodes_[r]; }
    // After a failure: it was refused because it names a function or creates an object, which plain data never does.
    bool RunsCode() const { return runsCode_; }

    // False: damaged, or something else than plain data.
    bool Load(Ref* root) {
        for (;;) {
            std::uint64_t op = 0;
            if (!Number(1, &op)) {
                return false;
            }
            if (op == '.') {
                if (stack_.size() != 1 || stack_[0] == kMark) {
                    return false;
                }
                *root = stack_[0];
                return true;
            }
            if (!Step(static_cast<unsigned char>(op)) || nodes_.size() > kMaxNodes || stack_.size() > kMaxNodes ||
                memo_.size() > kMaxNodes) {
                return false;
            }
        }
    }

private:
    static constexpr Ref kMark = 0xFFFFFFFF;

    bool Number(size_t bytes, std::uint64_t* v) {
        if (data_.size() - pos_ < bytes) {
            return false;
        }
        *v = 0;
        for (size_t i = 0; i < bytes; ++i) {
            *v |= static_cast<std::uint64_t>(static_cast<unsigned char>(data_[pos_++])) << (8 * i);
        }
        return true;
    }
    bool Line(std::string_view* line) {
        const size_t end = data_.find('\n', pos_);
        if (end == std::string_view::npos) {
            return false;
        }
        *line = data_.substr(pos_, end - pos_);
        pos_ = end + 1;
        return true;
    }
    static bool Decimal(std::string_view s, std::int64_t* v) {
        const bool negative = !s.empty() && s[0] == '-';
        s.remove_prefix(negative ? 1 : 0);
        if (s.empty() || s.size() > 18) {
            return false;
        }
        *v = 0;
        for (const char c : s) {
            if (c < '0' || c > '9') {
                return false;
            }
            *v = *v * 10 + (c - '0');
        }
        *v = negative ? -*v : *v;
        return true;
    }

    bool Push(Node n) {
        nodes_.push_back(std::move(n));
        stack_.push_back(static_cast<Ref>(nodes_.size() - 1));
        return true;
    }
    bool PushInt(std::int64_t v) { return Push({Kind::Int, v, {}, {}}); }
    bool PushOwned(Kind kind, std::string s) {
        owned_.push_back(std::make_unique<std::string>(std::move(s)));
        return Push({kind, 0, *owned_.back(), {}});
    }
    bool PushString(Kind kind, size_t sizeBytes) {
        std::uint64_t n = 0;
        if (!Number(sizeBytes, &n) || data_.size() - pos_ < n) {
            return false;
        }
        const auto text = data_.substr(pos_, static_cast<size_t>(n));
        pos_ += static_cast<size_t>(n);
        return Push({kind, 0, text, {}});
    }
    bool PushLong(size_t sizeBytes) {
        std::uint64_t n = 0;
        std::uint64_t v = 0;
        if (!Number(sizeBytes, &n) || n > 8 || !Number(static_cast<size_t>(n), &v)) {
            return false;
        }
        if (n > 0 && n < 8 && (v >> (8 * n - 1) & 1)) {
            v |= ~0ull << (8 * n);  // negative
        }
        return PushInt(static_cast<std::int64_t>(v));
    }

    // Last n values of the stack, removed from it.
    bool Pop(size_t n, std::vector<Ref>* out) {
        if (stack_.size() < n || std::find(stack_.end() - static_cast<std::ptrdiff_t>(n), stack_.end(), kMark) != stack_.end()) {
            return false;
        }
        out->assign(stack_.end() - static_cast<std::ptrdiff_t>(n), stack_.end());
        stack_.resize(stack_.size() - n);
        return true;
    }
    // Values above the last mark, removed with it.
    bool PopToMark(std::vector<Ref>* out) {
        size_t i = stack_.size();
        while (i > 0 && stack_[i - 1] != kMark) {
            --i;
        }
        if (i == 0) {
            return false;
        }
        out->assign(stack_.begin() + static_cast<std::ptrdiff_t>(i), stack_.end());
        stack_.resize(i - 1);
        return true;
    }
    bool PushContainer(Kind kind, std::vector<Ref> children) {
        return (kind != Kind::Dict || children.size() % 2 == 0) && Push({kind, 0, {}, std::move(children)});
    }
    // Adds values to the container at the top of the stack.
    bool Extend(Kind kind, const std::vector<Ref>& values) {
        if (stack_.empty() || stack_.back() == kMark || nodes_[stack_.back()].kind != kind ||
            (kind == Kind::Dict && values.size() % 2 != 0)) {
            return false;
        }
        auto& children = nodes_[stack_.back()].children;
        children.insert(children.end(), values.begin(), values.end());
        return true;
    }

    bool Store(std::uint64_t key) {
        if (stack_.empty() || stack_.back() == kMark) {
            return false;
        }
        memo_[key] = stack_.back();
        return true;
    }
    bool Fetch(std::uint64_t key) {
        const auto it = memo_.find(key);
        if (it == memo_.end()) {
            return false;
        }
        stack_.push_back(it->second);
        return true;
    }

    // 'text' with the escapes that Python's repr() writes.
    bool QuotedString() {
        std::string_view s;
        if (!Line(&s) || s.size() < 2 || (s[0] != '\'' && s[0] != '"') || s.back() != s[0]) {
            return false;
        }
        s = s.substr(1, s.size() - 2);
        std::string out;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] != '\\') {
                out += s[i];
                continue;
            }
            if (++i >= s.size()) {
                return false;
            }
            std::uint64_t v = 0;
            switch (s[i]) {
            case '\\':
            case '\'':
            case '"':
                out += s[i];
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'x':
                if (s.size() - i < 3 || !ParseHex(s.substr(i + 1, 2), &v)) {
                    return false;
                }
                out += static_cast<char>(v);
                i += 2;
                break;
            default:
                return false;
            }
        }
        return PushOwned(Kind::Bytes, std::move(out));
    }
    // Python's "raw-unicode-escape": Latin-1 with \uXXXX and \UXXXXXXXX.
    bool EscapedText() {
        std::string_view s;
        if (!Line(&s)) {
            return false;
        }
        std::string out;
        std::uint32_t high = 0;  // first half of a surrogate pair
        for (size_t i = 0; i < s.size(); ++i) {
            std::uint64_t c = static_cast<unsigned char>(s[i]);
            if (c == '\\' && i + 1 < s.size() && (s[i + 1] == 'u' || s[i + 1] == 'U')) {
                const size_t digits = s[i + 1] == 'u' ? 4 : 8;
                if (s.size() - i - 2 < digits || !ParseHex(s.substr(i + 2, digits), &c) || c > 0x10FFFF) {
                    return false;
                }
                i += 1 + digits;
            }
            const auto code = static_cast<std::uint32_t>(c);
            if (high) {
                if (code < 0xDC00 || code > 0xDFFF) {
                    return false;
                }
                AppendUtf8(&out, 0x10000 + ((high - 0xD800) << 10) + (code - 0xDC00));
                high = 0;
            } else if (code >= 0xD800 && code <= 0xDBFF) {
                high = code;
            } else {
                AppendUtf8(&out, code);
            }
        }
        return high == 0 && PushOwned(Kind::Text, std::move(out));
    }

    // Before protocol 3, Python 3 writes b"" as bytes() and other bytes as _codecs.encode(text, "latin1").
    // These two forms are recognized as data. Any other name is refused, and nothing is called.
    bool KnownName() {
        std::string_view module;
        std::string_view name;
        return Line(&module) && Line(&name) && KnownName(module, name);
    }
    bool KnownNameOnStack() {
        std::vector<Ref> v;
        if (!Pop(2, &v)) {
            return false;
        }
        if (nodes_[v[0]].kind != Kind::Text || nodes_[v[1]].kind != Kind::Text) {
            return CodeRefused();
        }
        return KnownName(nodes_[v[0]].text, nodes_[v[1]].text);
    }
    bool KnownName(std::string_view module, std::string_view name) {
        if ((module == "__builtin__" || module == "builtins") && name == "bytes") {
            return Push({Kind::BytesType, 0, {}, {}});
        }
        if (module == "_codecs" && name == "encode") {
            return Push({Kind::EncodeFunction, 0, {}, {}});
        }
        return CodeRefused();
    }
    bool CodeRefused() {
        runsCode_ = true;
        return false;
    }
    bool KnownCall() {
        std::vector<Ref> v;
        if (!Pop(2, &v) || nodes_[v[1]].kind != Kind::Tuple) {
            return false;
        }
        const Kind function = nodes_[v[0]].kind;
        const auto& args = nodes_[v[1]].children;
        if (function == Kind::BytesType && args.empty()) {
            return Push({Kind::Bytes, 0, {}, {}});
        }
        if (function != Kind::EncodeFunction || args.size() != 2 || nodes_[args[0]].kind != Kind::Text ||
            nodes_[args[1]].kind != Kind::Text || nodes_[args[1]].text != "latin1") {
            return false;
        }
        std::string bytes;
        ownedByCalls_ += nodes_[args[0]].text.size();  // the same text can be used many times
        return ownedByCalls_ <= kMaxIndexSize && ToLatin1(nodes_[args[0]].text, &bytes) &&
               PushOwned(Kind::Bytes, std::move(bytes));
    }

    bool Step(unsigned char op) {
        std::uint64_t n = 0;
        std::int64_t i = 0;
        std::string_view line;
        std::vector<Ref> v;
        switch (op) {
        case 0x80:  // PROTO
            return Number(1, &n) && n <= 5;
        case 0x95:  // FRAME: only a hint for reading
            return Number(8, &n);
        case '(':
            stack_.push_back(kMark);
            return true;
        case 'N':
            return Push({});
        // Integers
        case 'I':
            return Line(&line) && Decimal(line, &i) && PushInt(i);
        case 'L':
            if (!Line(&line)) {
                return false;
            }
            if (!line.empty() && line.back() == 'L') {
                line.remove_suffix(1);
            }
            return Decimal(line, &i) && PushInt(i);
        case 'J':
            return Number(4, &n) && PushInt(static_cast<std::int32_t>(static_cast<std::uint32_t>(n)));
        case 'K':
            return Number(1, &n) && PushInt(static_cast<std::int64_t>(n));
        case 'M':
            return Number(2, &n) && PushInt(static_cast<std::int64_t>(n));
        case 0x8a:
            return PushLong(1);
        case 0x8b:
            return PushLong(4);
        // Strings
        case 'S':
            return QuotedString();
        case 'V':
            return EscapedText();
        case 'U':
        case 'C':
            return PushString(Kind::Bytes, 1);
        case 'T':
        case 'B':
            return PushString(Kind::Bytes, 4);
        case 0x8e:
            return PushString(Kind::Bytes, 8);
        case 0x8c:
            return PushString(Kind::Text, 1);
        case 'X':
            return PushString(Kind::Text, 4);
        case 0x8d:
            return PushString(Kind::Text, 8);
        // Containers
        case '}':
            return PushContainer(Kind::Dict, {});
        case ']':
            return PushContainer(Kind::List, {});
        case ')':
            return PushContainer(Kind::Tuple, {});
        case 'd':
            return PopToMark(&v) && PushContainer(Kind::Dict, std::move(v));
        case 'l':
            return PopToMark(&v) && PushContainer(Kind::List, std::move(v));
        case 't':
            return PopToMark(&v) && PushContainer(Kind::Tuple, std::move(v));
        case 0x85:
        case 0x86:
        case 0x87:
            return Pop(static_cast<size_t>(op - 0x84), &v) && PushContainer(Kind::Tuple, std::move(v));
        case 'a':
            return Pop(1, &v) && Extend(Kind::List, v);
        case 'e':
            return PopToMark(&v) && Extend(Kind::List, v);
        case 's':
            return Pop(2, &v) && Extend(Kind::Dict, v);
        case 'u':
            return PopToMark(&v) && Extend(Kind::Dict, v);
        // Memo
        case 'p':
            return Line(&line) && Decimal(line, &i) && i >= 0 && Store(static_cast<std::uint64_t>(i));
        case 'q':
            return Number(1, &n) && Store(n);
        case 'r':
            return Number(4, &n) && Store(n);
        case 0x94:
            return Store(memo_.size());
        case 'g':
            return Line(&line) && Decimal(line, &i) && i >= 0 && Fetch(static_cast<std::uint64_t>(i));
        case 'h':
            return Number(1, &n) && Fetch(n);
        case 'j':
            return Number(4, &n) && Fetch(n);
        // Bytes of Python 3 in an old protocol
        case 'c':
            return KnownName();
        case 0x93:  // same as 'c', with the two names on the stack
            return KnownNameOnStack();
        case 'R':
            return KnownCall();
        // Objects, and functions designated in other ways
        case 'i':   // INST
        case 'o':   // OBJ
        case 'b':   // BUILD
        case 'P':   // PERSID
        case 'Q':   // BINPERSID
        case 0x81:  // NEWOBJ
        case 0x92:  // NEWOBJ_EX
        case 0x82:  // EXT1
        case 0x83:  // EXT2
        case 0x84:  // EXT4
            return CodeRefused();
        default:
            return false;
        }
    }

    const std::string_view data_;
    size_t pos_ = 0;
    std::vector<Node> nodes_;
    std::vector<Ref> stack_;
    std::unordered_map<std::uint64_t, Ref> memo_;
    std::vector<std::unique_ptr<std::string>> owned_;  // decoded strings
    size_t ownedByCalls_ = 0;
    bool runsCode_ = false;
};

// =================================================================================================
// Index
// =================================================================================================

// {name: [(offset, length) or (offset, length, prefix), …], …}
bool Interpret(const Pickle& pickle, Pickle::Ref root, std::uint64_t key, std::uint64_t fileSize, std::vector<RpaEntry>* entries) {
    using Kind = Pickle::Kind;
    const auto& dict = pickle.At(root);
    if (dict.kind != Kind::Dict) {
        return false;
    }
    std::unordered_map<std::string_view, size_t> known;
    std::unordered_map<Pickle::Ref, std::shared_ptr<const std::string>> prefixes;  // often the same one everywhere
    size_t segments = 0;
    size_t prefixBytes = 0;
    std::uint64_t total = 0;
    const std::uint64_t maxTotal = std::min<std::uint64_t>(fileSize, 1ull << 60) * kMaxExpansion + kMaxIndexSize;
    for (size_t i = 0; i + 1 < dict.children.size(); i += 2) {
        const auto& name = pickle.At(dict.children[i]);
        const auto& list = pickle.At(dict.children[i + 1]);
        if ((name.kind != Kind::Text && name.kind != Kind::Bytes) || name.text.size() > kMaxNameSize ||
            (list.kind != Kind::List && list.kind != Kind::Tuple)) {
            return false;
        }
        segments += 1 + list.children.size();
        if (segments > kMaxSegments) {
            return false;
        }
        RpaEntry entry;
        for (const Pickle::Ref r : list.children) {
            const auto& t = pickle.At(r);
            if ((t.kind != Kind::Tuple && t.kind != Kind::List) || t.children.size() < 2 || t.children.size() > 3) {
                return false;
            }
            const auto& offset = pickle.At(t.children[0]);
            const auto& length = pickle.At(t.children[1]);
            if (offset.kind != Kind::Int || length.kind != Kind::Int) {
                return false;
            }
            RpaSegment s;
            s.offset = static_cast<std::uint64_t>(offset.number) ^ key;
            s.length = static_cast<std::uint64_t>(length.number) ^ key;
            if (s.offset > fileSize || s.length > fileSize - s.offset) {
                return false;
            }
            entry.size += s.length;
            if (t.children.size() == 3) {
                const auto& prefix = pickle.At(t.children[2]);
                if (prefix.kind != Kind::Bytes && prefix.kind != Kind::Text && prefix.kind != Kind::None) {
                    return false;
                }
                if (!prefix.text.empty()) {
                    auto& shared = prefixes[t.children[2]];
                    if (!shared) {
                        std::string bytes(prefix.text);
                        prefixBytes += bytes.size();
                        if (prefixBytes > kMaxIndexSize || (prefix.kind == Kind::Text && !ToLatin1(prefix.text, &bytes))) {
                            return false;
                        }
                        shared = std::make_shared<const std::string>(std::move(bytes));
                    }
                    s.prefix = shared;
                    entry.size += shared->size();
                }
            }
            if (entry.size > maxTotal) {
                return false;
            }
            entry.segments.push_back(std::move(s));
        }
        total += entry.size;
        if (total > maxTotal) {
            return false;
        }
        // Same key twice: the last value wins, as in Python.
        const auto [it, added] = known.emplace(name.text, entries->size());
        if (added) {
            entry.name = name.text;
            entries->push_back(std::move(entry));
        } else {
            entry.name = std::move((*entries)[it->second].name);
            (*entries)[it->second] = std::move(entry);
        }
    }
    return true;
}

}  // namespace

bool InflateZlib(const std::string& in, size_t maxSize, std::string* out) {
    out->clear();
    return Inflater(in, maxSize, out).Run();
}

bool ReadFileAt(HANDLE file, std::uint64_t offset, void* data, DWORD size) {
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(file, position, nullptr, FILE_BEGIN)) {
        return false;
    }
    DWORD done = 0;
    while (done < size) {
        DWORD n = 0;
        if (!ReadFile(file, static_cast<char*>(data) + done, size - done, &n, nullptr)) {
            return false;
        }
        if (n == 0) {
            SetLastError(ERROR_HANDLE_EOF);
            return false;
        }
        done += n;
    }
    return true;
}

RpaType IdentifyRpa(HANDLE file, bool hasIndexFile) {
    char head[17]{};
    DWORD size = 0;
    LARGE_INTEGER start{};
    if (SetFilePointerEx(file, start, nullptr, FILE_BEGIN)) {
        ReadFile(file, head, 16, &size, nullptr);
    }
    // Signature: letters, "-", a digit, then letters, digits, "-" and ".". Only these characters are ever displayed.
    auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    size_t n = 0;
    while (letter(head[n])) {
        ++n;
    }
    if (n >= 2 && n <= 5 && head[n] == '-' && digit(head[n + 1])) {
        while (n < size && (letter(head[n]) || digit(head[n]) || head[n] == '-' || head[n] == '.')) {
            ++n;
        }
        if (n < size && (head[n] == ' ' || head[n] == '\r' || head[n] == '\n' || head[n] == '\0')) {
            const std::string name(head, n);
            return {std::wstring(name.begin(), name.end()), (name == "RPA-2.0" || name == "RPA-3.0") && head[n] == ' '};
        }
    }
    if (hasIndexFile) {
        return {L"RPA-1.0", false};  // no header: the index is in that other file
    }
    return {L"?", false};
}

bool ReadRpaIndex(HANDLE file, std::vector<RpaEntry>* entries, DWORD* error, bool* runsCode) {
    entries->clear();
    *error = 0;
    *runsCode = false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        *error = GetLastError();
        return false;
    }
    const auto fileSize = static_cast<std::uint64_t>(size.QuadPart);
    // "RPA-2.0 <offset, 16 digits>" or "RPA-3.0 <offset, 16 digits> <key, 8 digits>", in hexadecimal.
    char head[33]{};
    const DWORD headSize = static_cast<DWORD>(std::min<std::uint64_t>(sizeof(head), fileSize));
    if (headSize < 24) {
        return false;
    }
    if (!ReadFileAt(file, 0, head, headSize)) {
        *error = GetLastError();
        return false;
    }
    const std::string_view line(head, headSize);
    std::uint64_t offset = 0;
    std::uint64_t key = 0;
    if (!ParseHex(line.substr(8, 16), &offset) || offset >= fileSize) {
        return false;
    }
    if (line.starts_with("RPA-3.0 ")) {
        if (headSize < 33 || line[24] != ' ' || !ParseHex(line.substr(25, 8), &key)) {
            return false;
        }
    } else if (!line.starts_with("RPA-2.0 ")) {
        return false;
    }
    std::string packed(static_cast<size_t>(std::min<std::uint64_t>(fileSize - offset, kMaxIndexSize)), '\0');
    if (!ReadFileAt(file, offset, packed.data(), static_cast<DWORD>(packed.size()))) {
        *error = GetLastError();
        return false;
    }
    std::string index;
    if (!InflateZlib(packed, kMaxIndexSize, &index)) {
        return false;
    }
    Pickle pickle(index);
    Pickle::Ref root = 0;
    if (!pickle.Load(&root)) {
        *runsCode = pickle.RunsCode();
        return false;
    }
    return Interpret(pickle, root, key, fileSize, entries);
}
