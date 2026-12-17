#include "texts.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <regex>
#include <set>
#include <utility>

namespace fs = std::filesystem;

namespace oceancrab {

std::string utf8_from_utf16(const std::string &bytes) {
    std::string out;
    out.reserve(bytes.size() / 2u);
    std::size_t at = bytes.size() >= 2u && static_cast<unsigned char>(bytes[0]) == 0xFFu && static_cast<unsigned char>(bytes[1]) == 0xFEu ? 2u : 0u;
    const auto unit = [&](std::size_t i) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i]) | static_cast<unsigned char>(bytes[i + 1u]) << 8);
    };
    for (; at + 1u < bytes.size(); at += 2u) {
        std::uint32_t c = unit(at);
        if (c >= 0xD800u && c < 0xDC00u && at + 3u < bytes.size()) {
            const std::uint32_t low = unit(at + 2u);
            if (low >= 0xDC00u && low < 0xE000u) {
                c = 0x10000u + ((c - 0xD800u) << 10) + (low - 0xDC00u);
                at += 2u;
            }
        }
        if (c < 0x80u) {
            out += static_cast<char>(c);
        } else if (c < 0x800u) {
            out += static_cast<char>(0xC0u | c >> 6);
            out += static_cast<char>(0x80u | (c & 0x3Fu));
        } else if (c < 0x10000u) {
            out += static_cast<char>(0xE0u | c >> 12);
            out += static_cast<char>(0x80u | (c >> 6 & 0x3Fu));
            out += static_cast<char>(0x80u | (c & 0x3Fu));
        } else {
            out += static_cast<char>(0xF0u | c >> 18);
            out += static_cast<char>(0x80u | (c >> 12 & 0x3Fu));
            out += static_cast<char>(0x80u | (c >> 6 & 0x3Fu));
            out += static_cast<char>(0x80u | (c & 0x3Fu));
        }
    }
    return out;
}

std::vector<std::pair<std::string, std::string>> parse_str(const std::string &bytes) {
    std::vector<std::pair<std::string, std::string>> lines;
    const std::string text = utf8_from_utf16(bytes);
    std::size_t at = 0u;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1u;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 2u || line[0] != '@') continue;
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) lines.emplace_back(line.substr(1u), std::string{});
        else lines.emplace_back(line.substr(1u, tab - 1u), line.substr(tab + 1u));
    }
    return lines;
}

std::string voice_key(std::string name) {
    for (char &c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const std::regex suffix("_(LINE|LN|L)_?0*([0-9]+)$");
    return std::regex_replace(name, suffix, "_L$2");
}

// ---- Lua 5.1

namespace {

struct LuaConstant {
    int type{};  // 0 nil, 1 boolean, 3 number, 4 string
    double number{};
    std::string text;
};

struct LuaFunction {
    int params{}, upvalues{};
    bool vararg{};
    std::vector<std::uint32_t> code;
    std::vector<LuaConstant> constants;
    std::vector<LuaFunction> children;
};

struct LuaReader {
    const std::string &bytes;
    std::size_t at = 12u;
    bool ok = true;
    std::uint32_t byte() {
        if (at >= bytes.size()) return ok = false, 0u;
        return static_cast<unsigned char>(bytes[at++]);
    }
    std::uint32_t word() {
        if (at + 4u > bytes.size()) return ok = false, 0u;
        std::uint32_t v;
        std::memcpy(&v, bytes.data() + at, 4u);
        at += 4u;
        return v;
    }
    double number() {
        if (at + 8u > bytes.size()) return ok = false, 0.0;
        double v;
        std::memcpy(&v, bytes.data() + at, 8u);
        at += 8u;
        return v;
    }
    std::string string() {
        const std::uint32_t size = word();
        if (size == 0u || !ok) return {};
        if (size > bytes.size() - at) return ok = false, std::string{};
        std::string s = bytes.substr(at, size - 1u);  // without its NUL
        at += size;
        return s;
    }
    bool function(LuaFunction &f, int depth) {
        if (depth > 64) return ok = false;
        string();  // source (stripped)
        word();
        word();
        f.upvalues = static_cast<int>(byte());
        f.params = static_cast<int>(byte());
        f.vararg = byte() != 0u;
        byte();  // max stack
        const std::uint32_t code = word();
        if (!ok || code > (bytes.size() - at) / 4u) return ok = false;
        for (std::uint32_t i = 0u; i < code; ++i) f.code.push_back(word());
        const std::uint32_t constants = word();
        if (!ok || constants > bytes.size() - at) return ok = false;
        for (std::uint32_t i = 0u; i < constants && ok; ++i) {
            LuaConstant k;
            k.type = static_cast<int>(byte());
            if (k.type == 1) k.number = byte();
            else if (k.type == 3) k.number = number();
            else if (k.type == 4) k.text = string();
            else if (k.type != 0) ok = false;
            f.constants.push_back(std::move(k));
        }
        const std::uint32_t children = word();
        if (!ok || children > bytes.size() - at) return ok = false;
        for (std::uint32_t i = 0u; i < children && ok; ++i) function(f.children.emplace_back(), depth + 1);
        const std::uint32_t lines = word();  // debug: lines, locals, upvalue names (usually stripped)
        if (!ok || lines > (bytes.size() - at) / 4u) return ok = false;
        at += lines * 4u;
        const std::uint32_t locals = word();
        for (std::uint32_t i = 0u; i < locals && ok; ++i) {
            string();
            word();
            word();
        }
        const std::uint32_t names = word();
        for (std::uint32_t i = 0u; i < names && ok; ++i) string();
        return ok;
    }
};

const char *const kOpNames[] = {"MOVE",     "LOADK",  "LOADBOOL", "LOADNIL",  "GETUPVAL", "GETGLOBAL", "GETTABLE", "SETGLOBAL",
                                "SETUPVAL", "SETTABLE", "NEWTABLE", "SELF",   "ADD",      "SUB",       "MUL",      "DIV",
                                "MOD",      "POW",    "UNM",      "NOT",      "LEN",      "CONCAT",    "JMP",      "EQ",
                                "LT",       "LE",     "TEST",     "TESTSET",  "CALL",     "TAILCALL",  "RETURN",   "FORLOOP",
                                "FORPREP",  "TFORLOOP", "SETLIST", "CLOSE",   "CLOSURE",  "VARARG"};

std::string quoted(const std::string &text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c == '"' || c == '\\') out += '\\', out += c;
        else out += c;
    }
    return out + "\"";
}

