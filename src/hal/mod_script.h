#pragma once
// The menus' compiled scripts (.adc, "ADCH005"; tools/adc_dump.py prints them): the lists in them made longer. Only a
// file's outermost code is taken apart, where its modules' statics are; the functions inside are copied as they are.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace mods
{
using Bytes = std::vector<uint8_t>;

class Script
{
public:
    explicit Script(const Bytes& file) : d(file) // file stays for as long as this does
    {
        good = d.size() > 8 && !memcmp(d.data(), "ADCH005", 7);
        at = 8;
        if (!good) return;
        Str();
        const uint32_t symbols = U32();
        for (uint32_t i = 0; i < symbols && good; i++) Str();
        headEnd = at;
        variables = U32(), depth = U32();
        const uint32_t n = U32();
        for (uint32_t i = 0; i < n && good; i++)
        {
            Inst in;
            in.line = U32(), in.op = U8();
            const size_t from = at;
            Operands(in.op, &in);
            if (!good) return;
            in.raw.assign(d.begin() + from, d.begin() + at);
            code.push_back(std::move(in));
        }
        if (at != d.size()) good = false;
    }
    bool good = false, changed = false;

    // A module's instructions: from the one after its ModuleDefine to its closing SetState 0
    struct Range
    {
        size_t from = 0, to = 0;
        explicit operator bool() const { return to > from; }
    };
    Range Module(const std::string& name) const
    {
        for (size_t i = 0; i < code.size(); i++)
            if (code[i].op == kModule && !code[i].path.empty() && Last(code[i].path.back()) == name)
            {
                int open = 1;
                for (size_t k = i + 1; k < code.size(); k++)
                {
                    if (code[k].op == kModule || code[k].op == kClass) open++;
                    if (code[k].op == kSetState && code[k].u == 0 && --open == 0) return { i + 1, k };
                }
            }
        return {};
    }
    // Where a static is defined
    std::optional<size_t> Static(const Range& r, const std::string& name) const
    {
        for (size_t i = r.from; i < r.to; i++)
            if (code[i].op == kStatic && code[i].text == name) return i;
        return std::nullopt;
    }
    std::vector<std::string> Statics(const Range& r, const std::string& ending) const
    {
        std::vector<std::string> out;
        for (size_t i = r.from; i < r.to; i++)
            if (const std::string& t = code[i].text; code[i].op == kStatic && t.size() > ending.size() && t.compare(t.size() - ending.size(), ending.size(), ending) == 0) out.push_back(t);
        return out;
    }
    // The strings a static is set to
    std::vector<std::string> Strings(const Range& r, const std::string& name) const
    {
        std::vector<std::string> out;
        if (const auto s = Static(r, name))
            for (size_t i = *s + 1; i < r.to && code[i].op != kAssign; i++)
                if (code[i].op == kString) out.push_back(code[i].text);
        return out;
    }
    // <list> = [ ..., item ], made when there is none
    void Put(const std::string& module, const std::string& list, const std::string& item)
    {
        const Range r = Module(module);
        if (!r) return;
        const std::vector<std::string> has = Strings(r, list);
        if (std::find(has.begin(), has.end(), item) != has.end()) return;
        if (const auto s = Static(r, list))
        {
            size_t i = *s + 1;
            while (i < r.to && code[i].op != kArray && code[i].op != kAssign) i++;
            if (i >= r.to || code[i].op != kArray) return;
            SetNumber(code[i], code[i].u + 1);
            Insert(i, { String(item) });
            depth++;
            return;
        }
        Define(module, list, { String(item), Number(kArray, 1) });
    }
    // <name> = its number plus one, made when there is none
    void Count(const std::string& module, const std::string& name)
    {
        const Range r = Module(module);
        if (!r) return;
        if (const auto s = Static(r, name))
        {
            for (size_t i = *s + 1; i < r.to && code[i].op != kAssign; i++)
                if (code[i].op == kInt)
                {
                    SetNumber(code[i], code[i].u + 1);
                    changed = true;
                    return;
                }
            return;
        }
        Define(module, name, { Number(kInt, 1) });
    }
    // <name> = nil
    void Nil(const std::string& module, const std::string& name)
    {
        if (const Range r = Module(module); r && !Static(r, name)) Define(module, name, { Number(kNil, 0) });
    }
    // <name> = <other>, a static of the same module
    void Same(const std::string& module, const std::string& name, const std::string& other)
    {
        const Range r = Module(module);
        const auto s = r ? Static(r, other) : std::nullopt;
        if (!s || Static(r, name) || code[*s + 1].op != kVariable) return;
        Define(module, name, { code[*s + 1], Number(kEval, 0) });
    }

    Bytes Write() const
    {
        Bytes out(d.begin(), d.begin() + headEnd);
        Put32(out, variables), Put32(out, depth), Put32(out, uint32_t(code.size()));
        for (const Inst& i : code)
        {
            Put32(out, i.line), out.push_back(i.op);
            out.insert(out.end(), i.raw.begin(), i.raw.end());
        }
        return out;
    }

private:
    enum : uint8_t
    {
        kArray = 0, kAssign = 1, kClass = 7, kEval = 8, kInt = 12, kJump = 13, kJumpIf = 14, kJumpIfNot = 15, kAnd = 18, kOr = 19,
        kModule = 21, kNil = 22, kPop = 24, kSetState = 27, kStatic = 28, kString = 29, kTry = 32, kVariable = 36
    };
    struct Inst
    {
        uint32_t line = 0;
        uint8_t op = 0;
        Bytes raw;                     // its operands
        uint32_t u = 0;                // its number, if it has one
        std::string text;              // its string
        std::vector<std::string> path; // its name
    };
    const Bytes& d;
    size_t at = 0, headEnd = 0;
    uint32_t variables = 0, depth = 0; // how many it has, and how much room its stack needs
    std::vector<Inst> code;

    static std::string Last(const std::string& path)
    {
        const size_t colon = path.rfind("::");
        return colon == std::string::npos ? path : path.substr(colon + 2);
    }
    uint8_t U8()
    {
        if (at < d.size()) return d[at++];
        good = false;
        return 0;
    }
    uint32_t U32()
    {
        uint32_t v = 0;
        for (int i = 0; i < 4; i++) v |= uint32_t(U8()) << (8 * i);
        return v;
    }
    std::string Str()
    {
        const uint32_t low = U8(), length = low | uint32_t(U8()) << 8;
        if (at + length > d.size())
        {
            good = false;
            return {};
        }
        std::string s(d.begin() + at, d.begin() + at + length);
        at += length;
        return s;
    }
    void Code(int deep) // a function's
    {
        if (deep > 32) good = false;
        if (!good) return;
        Str();
        const uint32_t symbols = U32();
        for (uint32_t i = 0; i < symbols && good; i++) Str();
        U32(), U32();
        const uint32_t n = U32();
        for (uint32_t i = 0; i < n && good; i++)
        {
            U32();
            Operands(U8(), nullptr, deep);
        }
    }
    void Operands(uint8_t op, Inst* in, int deep = 0)
    {
        // u: a number, b: a byte, s: a string, p: a name (its parts), c: a function's code
        static const char* const kKinds[] = { "u", "", "s", "s", "s", "s", "u", "sp", "", "u", "sc", "ps", "u", "u", "u", "u", "u", "s", "u",
            "u", "sc", "p", "", "", "", "u", "", "b", "s", "s", "u", "", "u", "s", "s", "p", "pu" };
        if (op >= std::size(kKinds))
        {
            good = false;
            return;
        }
        for (const char* k = kKinds[op]; *k && good; k++)
        {
            if (*k == 'u' || *k == 'b')
            {
                const uint32_t v = *k == 'u' ? U32() : U8();
                if (in) in->u = v;
            }
            else if (*k == 's')
            {
                std::string s = Str();
                if (in) in->text = std::move(s);
            }
            else if (*k == 'p')
            {
                const uint32_t n = U32();
                for (uint32_t i = 0; i < n && good; i++)
                {
                    std::string s = Str();
                    if (in) in->path.push_back(std::move(s));
                }
            }
            else
                Code(deep + 1);
        }
    }
    static void Put32(Bytes& b, uint32_t v) { b.insert(b.end(), { uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24) }); }
    static void PutStr(Bytes& b, const std::string& s)
    {
        b.push_back(uint8_t(s.size())), b.push_back(uint8_t(s.size() >> 8));
        b.insert(b.end(), s.begin(), s.end());
    }
    static bool Jumps(uint8_t op) { return op == kJump || op == kJumpIf || op == kJumpIfNot || op == kAnd || op == kOr || op == kTry; }
    static void SetNumber(Inst& i, uint32_t u)
    {
        i.u = u;
        memcpy(&i.raw[i.raw.size() - 4], &u, 4); // (the last operand)
    }
    static Inst String(const std::string& s)
    {
        Inst i;
        i.op = kString, i.text = s;
        PutStr(i.raw, s);
        return i;
    }
    static Inst Number(uint8_t op, uint32_t u)
    {
        Inst i;
        i.op = op, i.u = u;
        if (op == kArray || op == kInt) Put32(i.raw, u);
        return i;
    }
    void Insert(size_t where, std::vector<Inst> add)
    {
        for (Inst& i : code)
            if (Jumps(i.op) && i.u > where) SetNumber(i, i.u + uint32_t(add.size()));
        for (Inst& i : add) i.line = code[where].line;
        code.insert(code.begin() + where, add.begin(), add.end());
        changed = true;
    }
    void Define(const std::string& module, const std::string& name, const std::vector<Inst>& value)
    {
        Inst def, push;
        def.op = kStatic, def.text = name;
        PutStr(def.raw, name);
        push.op = kVariable, push.u = variables++, push.path = { name, name };
        Put32(push.raw, 2), PutStr(push.raw, name), PutStr(push.raw, name), Put32(push.raw, push.u);
        std::vector<Inst> all{ def, push };
        all.insert(all.end(), value.begin(), value.end());
        all.push_back(Number(kAssign, 0)), all.push_back(Number(kPop, 0));
        Insert(Module(module).to, std::move(all));
    }
};
}
