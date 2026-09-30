// SPDX-License-Identifier: MIT
// Copyright (c) 2026 itsloopyo
#include "runtime_discovery.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace ace_ht::builds {
namespace {
struct ImageView { const std::uint8_t* data; std::size_t size; std::uintptr_t base; };
class Rejected : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void Require(bool condition, const char* reason) {
    if (!condition) throw Rejected(reason);
}

struct Range {
    std::uint32_t begin;
    std::uint32_t size;

    bool Contains(std::uint64_t at, std::size_t length = 1) const {
        return at >= begin && length <= size && at - begin <= size - length;
    }
};

class Image {
public:
    explicit Image(ImageView view) : view_(view) {
        Require(Read<std::uint16_t>(0) == 0x5a4d, "missing DOS header");
        const auto nt = Read<std::uint32_t>(0x3c);
        Require(Read<std::uint32_t>(nt) == 0x4550 &&
                Read<std::uint16_t>(nt + 4) == 0x8664 &&
                Read<std::uint16_t>(nt + 24) == 0x20b, "expected an x64 PE image");
        Require(Read<std::uint32_t>(nt + 24 + 56) == view.size,
                "PE image size disagrees with the captured module");
        const auto count = Read<std::uint16_t>(nt + 6);
        const auto optionalSize = Read<std::uint16_t>(nt + 20);
        Require(optionalSize >= 160 && count > 0 && count <= 96, "invalid PE section table");
        const std::uint64_t sections = static_cast<std::uint64_t>(nt) + 24 + optionalSize;
        for (unsigned i = 0; i < count; ++i) {
            const auto header = sections + i * 40;
            Bounds(header, 40);
            char name[9]{};
            std::memcpy(name, view.data + header, 8);
            Range range{Read<std::uint32_t>(header + 12), Read<std::uint32_t>(header + 8)};
            Bounds(range.begin, range.size);
            Require(sections_.emplace(name, range).second, "duplicate PE section name");
            flags_.emplace(name, Read<std::uint32_t>(header + 36));
        }
        text = Section(".text", 0x20000000);
        rdata = Section(".rdata", 0x40000000);
        writable = Section(".data", 0x80000000);
        const auto pdata = Section(".pdata", 0x40000000);
        const auto exceptionRva = Read<std::uint32_t>(nt + 24 + 112 + 3 * 8);
        const auto exceptionSize = Read<std::uint32_t>(nt + 24 + 112 + 3 * 8 + 4);
        Require(exceptionSize && exceptionSize % 12 == 0 &&
                pdata.Contains(exceptionRva, exceptionSize), "invalid PE exception directory");
        for (std::uint32_t i = 0; i < exceptionSize; i += 12) {
            const auto begin = Read<std::uint32_t>(exceptionRva + i);
            const auto end = Read<std::uint32_t>(exceptionRva + i + 4);
            Require(end > begin && end <= view.size, "invalid function extent");
            Require(functions_.empty() || functions_.back().begin < begin,
                    "unsorted PE exception directory");
            functions_.push_back({begin, end - begin});
            unwind_.emplace(begin, Read<std::uint32_t>(exceptionRva + i + 8));
        }
    }

    template<class T> T Read(std::uint64_t at) const {
        Bounds(at, sizeof(T));
        T value;
        std::memcpy(&value, view_.data + at, sizeof(T));
        return value;
    }

    std::uint32_t Pointer(std::uint32_t at) const {
        const auto value = Read<std::uint64_t>(at);
        if (value < view_.base || value - view_.base >= view_.size) return 0;
        return static_cast<std::uint32_t>(value - view_.base);
    }

    std::uint32_t Relative(std::uint32_t displacement) const {
        const auto value = static_cast<std::int64_t>(displacement) + 4 + Read<std::int32_t>(displacement);
        Require(value >= 0 && static_cast<std::uint64_t>(value) < view_.size,
                "relative instruction target is outside the module");
        return static_cast<std::uint32_t>(value);
    }

    Range Function(std::uint32_t at) const {
        auto it = std::upper_bound(functions_.begin(), functions_.end(), at,
            [](std::uint32_t address, Range range) { return address < range.begin; });
        if (it == functions_.begin() || !(--it)->Contains(at)) return {};
        return *it;
    }