std::string constant(const LuaFunction &f, unsigned index) {
    if (index >= f.constants.size()) return "K" + std::to_string(index);
    const LuaConstant &k = f.constants[index];
    if (k.type == 0) return "nil";
    if (k.type == 1) return k.number != 0.0 ? "true" : "false";
    if (k.type == 3) {
        char text[40];
        std::snprintf(text, sizeof text, "%.14g", k.number);
        return text;
    }
    return quoted(k.text);
}

// A field or global name as written in Lua: bare when it can be.
std::string name_of(const LuaFunction &f, unsigned index) {
    if (index < f.constants.size() && f.constants[index].type == 4) {
        const std::string &t = f.constants[index].text;
        if (!t.empty() && (std::isalpha(static_cast<unsigned char>(t[0])) || t[0] == '_') &&
            std::all_of(t.begin(), t.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }))
            return t;
    }
    return "[" + constant(f, index) + "]";
}

std::string reg(unsigned r) { return "r" + std::to_string(r); }
std::string rk(const LuaFunction &f, unsigned x) { return (x & 0x100u) != 0u ? constant(f, x & 0xFFu) : reg(x); }
std::string range(unsigned from, unsigned count) {  // registers from..from+count-1
    std::string out;
    for (unsigned i = 0u; i < count; ++i) out += (i ? ", " : "") + reg(from + i);
    return out;
}

// The name a closure is stored under (a global or a field) right after CLOSURE.
std::string closure_name(const LuaFunction &f, std::size_t pc) {
    const std::uint32_t closure = f.code[pc];
    const unsigned a = closure >> 6 & 0xFFu, bx = closure >> 14;
    std::size_t next = pc + 1u + (bx < f.children.size() ? static_cast<std::size_t>(f.children[bx].upvalues) : 0u);
    for (std::size_t i = next; i < f.code.size() && i < next + 2u; ++i) {
        const std::uint32_t in = f.code[i];
        const unsigned op = in & 0x3Fu, ia = in >> 6 & 0xFFu, b = in >> 23 & 0x1FFu, c = in >> 14 & 0x1FFu;
        if (op == 7u && ia == a) return name_of(f, in >> 14);
        if (op == 9u && c == a && (b & 0x100u) != 0u) return name_of(f, b & 0xFFu);
    }
    return {};
}