    std::vector<std::uint32_t> Strings(Range range, const char* name) const {
        std::vector<std::uint8_t> bytes;
        do {
            bytes.push_back(static_cast<std::uint8_t>(*name));
        } while (*name++);
        std::vector<std::uint32_t> hits;
        auto cursor = view_.data + range.begin;
        const auto end = cursor + range.size;
        while (cursor < end) {
            const auto found = std::search(cursor, end, bytes.begin(), bytes.end());
            if (found == end) break;
            const auto at = static_cast<std::uint32_t>(found - view_.data);
            if (at == range.begin || Read<std::uint8_t>(at - 1) == 0) hits.push_back(at);
            cursor = found + 1;
        }
        return hits;
    }

    std::vector<std::uint32_t> Pointers(std::uint32_t target) const {
        std::vector<std::uint32_t> hits;
        for (std::uint32_t at = rdata.begin; rdata.Contains(at, 8); at += 8)
            if (Read<std::uint64_t>(at) == view_.base + target) hits.push_back(at);
        return hits;
    }

    std::uint32_t Vtable(const char* name) const {
        const auto names = Strings(writable, name);
        Require(names.size() == 1 && names[0] >= writable.begin + 16, "RTTI type name is missing or ambiguous");
        const auto descriptor = names[0] - 16;
        std::vector<std::uint32_t> tables;
        for (auto at = rdata.begin; rdata.Contains(at, 24); at += 4) {
            if (Read<std::uint32_t>(at) != 1 || Read<std::uint32_t>(at + 4) != 0 ||
                Read<std::uint32_t>(at + 12) != descriptor || Read<std::uint32_t>(at + 20) != at) continue;
            for (const auto pointer : Pointers(at))
                if (rdata.Contains(pointer + 8, 8) && text.Contains(Pointer(pointer + 8))) tables.push_back(pointer + 8);
        }
        Require(tables.size() == 1, "primary RTTI vtable is missing or ambiguous");
        return tables[0];
    }

    std::uint32_t Body(std::uint32_t at) const {
        std::set<std::uint32_t> seen;
        while (text.Contains(at, 5) && Read<std::uint8_t>(at) == 0xe9) {
            Require(seen.insert(at).second, "cyclic camera entry thunk");
            at = Relative(at + 1);
        }
        Require(text.Contains(at), "camera entry is outside executable code");
        return at;
    }

    std::vector<Range> Chunks(std::uint32_t body) const {
        if (Function(body).begin != body) return {};
        if (chunks_.empty()) {
            for (const auto fn : functions_) {
                std::set<std::uint32_t> seen;
                auto owner = fn.begin;
                for (;;) {
                    Require(seen.insert(owner).second, "cyclic unwind chain");
                    const auto found = unwind_.find(owner);
                    Require(found != unwind_.end(), "unwind chain has no function entry");
                    const auto info = found->second;
                    const auto flags = Read<std::uint8_t>(info);
                    Require((flags & 7) == 1 || (flags & 7) == 2, "unsupported unwind version");
                    if (!(flags & 0x20)) break;
                    const auto count = Read<std::uint8_t>(info + 2);
                    const auto chain = info + 4 + ((count + 1u) & ~1u) * 2;
                    const auto parent = Read<std::uint32_t>(chain);
                    const auto extent = Function(parent);
                    const auto parentInfo = unwind_.find(parent);
                    Require(parentInfo != unwind_.end() && extent.begin == parent && extent.begin + extent.size == Read<std::uint32_t>(chain + 4) &&
                            parentInfo->second == Read<std::uint32_t>(chain + 8), "inconsistent unwind chain");
                    owner = parent;
                }
                chunks_[owner].push_back(fn);
            }
        }
        const auto found = chunks_.find(body);
        return found == chunks_.end() ? std::vector<Range>{} : found->second;
    }

    Range text{}, rdata{}, writable{};

private:
    void Bounds(std::uint64_t at, std::size_t length) const {
        Require(at <= view_.size && length <= view_.size - at, "read extends beyond the captured image");
    }

    Range Section(const char* name, std::uint32_t requiredFlag) const {
        const auto found = sections_.find(name);
        Require(found != sections_.end() && found->second.size != 0, "required PE section is missing");
        Require((flags_.at(name) & requiredFlag) != 0, "unexpected PE section protection");
        return found->second;
    }

    ImageView view_;
    std::map<std::string, Range> sections_;
    std::map<std::string, std::uint32_t> flags_;
    std::vector<Range> functions_;
    std::map<std::uint32_t, std::uint32_t> unwind_;
    mutable std::map<std::uint32_t, std::vector<Range>> chunks_;
};

bool InChunks(const std::vector<Range>& chunks, std::uint32_t at, unsigned bytes = 1) {
    return std::any_of(chunks.begin(), chunks.end(), [=](Range chunk) { return chunk.Contains(at, bytes); });
}

enum class Kind { Unknown, Output, Source, Word, Constant };
struct Value { Kind kind = Kind::Unknown; std::int64_t offset = 0; };

// This recognises the compiler's scalar matrix-copy idiom, not arbitrary x64.
// An unsupported instruction ends the candidate rather than guessing its size.
unsigned CopyOffset(const Image& image, const std::vector<Range>& chunks,
                    std::uint32_t at, unsigned outputRegister) {
    std::array<Value, 16> regs{};
    std::array<Value, 16> xmm{};
    regs[outputRegister] = {Kind::Output, 0};
    regs[0] = {Kind::Source, 0};
    std::int64_t offset = -1;
    unsigned words = 0;
    std::set<std::uint32_t> visited;
    for (unsigned step = 0; step < 80; ++step) {
        if (!InChunks(chunks, at) || !visited.insert(at).second) return 0;
        auto pos = at;
        bool complete = true;
        auto byte = [&]() -> std::uint8_t { if (!InChunks(chunks, pos)) { complete = false; return 0; } return image.Read<std::uint8_t>(pos++); };
        unsigned rex = 0;
        unsigned op = byte();
        if ((op & 0xf0) == 0x40) { rex = op; op = byte(); }
        if (op == 0xe9 || op == 0xeb) {
            const unsigned width = op == 0xe9 ? 4 : 1;
            if (!InChunks(chunks, pos, width)) return 0;
            const auto delta = width == 4 ? image.Read<std::int32_t>(pos) : image.Read<std::int8_t>(pos);
            const auto target = static_cast<std::int64_t>(pos) + width + delta;
            if (target < 0 || target > UINT32_MAX) return 0;
            at = static_cast<std::uint32_t>(target);
            continue;
        }
        if (op >= 0xb8 && op <= 0xbf && !(rex & 8)) {
            if (!InChunks(chunks, pos, 4)) return 0;
            regs[(op - 0xb8) + ((rex & 1) ? 8 : 0)] = {Kind::Constant, image.Read<std::int32_t>(pos)};
            at = pos + 4;
            continue;
        }
        bool scalar = false;
        if (op == 0xc5 || op == 0xc4) {
            const auto p1 = byte();
            const auto p2 = op == 0xc4 ? byte() : p1;
            if ((p2 & 0x7f) != 0x7a || (op == 0xc4 && (p1 & 0x1f) != 1)) return 0;
            rex = ((p1 & 0x80) ? 0 : 4) | (op == 0xc4 && !(p1 & 0x20) ? 1 : 0);
            if (op == 0xc4 && !(p1 & 0x40)) return 0;
            op = byte();
            if (op != 0x10 && op != 0x11) return 0;
            scalar = true;
        } else if (op != 0x8b && op != 0x89 && op != 0x8d) return 0;
        const unsigned modrm = byte();
        const unsigned mod = modrm >> 6;
        const unsigned reg = ((modrm >> 3) & 7) + ((rex & 4) ? 8 : 0);
        unsigned rm = (modrm & 7) + ((rex & 1) ? 8 : 0);
        if (mod == 3) {
            if (scalar || op == 0x8d || !(rex & 8)) return 0;
            if (op == 0x8b) regs[reg] = regs[rm];
            else regs[rm] = regs[reg];
            at = pos;
            continue;
        }
        std::int64_t displacement = 0;
        if ((rm & 7) == 4) {
            const unsigned sib = byte();
            const unsigned index = ((sib >> 3) & 7) + ((rex & 2) ? 8 : 0);
            if (index != 4) {
                if (regs[index].kind != Kind::Constant) return 0;
                displacement = regs[index].offset * (1ll << (sib >> 6));
            }
            rm = (sib & 7) + ((rex & 1) ? 8 : 0);
        }
        if (mod == 0 && (rm & 7) == 5) return 0;
        if (mod == 1) displacement += static_cast<std::int8_t>(byte());
        if (mod == 2) {
            if (!InChunks(chunks, pos, 4)) return 0;
            displacement += image.Read<std::int32_t>(pos);
            pos += 4;
        }
        if (!complete) return 0;
        const auto address = regs[rm];
        if (op == 0x8d) {
            if (!(rex & 8) || address.kind != Kind::Output) return 0;
            regs[reg] = {Kind::Output, address.offset + displacement};
        } else if (op == 0x8b || (scalar && op == 0x10)) {
            Value value{};
            if (!(rex & 8) && address.kind == Kind::Source) value = {Kind::Word, address.offset + displacement};
            if (scalar) xmm[reg] = value;
            else regs[reg] = value;
        } else {
            if (rex & 8 || address.kind != Kind::Output) return 0;
            const auto value = scalar ? xmm[reg] : regs[reg];
            if (value.kind != Kind::Word || value.offset != static_cast<int>(words * 4)) return 0;
            const auto destination = address.offset + displacement;
            if (words == 0) offset = destination;
            if (offset <= 0 || offset > 0x1000 || offset % 4 || destination != offset + static_cast<int>(words * 4)) return 0;
            if (++words == 16) {
                auto next = pos;
                if (InChunks(chunks, next, 4)) {
                    unsigned prefix = 0;
                    if ((image.Read<std::uint8_t>(next) & 0xf0) == 0x40) prefix = image.Read<std::uint8_t>(next++);
                    if (image.Read<std::uint8_t>(next) == 0x8b && !(prefix & 8)) {
                        const auto operand = image.Read<std::uint8_t>(next + 1);
                        const auto source = (operand & 7) + ((prefix & 1) ? 8 : 0);
                        if ((operand >> 6) == 1 && regs[source].kind == Kind::Source &&
                            image.Read<std::int8_t>(next + 2) >= 64) return 0;
                    }
                }
                return static_cast<unsigned>(offset);
            }
        }
        at = pos;
    }
    return 0;
}

std::set<unsigned> TransformOffsets(const Image& image, std::uint32_t entry) {
    const auto body = image.Body(entry);
    const auto chunks = image.Chunks(body);
    if (chunks.empty()) return {};
    std::set<unsigned> saved;
    for (const auto chunk : chunks) {
        for (auto at = chunk.begin; chunk.Contains(at, 3) && at < body + 0x100; ++at) {
            const auto rex = image.Read<std::uint8_t>(at);
            const auto modrm = image.Read<std::uint8_t>(at + 2);
            if ((rex == 0x49 || rex == 0x4d) && image.Read<std::uint8_t>(at + 1) == 0x8b &&
                (modrm & 0xc7) == 0xc0) {
                const unsigned reg = ((modrm >> 3) & 7) + ((rex & 4) ? 8 : 0);
                if (reg == 3 || reg == 5 || reg == 6 || reg == 7 || reg >= 12) saved.insert(reg);
            }
        }
    }
    if (saved.size() != 1) return {};
    std::set<unsigned> offsets;
    for (const auto chunk : chunks) {
        for (auto at = chunk.begin; at < chunk.begin + chunk.size; ++at) {
            const auto byte = image.Read<std::uint8_t>(at);
            if (byte != 0x48 && byte != 0x49 && byte != 0x4c && byte != 0x4d && byte != 0x8b) continue;
            const auto offset = CopyOffset(image, chunks, at, *saved.begin());
            if (offset) offsets.insert(offset);
        }
    }
    return offsets;
}

DiscoveredCamera Resolve(const Image& image) {
    DiscoveredCamera out{};
    for (unsigned i = 0; i < kCameraNames.size(); ++i) {
        const std::string name = std::string(".?AV") + kCameraNames[i] + "@@";
        out.vtables[i] = image.Vtable(name.c_str());
    }
    unsigned count = 0;
    for (unsigned slot = 0; slot < image.rdata.size / 8; ++slot) {
        bool entries = true;
        for (const auto table : out.vtables)
            if (!image.rdata.Contains(static_cast<std::uint64_t>(table) + slot * 8, 8) || !image.text.Contains(image.Pointer(table + slot * 8))) entries = false;
        if (!entries) break;
        std::set<unsigned> common;
        bool valid = true;
        for (unsigned i = 0; i < kCameraNames.size(); ++i) {
            const auto offsets = TransformOffsets(image, image.Pointer(out.vtables[i] + slot * 8));
            Require(offsets.size() <= 1, "multiple transform-copy destinations in a camera method");
            if (offsets.size() != 1) { valid = false; break; }
            common.insert(*offsets.begin());
        }
        if (!valid || common.size() != 1) continue;
        ++count;
        out.slot = slot;
        out.transformOffset = *common.begin();
    }
    Require(count == 1, "camera compute slot/64-byte output copy is missing, inconsistent or ambiguous");
    for (unsigned i = 0; i < kCameraNames.size(); ++i) out.functions[i] = image.Pointer(out.vtables[i] + out.slot * 8);
    return out;
}

}

bool DiscoverCamera(const std::uint8_t* image, std::size_t size, std::uintptr_t base,
                    DiscoveredCamera& result, std::string& reason) {
    try {
        const auto found = Resolve(Image({image, size, base}));
        result = found;
        reason.clear();
        return true;
    } catch (const Rejected& error) {
        reason = error.what();
        return false;
    }
}

}