void list(const LuaFunction &f, const std::string &name, Script &script, std::set<std::string> &strings) {
    ++script.functions;
    std::string &out = script.listing;
    out += "function " + name + "(";
    for (int i = 0; i < f.params; ++i) out += (i ? ", " : "") + reg(static_cast<unsigned>(i));
    if (f.vararg) out += f.params ? ", ..." : "...";
    out += ")\n";
    for (const LuaConstant &k : f.constants)
        if (k.type == 4) strings.insert(k.text);
    std::vector<std::string> child_names(f.children.size());
    std::string wav;  // the last "X.wav" loaded, waiting for its text
    for (std::size_t pc = 0u; pc < f.code.size(); ++pc) {
        const std::uint32_t in = f.code[pc];
        const unsigned op = in & 0x3Fu, a = in >> 6 & 0xFFu, c = in >> 14 & 0x1FFu, b = in >> 23 & 0x1FFu, bx = in >> 14;
        const int sbx = static_cast<int>(bx) - 131071;
        const std::string target = "[" + std::to_string(static_cast<long>(pc) + 2 + sbx) + "]";
        std::string text;
        switch (op) {
        case 0: text = reg(a) + " = " + reg(b); break;
        case 1: text = reg(a) + " = " + constant(f, bx); break;
        case 2: text = reg(a) + " = " + (b ? "true" : "false") + (c ? "; skip next" : ""); break;
        case 3: text = range(a, b - a + 1u) + " = nil"; break;
        case 4: text = reg(a) + " = upvalue" + std::to_string(b); break;
        case 5: text = reg(a) + " = " + name_of(f, bx); break;
        case 6: text = reg(a) + " = " + reg(b) + ((c & 0x100u) && (c & 0xFFu) < f.constants.size() && f.constants[c & 0xFFu].type == 4 && name_of(f, c & 0xFFu)[0] != '[' ? "." + name_of(f, c & 0xFFu) : "[" + rk(f, c) + "]"); break;
        case 7: text = name_of(f, bx) + " = " + reg(a); break;
        case 8: text = "upvalue" + std::to_string(b) + " = " + reg(a); break;
        case 9: text = reg(a) + ((b & 0x100u) && name_of(f, b & 0xFFu)[0] != '[' ? "." + name_of(f, b & 0xFFu) : "[" + rk(f, b) + "]") + " = " + rk(f, c); break;
        case 10: text = reg(a) + " = {}"; break;
        case 11: text = reg(a + 1u) + " = " + reg(b) + "; " + reg(a) + " = " + reg(b) + ":" + ((c & 0x100u) ? name_of(f, c & 0xFFu) : "[" + rk(f, c) + "]"); break;
        case 12: case 13: case 14: case 15: case 16: case 17: {
            static const char *const ops[] = {" + ", " - ", " * ", " / ", " % ", " ^ "};
            text = reg(a) + " = " + rk(f, b) + ops[op - 12u] + rk(f, c);
            break;
        }
        case 18: text = reg(a) + " = -" + reg(b); break;
        case 19: text = reg(a) + " = not " + reg(b); break;
        case 20: text = reg(a) + " = #" + reg(b); break;
        case 21:
            text = reg(a) + " = ";
            for (unsigned r = b; r <= c; ++r) text += (r > b ? " .. " : "") + reg(r);
            break;
        case 22: text = "goto " + target; break;
        case 23: case 24: case 25: {
            static const char *const ops[] = {" == ", " < ", " <= "};
            text = std::string("if ") + (a ? "not (" : "(") + rk(f, b) + ops[op - 23u] + rk(f, c) + ") then skip next";
            break;
        }
        case 26: text = std::string("if ") + (c ? "not " : "") + reg(a) + " then skip next"; break;
        case 27: text = std::string("if ") + (c ? "not " : "") + reg(b) + " then skip next else " + reg(a) + " = " + reg(b); break;
        case 28: case 29: {
            const std::string args = b == 0u ? reg(a + 1u) + "..." : range(a + 1u, b - 1u);
            const std::string call = reg(a) + "(" + args + ")";
            if (op == 29u) text = "return " + call;
            else if (c == 1u) text = call;
            else if (c == 0u) text = reg(a) + "... = " + call;
            else text = range(a, c - 1u) + " = " + call;
            break;
        }
        case 30: text = b == 1u ? "return" : b == 0u ? "return " + reg(a) + "..." : "return " + range(a, b - 1u); break;
        case 31: text = reg(a) + " += " + reg(a + 2u) + "; if " + reg(a) + " <= " + reg(a + 1u) + " then " + reg(a + 3u) + " = " + reg(a) + "; goto " + target; break;
        case 32: text = reg(a) + " -= " + reg(a + 2u) + "; goto " + target; break;
        case 33: text = range(a + 3u, c) + " = " + reg(a) + "(" + reg(a + 1u) + ", " + reg(a + 2u) + "); if " + reg(a + 3u) + " ~= nil then " + reg(a + 2u) + " = " + reg(a + 3u) + " else skip next"; break;
        case 34: text = reg(a) + "[...] = " + (b == 0u ? reg(a + 1u) + "..." : range(a + 1u, b)); break;
        case 35: text = "close upvalues from " + reg(a); break;
        case 36: {
            std::string child = closure_name(f, pc);
            if (bx < child_names.size()) child_names[bx] = child;
            text = reg(a) + " = function " + (child.empty() ? "#" + std::to_string(bx) : child);
            break;
        }
        case 37: text = (b == 0u ? reg(a) + "..." : range(a, b - 1u)) + " = ..."; break;
        default: text = "?"; break;
        }
        if (op == 1u && bx < f.constants.size() && f.constants[bx].type == 4) {
            std::string k = f.constants[bx].text;
            for (char &ch : k) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (k.size() > 4u && k.ends_with(".wav")) wav = f.constants[bx].text.substr(0u, k.size() - 4u);
            else if (!wav.empty() && k.find('_') != std::string::npos) script.voices.emplace_back(std::exchange(wav, {}), k);
        }
        char head[40];
        std::snprintf(head, sizeof head, "  [%zu] %-9s ", pc + 1u, op < 38u ? kOpNames[op] : "?");
        out += head + text + "\n";
        ++script.instructions;
    }
    out += "end\n\n";
    for (std::size_t i = 0u; i < f.children.size(); ++i)
        list(f.children[i], child_names[i].empty() ? name + "#" + std::to_string(i) : child_names[i], script, strings);
}

}  // namespace

bool disassemble_lua(const std::string &chunk, Script &script) {
    if (chunk.size() < 12u || chunk.compare(0u, 5u, "\x1bLuaQ") != 0 || chunk[6] != 1 || chunk[7] != 4 || chunk[8] != 4 ||
        chunk[9] != 4 || chunk[10] != 8)
        return false;
    LuaReader reader{chunk};
    LuaFunction main;
    if (!reader.function(main, 0)) return false;
    std::set<std::string> strings;
    script.listing = "-- " + script.name + ": compiled Lua 5.1 without names or line numbers, as a listing.\n"
                     "-- rN are the function's registers (its locals and temporaries); \"skip next\" jumps over the next line.\n\n";
    list(main, "main", script, strings);
    script.strings.assign(strings.begin(), strings.end());
    return true;
}

TextLibrary::TextLibrary(fs::path pkg_folder) : folder_(std::move(pkg_folder)) {
    thread_ = std::thread([this] { scan(); });
}
TextLibrary::~TextLibrary() {
    if (thread_.joinable()) thread_.join();
}

void TextLibrary::scan() {
    // file name -> key -> line
    std::vector<std::string> order;
    std::map<std::string, std::pair<std::vector<std::string>, std::map<std::string, TextLine>>> found;
    for (std::size_t language = 0u; language < kTextLanguages.size(); ++language) {
        const std::string suffix = std::string("_") + kTextLanguages[language] + ".str";
        for (const DiscFile &file : package_table(folder_ / (std::string("strdb_") + kTextLanguages[language] + ".pkg"))) {
            std::string name = file.name;
            for (char &c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (!name.ends_with(suffix)) continue;
            name.resize(name.size() - suffix.size());
            const std::optional<std::string> bytes = read_disc_file(file);
            if (!bytes) continue;
            auto &[keys, lines] = found[name];
            if (std::find(order.begin(), order.end(), name) == order.end()) order.push_back(name);
            for (auto &[key, text] : parse_str(*bytes)) {
                auto [line, added] = lines.try_emplace(key);
                if (added) {
                    line->second.key = key;
                    keys.push_back(key);
                }
                line->second.text[language] = std::move(text);
            }
        }
    }
    for (const std::string &name : order) {
        auto &[keys, lines] = found[name];
        if (keys.empty()) continue;
        TextFile file{name, {}};
        for (const std::string &key : keys) file.lines.push_back(std::move(lines[key]));
        files_.push_back(std::move(file));
    }
    for (const DiscFile &file : package_table(folder_ / "scripts.pkg")) {
        const std::optional<std::string> bytes = read_disc_file(file);
        Script script;
        script.name = file.name;
        if (bytes && disassemble_lua(*bytes, script)) scripts_.push_back(std::move(script));
    }
    // Each line: its voice (the scripts' pairs, else a sound named like it) and the scripts that name it.
    std::map<std::string, std::string> voices;
    std::map<std::string, std::vector<std::string>> users;
    for (const Script &script : scripts_) {
        for (const auto &[wav, text] : script.voices) voices.emplace(text, wav);
        for (std::string text : script.strings) {
            for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            std::vector<std::string> &list = users[text];
            if (list.empty() || list.back() != script.name) list.push_back(script.name);
        }
    }
    for (TextFile &file : files_)
        for (TextLine &line : file.lines) {
            std::string ref = file.name + "_" + line.key;
            for (char &c : ref) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (const auto v = voices.find(ref); v != voices.end()) line.voice = v->second;
            if (const auto u = users.find(ref); u != users.end()) line.scripts = u->second;
        }
    ready_ = true;
}

}  // namespace oceancrab
