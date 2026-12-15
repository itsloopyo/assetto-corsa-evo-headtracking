// SPDX-License-Identifier: MIT
// Copyright (c) 2026 itsloopyo

#include "runtime_discovery.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ace_ht::builds {
namespace {

// PE/COFF layout, as offsets from the NT headers ("PE\0\0") unless noted.
constexpr std::uint16_t kDosMagic = 0x5a4d;
constexpr std::uint32_t kDosNtHeaderPointer = 0x3c;  // from the image start
constexpr std::uint32_t kNtSignature = 0x4550;
constexpr std::uint32_t kMachine = 4;
constexpr std::uint32_t kSectionCount = 6;
constexpr std::uint32_t kOptionalHeaderSize = 20;
constexpr std::uint32_t kOptionalHeader = 24;
constexpr std::uint32_t kSizeOfImage = kOptionalHeader + 56;
constexpr std::uint32_t kExceptionDirectory = kOptionalHeader + 112 + 3 * 8;
constexpr std::uint16_t kMachineAmd64 = 0x8664;
constexpr std::uint16_t kPe32PlusMagic = 0x20b;
// Up to the base relocation directory, so the exception directory is inside it.
constexpr std::uint16_t kMinOptionalHeaderSize = 160;
constexpr unsigned kMaxSections = 96;
constexpr std::uint32_t kSectionHeaderSize = 40;
constexpr std::uint32_t kSectionVirtualSize = 8;
constexpr std::uint32_t kSectionVirtualAddress = 12;
constexpr std::uint32_t kSectionCharacteristics = 36;
constexpr std::uint32_t kSectionNameLength = 8;
constexpr std::uint32_t kScnMemExecute = 0x20000000;
constexpr std::uint32_t kScnMemRead = 0x40000000;
constexpr std::uint32_t kScnMemWrite = 0x80000000;

// A RUNTIME_FUNCTION in .pdata: begin, end, unwind info, each an RVA.
constexpr std::uint32_t kRuntimeFunctionSize = 12;
// UNWIND_INFO: version and flags, prologue size, code count, frame; then the
// codes, two bytes each and padded to an even count, then for a chained entry
// the parent's RUNTIME_FUNCTION.
constexpr std::uint8_t kUnwindVersionMask = 7;
constexpr std::uint8_t kUnwindChainInfo = 0x20;
constexpr std::uint32_t kUnwindCodeCount = 2;
constexpr std::uint32_t kUnwindCodes = 4;

// MSVC x64 RTTI: a type descriptor's name follows its vtable pointer and spare
// pointer; a complete object locator is { signature 1, offset, cdOffset,
// type descriptor RVA, class hierarchy RVA, its own RVA }, and the vtable's
// entries start one pointer after the pointer to it.
constexpr std::uint32_t kTypeDescriptorName = 16;
constexpr std::uint32_t kLocatorSignature = 1;
constexpr std::uint32_t kLocatorOffset = 4;
constexpr std::uint32_t kLocatorTypeDescriptor = 12;
constexpr std::uint32_t kLocatorSelf = 20;
constexpr std::uint32_t kLocatorSize = 24;

constexpr std::uint8_t kJmpRel32 = 0xe9;
constexpr std::uint8_t kJmpRel8 = 0xeb;
constexpr std::uint32_t kPointerSize = 8;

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
        const auto nt = NtHeaders();
        ReadSections(nt);
        text = Section(".text", kScnMemExecute);
        rdata = Section(".rdata", kScnMemRead);
        writable = Section(".data", kScnMemWrite);
        ReadFunctions(nt, Section(".pdata", kScnMemRead));
    }

    template<class T> T Read(std::uint64_t at) const {
        Bounds(at, sizeof(T));
        T value;
        std::memcpy(&value, view_.data + at, sizeof(T));
        return value;
    }

    // The RVA an absolute pointer at `at` points to, or 0 when it points
    // outside the image.
    std::uint32_t Pointer(std::uint32_t at) const {
        const auto value = Read<std::uint64_t>(at);
        if (value < view_.base || value - view_.base >= view_.size) return 0;
        return static_cast<std::uint32_t>(value - view_.base);
    }

    // The target of the rel32 at `displacement`.
    std::uint32_t Relative(std::uint32_t displacement) const {
        const auto value = static_cast<std::int64_t>(displacement) + 4 + Read<std::int32_t>(displacement);
        Require(value >= 0 && static_cast<std::uint64_t>(value) < view_.size,
                "relative instruction target is outside the module");
        return static_cast<std::uint32_t>(value);
    }

    // The .pdata function holding `at`, or an empty range.
    Range Function(std::uint32_t at) const {
        auto it = std::upper_bound(functions_.begin(), functions_.end(), at,
            [](std::uint32_t address, Range range) { return address < range.begin; });
        if (it == functions_.begin() || !(--it)->Contains(at)) return {};
        return *it;
    }

    // Every place in `range` where `name` starts a NUL-terminated string.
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

    // Every aligned pointer in .rdata to `target`.
    std::vector<std::uint32_t> Pointers(std::uint32_t target) const {
        std::vector<std::uint32_t> hits;
        for (std::uint32_t at = rdata.begin; rdata.Contains(at, kPointerSize); at += kPointerSize)
            if (Read<std::uint64_t>(at) == view_.base + target) hits.push_back(at);
        return hits;
    }

    // The primary vtable of the class whose RTTI type name is `name`.
    std::uint32_t Vtable(const char* name) const {
        const auto names = Strings(writable, name);
        Require(names.size() == 1 && names[0] >= writable.begin + kTypeDescriptorName, "RTTI type name is missing or ambiguous");
        const auto descriptor = names[0] - kTypeDescriptorName;
        std::vector<std::uint32_t> tables;
        for (auto at = rdata.begin; rdata.Contains(at, kLocatorSize); at += 4) {
            if (!IsPrimaryLocator(at, descriptor)) continue;
            for (const auto pointer : Pointers(at)) {
                const auto table = pointer + kPointerSize;
                if (rdata.Contains(table, kPointerSize) && text.Contains(Pointer(table))) tables.push_back(table);
            }
        }
        Require(tables.size() == 1, "primary RTTI vtable is missing or ambiguous");
        return tables[0];
    }

    // Where the entry at `at` lands once its jmp thunks are followed.
    std::uint32_t Body(std::uint32_t at) const {
        std::set<std::uint32_t> seen;
        while (text.Contains(at, 5) && Read<std::uint8_t>(at) == kJmpRel32) {
            Require(seen.insert(at).second, "cyclic camera entry thunk");
            at = Relative(at + 1);
        }
        Require(text.Contains(at), "camera entry is outside executable code");
        return at;
    }

    // The function starting at `body` and every chunk whose unwind info
    // chains back to it, or nothing when no function starts there.
    std::vector<Range> Chunks(std::uint32_t body) const {
        if (Function(body).begin != body) return {};
        if (byRoot_.empty()) {
            const auto roots = ChainRoots();
            byRoot_.reserve(roots.size());
            for (std::uint32_t i = 0; i < roots.size(); ++i) byRoot_.push_back({roots[i], i});
            std::sort(byRoot_.begin(), byRoot_.end());
        }
        const auto root = Starting(body);
        std::vector<Range> chunks;
        for (auto it = std::lower_bound(byRoot_.begin(), byRoot_.end(), std::pair{root, 0u}); it != byRoot_.end() && it->first == root; ++it)
            chunks.push_back(functions_[it->second]);
        return chunks;
    }

    Range text{}, rdata{}, writable{};

private:
    struct SectionHeader {
        Range range;
        std::uint32_t characteristics;
    };

    std::uint32_t NtHeaders() const {
        Require(Read<std::uint16_t>(0) == kDosMagic, "missing DOS header");
        const auto nt = Read<std::uint32_t>(kDosNtHeaderPointer);
        Require(Read<std::uint32_t>(nt) == kNtSignature &&
                Read<std::uint16_t>(nt + kMachine) == kMachineAmd64 &&
                Read<std::uint16_t>(nt + kOptionalHeader) == kPe32PlusMagic, "expected an x64 PE image");
        Require(Read<std::uint32_t>(nt + kSizeOfImage) == view_.size,
                "PE image size disagrees with the captured module");
        return nt;
    }

    void ReadSections(std::uint32_t nt) {
        const auto count = Read<std::uint16_t>(nt + kSectionCount);
        const auto optionalSize = Read<std::uint16_t>(nt + kOptionalHeaderSize);
        Require(optionalSize >= kMinOptionalHeaderSize && count > 0 && count <= kMaxSections, "invalid PE section table");
        const std::uint64_t table = static_cast<std::uint64_t>(nt) + kOptionalHeader + optionalSize;
        for (unsigned i = 0; i < count; ++i) {
            const auto header = table + i * kSectionHeaderSize;
            Bounds(header, kSectionHeaderSize);
            char name[kSectionNameLength + 1]{};
            std::memcpy(name, view_.data + header, kSectionNameLength);
            const Range range{Read<std::uint32_t>(header + kSectionVirtualAddress), Read<std::uint32_t>(header + kSectionVirtualSize)};
            Bounds(range.begin, range.size);
            Require(sections_.emplace(name, SectionHeader{range, Read<std::uint32_t>(header + kSectionCharacteristics)}).second,
                    "duplicate PE section name");
        }
    }

    void ReadFunctions(std::uint32_t nt, Range pdata) {
        const auto rva = Read<std::uint32_t>(nt + kExceptionDirectory);
        const auto size = Read<std::uint32_t>(nt + kExceptionDirectory + 4);
        Require(size && size % kRuntimeFunctionSize == 0 &&
                pdata.Contains(rva, size), "invalid PE exception directory");
        for (std::uint32_t i = 0; i < size; i += kRuntimeFunctionSize) {
            const auto begin = Read<std::uint32_t>(rva + i);
            const auto end = Read<std::uint32_t>(rva + i + 4);
            Require(end > begin && end <= view_.size, "invalid function extent");
            Require(functions_.empty() || functions_.back().begin < begin,
                    "unsorted PE exception directory");
            functions_.push_back({begin, end - begin});
            unwind_.push_back(Read<std::uint32_t>(rva + i + 8));
        }
    }

    bool IsPrimaryLocator(std::uint32_t at, std::uint32_t descriptor) const {
        return Read<std::uint32_t>(at) == kLocatorSignature && Read<std::uint32_t>(at + kLocatorOffset) == 0 &&
               Read<std::uint32_t>(at + kLocatorTypeDescriptor) == descriptor && Read<std::uint32_t>(at + kLocatorSelf) == at;
    }

    // The index of the function that starts at `at`, or the function count
    // when none does.
    std::uint32_t Starting(std::uint32_t at) const {
        const auto it = std::lower_bound(functions_.begin(), functions_.end(), at,
            [](Range range, std::uint32_t address) { return range.begin < address; });
        if (it == functions_.end() || it->begin != at) return static_cast<std::uint32_t>(functions_.size());
        return static_cast<std::uint32_t>(it - functions_.begin());
    }

    // The function the unwind info of function `index` chains to, or nothing
    // when it chains to none.
    std::optional<std::uint32_t> Parent(std::uint32_t index) const {
        const auto info = unwind_[index];
        const auto flags = Read<std::uint8_t>(info);
        Require((flags & kUnwindVersionMask) == 1 || (flags & kUnwindVersionMask) == 2, "unsupported unwind version");
        if (!(flags & kUnwindChainInfo)) return std::nullopt;
        const auto codes = Read<std::uint8_t>(info + kUnwindCodeCount);
        const auto chain = info + kUnwindCodes + ((codes + 1u) & ~1u) * 2;
        const auto parent = Starting(Read<std::uint32_t>(chain));
        Require(parent < functions_.size() && functions_[parent].begin + functions_[parent].size == Read<std::uint32_t>(chain + 4) &&
                unwind_[parent] == Read<std::uint32_t>(chain + 8), "inconsistent unwind chain");
        return parent;
    }

    // For each function, the index of the one at the top of its unwind chain:
    // itself when its unwind info chains to nothing. A function is checked once,
    // the first time a walk reaches it, and a walk stops at one already placed.
    std::vector<std::uint32_t> ChainRoots() const {
        constexpr std::uint32_t kUnplaced = ~0u, kOnWalk = ~0u - 1;
        std::vector<std::uint32_t> roots(functions_.size(), kUnplaced);
        std::vector<std::uint32_t> walk;
        for (std::uint32_t i = 0; i < roots.size(); ++i) {
            walk.clear();
            auto at = i;
            std::uint32_t root;
            for (;;) {
                Require(roots[at] != kOnWalk, "cyclic unwind chain");
                if (roots[at] != kUnplaced) {
                    root = roots[at];
                    break;
                }
                roots[at] = kOnWalk;
                walk.push_back(at);
                const auto parent = Parent(at);
                if (!parent) {
                    root = at;
                    break;
                }
                at = *parent;
            }
            for (const auto placed : walk) roots[placed] = root;
        }
        return roots;
    }

    void Bounds(std::uint64_t at, std::size_t length) const {
        Require(at <= view_.size && length <= view_.size - at, "read extends beyond the captured image");
    }

    Range Section(const char* name, std::uint32_t requiredFlag) const {
        const auto found = sections_.find(name);
        Require(found != sections_.end() && found->second.range.size != 0, "required PE section is missing");
        Require((found->second.characteristics & requiredFlag) != 0, "unexpected PE section protection");
        return found->second.range;
    }

    ImageView view_;
    std::map<std::string, SectionHeader> sections_;
    std::vector<Range> functions_;
    std::vector<std::uint32_t> unwind_;  // each function's unwind info RVA
    // (chain root, function) index pairs, sorted; made on first use.
    mutable std::vector<std::pair<std::uint32_t, std::uint32_t>> byRoot_;
};

bool InChunks(const std::vector<Range>& chunks, std::uint32_t at, unsigned bytes = 1) {
    return std::any_of(chunks.begin(), chunks.end(), [=](Range chunk) { return chunk.Contains(at, bytes); });
}

// x64 encoding: REX.W/R/X/B, the instructions the copy is made of, and the
// registers that matter.
constexpr unsigned kRexW = 8, kRexR = 4, kRexX = 2, kRexB = 1;
constexpr std::uint8_t kMovLoad = 0x8b;   // mov r, r/m
constexpr std::uint8_t kMovStore = 0x89;  // mov r/m, r
constexpr std::uint8_t kLea = 0x8d;
constexpr std::uint8_t kMovImm32 = 0xb8;  // b8+r: mov r32, imm32
constexpr std::uint8_t kVex2 = 0xc5, kVex3 = 0xc4;
constexpr std::uint8_t kMovssLoad = 0x10, kMovssStore = 0x11;
constexpr unsigned kRax = 0, kRsp = 4, kRbp = 5;

// The compiler's matrix copy walks at most this many instructions.
constexpr unsigned kMaxCopyInstructions = 80;
// The output field is a small positive offset into the method's output.
constexpr std::int64_t kMaxOutputOffset = 0x1000;
// The camera-to-world matrix: 16 floats.
constexpr unsigned kMatrixWords = 16;
constexpr std::int64_t kMatrixBytes = kMatrixWords * 4;
// The output register is saved within this many bytes of the method's start.
constexpr std::uint32_t kPrologueScan = 0x100;

enum class Kind { Unknown, Output, Source, Word, Constant };
struct Value { Kind kind = Kind::Unknown; std::int64_t offset = 0; };

// One mov, lea or vmovss with a ModRM operand.
struct Move {
    unsigned op;
    unsigned rex;
    bool scalar;  // vmovss, VEX-encoded: the register is an xmm
    unsigned reg;
    unsigned rm;
    bool registerOperand;  // mod 3: rm names a register, not memory
    std::int64_t displacement;
};

// Follows one candidate copy from an instruction, tracking which registers
// hold the output, the source, a word read from the source or a constant. This
// recognises the compiler's scalar matrix-copy idiom, not arbitrary x64. An
// unsupported instruction ends the candidate rather than guessing its size.
class CopyTrace {
public:
    CopyTrace(const Image& image, const std::vector<Range>& chunks, unsigned outputRegister) : image_(image), chunks_(chunks) {
        regs_[outputRegister] = {Kind::Output, 0};
        regs_[kRax] = {Kind::Source, 0};
    }

    // The output offset the 16 words are copied to, or 0 when the
    // instructions from `at` are not that copy.
    unsigned From(std::uint32_t at) {
        std::array<std::uint32_t, kMaxCopyInstructions> visited;
        for (unsigned step = 0; step < kMaxCopyInstructions; ++step) {
            if (!InChunks(chunks_, at) || std::find(visited.begin(), visited.begin() + step, at) != visited.begin() + step) return 0;
            visited[step] = at;
            pos_ = at;
            complete_ = true;
            unsigned rex = 0;
            unsigned op = Byte();
            if ((op & 0xf0) == 0x40) { rex = op; op = Byte(); }
            if (op == kJmpRel32 || op == kJmpRel8) {
                if (!Jump(op, at)) return 0;
                continue;
            }
            if (op >= kMovImm32 && op < kMovImm32 + 8 && !(rex & kRexW)) {
                if (!InChunks(chunks_, pos_, 4)) return 0;
                regs_[(op - kMovImm32) + ((rex & kRexB) ? 8 : 0)] = {Kind::Constant, image_.Read<std::int32_t>(pos_)};
                at = pos_ + 4;
                continue;
            }
            const auto move = DecodeMove(op, rex);
            if (!move) return 0;
            at = pos_;
            if (move->registerOperand) {
                if (move->op == kMovLoad) regs_[move->reg] = regs_[move->rm];
                else regs_[move->rm] = regs_[move->reg];
                continue;
            }
            const auto address = regs_[move->rm];
            if (move->op == kLea) {
                if (!(move->rex & kRexW) || address.kind != Kind::Output) return 0;
                regs_[move->reg] = {Kind::Output, address.offset + move->displacement};
            } else if (move->op == kMovLoad || (move->scalar && move->op == kMovssLoad)) {
                Load(*move, address);
            } else if (const auto result = Store(*move, address); result != kMoreWords) {
                return result;
            }
        }
        return 0;
    }

private:
    static constexpr unsigned kMoreWords = ~0u;

    // The next byte, or 0 with the instruction marked incomplete when it is
    // outside the method.
    std::uint8_t Byte() {
        if (!InChunks(chunks_, pos_)) { complete_ = false; return 0; }
        return image_.Read<std::uint8_t>(pos_++);
    }

    bool Jump(unsigned op, std::uint32_t& at) const {
        const unsigned width = op == kJmpRel32 ? 4 : 1;
        if (!InChunks(chunks_, pos_, width)) return false;
        const auto delta = width == 4 ? image_.Read<std::int32_t>(pos_) : image_.Read<std::int8_t>(pos_);
        const auto target = static_cast<std::int64_t>(pos_) + width + delta;
        if (target < 0 || target > UINT32_MAX) return false;
        at = static_cast<std::uint32_t>(target);
        return true;
    }

    // Reads a VEX prefix, keeping only vmovss (VEX.128.F3.0F 10/11, either W);
    // the R and B bits it carries become `rex`'s.
    bool Vex(unsigned& op, unsigned& rex) {
        const unsigned p1 = Byte();
        const unsigned p2 = op == kVex3 ? Byte() : p1;
        if ((p2 & 0x7f) != 0x7a || (op == kVex3 && (p1 & 0x1f) != 1)) return false;
        rex = ((p1 & 0x80) ? 0 : kRexR) | (op == kVex3 && !(p1 & 0x20) ? kRexB : 0);
        if (op == kVex3 && !(p1 & 0x40)) return false;
        op = Byte();
        return op == kMovssLoad || op == kMovssStore;
    }

    std::optional<Move> DecodeMove(unsigned op, unsigned rex) {
        bool scalar = false;
        if (op == kVex2 || op == kVex3) {
            if (!Vex(op, rex)) return std::nullopt;
            scalar = true;
        } else if (op != kMovLoad && op != kMovStore && op != kLea) {
            return std::nullopt;
        }
        const unsigned modrm = Byte();
        const unsigned mod = modrm >> 6;
        const unsigned reg = ((modrm >> 3) & 7) + ((rex & kRexR) ? 8 : 0);
        unsigned rm = (modrm & 7) + ((rex & kRexB) ? 8 : 0);
        if (mod == 3) {
            if (scalar || op == kLea || !(rex & kRexW)) return std::nullopt;
            return Move{op, rex, scalar, reg, rm, true, 0};
        }
        std::int64_t displacement = 0;
        if ((rm & 7) == kRsp) {
            const unsigned sib = Byte();
            const unsigned index = ((sib >> 3) & 7) + ((rex & kRexX) ? 8 : 0);
            if (index != kRsp) {
                if (regs_[index].kind != Kind::Constant) return std::nullopt;
                displacement = regs_[index].offset * (1ll << (sib >> 6));
            }
            rm = (sib & 7) + ((rex & kRexB) ? 8 : 0);
        }
        if (mod == 0 && (rm & 7) == kRbp) return std::nullopt;
        if (mod == 1) displacement += static_cast<std::int8_t>(Byte());
        if (mod == 2) {
            if (!InChunks(chunks_, pos_, 4)) return std::nullopt;
            displacement += image_.Read<std::int32_t>(pos_);
            pos_ += 4;
        }
        if (!complete_) return std::nullopt;
        return Move{op, rex, scalar, reg, rm, false, displacement};
    }

    // A 32-bit load from the source is a word of it; any other load leaves the
    // register unknown.
    void Load(const Move& move, Value address) {
        Value value{};
        if (!(move.rex & kRexW) && address.kind == Kind::Source) value = {Kind::Word, address.offset + move.displacement};
        if (move.scalar) xmm_[move.reg] = value;
        else regs_[move.reg] = value;
    }

    // Takes the next word's store: kMoreWords while the copy goes on, then the
    // output offset after the last, or 0 for a store that breaks the copy.
    unsigned Store(const Move& move, Value address) {
        if (move.rex & kRexW || address.kind != Kind::Output) return 0;
        const auto value = move.scalar ? xmm_[move.reg] : regs_[move.reg];
        if (value.kind != Kind::Word || value.offset != static_cast<int>(words_ * 4)) return 0;
        const auto destination = address.offset + move.displacement;
        if (words_ == 0) offset_ = destination;
        if (offset_ <= 0 || offset_ > kMaxOutputOffset || offset_ % 4 || destination != offset_ + static_cast<int>(words_ * 4)) return 0;
        if (++words_ < kMatrixWords) return kMoreWords;
        if (ReadsPastMatrix()) return 0;
        return static_cast<unsigned>(offset_);
    }

    // A 32-bit load from the source beyond the 16th word right after the
    // copy: the source is something longer than a matrix.
    bool ReadsPastMatrix() const {
        auto next = pos_;
        if (!InChunks(chunks_, next, 4)) return false;
        unsigned prefix = 0;
        if ((image_.Read<std::uint8_t>(next) & 0xf0) == 0x40) prefix = image_.Read<std::uint8_t>(next++);
        if (image_.Read<std::uint8_t>(next) != kMovLoad || (prefix & kRexW)) return false;
        const auto operand = image_.Read<std::uint8_t>(next + 1);
        const auto source = (operand & 7) + ((prefix & kRexB) ? 8 : 0);
        return (operand >> 6) == 1 && regs_[source].kind == Kind::Source && image_.Read<std::int8_t>(next + 2) >= kMatrixBytes;
    }

    const Image& image_;
    const std::vector<Range>& chunks_;
    std::array<Value, 16> regs_{};
    std::array<Value, 16> xmm_{};
    std::uint32_t pos_ = 0;
    bool complete_ = true;
    std::int64_t offset_ = -1;
    unsigned words_ = 0;
};

// The one non-volatile register the method's prologue copies r8, its output
// argument, into, or nothing when there is not exactly one.
std::optional<unsigned> SavedOutputRegister(const Image& image, const std::vector<Range>& chunks, std::uint32_t body) {
    std::set<unsigned> saved;
    for (const auto chunk : chunks) {
        for (auto at = chunk.begin; chunk.Contains(at, 3) && at < body + kPrologueScan; ++at) {
            const auto rex = image.Read<std::uint8_t>(at);
            const auto modrm = image.Read<std::uint8_t>(at + 2);
            // mov r64, r8: REX.W+B (and R for r8-r15), 8b, mod 3 with rm 0.
            if ((rex == 0x49 || rex == 0x4d) && image.Read<std::uint8_t>(at + 1) == kMovLoad && (modrm & 0xc7) == 0xc0) {
                const unsigned reg = ((modrm >> 3) & 7) + ((rex & kRexR) ? 8 : 0);
                if (reg == 3 || reg == 5 || reg == 6 || reg == 7 || reg >= 12) saved.insert(reg);
            }
        }
    }
    if (saved.size() != 1) return std::nullopt;
    return *saved.begin();
}

std::set<unsigned> TransformOffsets(const Image& image, std::uint32_t entry) {
    const auto body = image.Body(entry);
    const auto chunks = image.Chunks(body);
    if (chunks.empty()) return {};
    const auto output = SavedOutputRegister(image, chunks, body);
    if (!output) return {};
    std::set<unsigned> offsets;
    for (const auto chunk : chunks) {
        for (auto at = chunk.begin; at < chunk.begin + chunk.size; ++at) {
            const auto byte = image.Read<std::uint8_t>(at);
            if (byte != 0x48 && byte != 0x49 && byte != 0x4c && byte != 0x4d && byte != kMovLoad) continue;
            const auto offset = CopyTrace(image, chunks, *output).From(at);
            if (offset) offsets.insert(offset);
        }
    }
    return offsets;
}

std::uint32_t SlotAddress(const Camera& camera, unsigned slot) { return camera.vtable + slot * kPointerSize; }

// Whether every camera's vtable still has an entry at `slot` that points into
// code; the first slot where one does not is past the end of some vtable.
bool SlotInEveryTable(const Image& image, const std::vector<Camera>& cameras, unsigned slot) {
    return std::all_of(cameras.begin(), cameras.end(), [&](const Camera& c) {
        return image.rdata.Contains(static_cast<std::uint64_t>(c.vtable) + slot * kPointerSize, kPointerSize) &&
               image.text.Contains(image.Pointer(SlotAddress(c, slot)));
    });
}

// The output offset every camera's method at `slot` copies its transform to,
// or nothing when one has no copy or they disagree.
std::optional<unsigned> SharedTransformOffset(const Image& image, const std::vector<Camera>& cameras, unsigned slot) {
    std::set<unsigned> common;
    for (const Camera& c : cameras) {
        const auto offsets = TransformOffsets(image, image.Pointer(SlotAddress(c, slot)));
        Require(offsets.size() <= 1, "multiple transform-copy destinations in a camera method");
        if (offsets.size() != 1) return std::nullopt;
        common.insert(*offsets.begin());
    }
    if (common.size() != 1) return std::nullopt;
    return *common.begin();
}

Found Discover(const Image& image, const std::vector<std::string>& classes) {
    Require(!classes.empty(), "no camera class to find");
    Found out{};
    for (const std::string& name : classes) out.cameras.push_back({name, image.Vtable((".?AV" + name + "@@").c_str()), 0});
    unsigned matches = 0;
    for (unsigned slot = 0; slot < image.rdata.size / kPointerSize && SlotInEveryTable(image, out.cameras, slot); ++slot) {
        const auto offset = SharedTransformOffset(image, out.cameras, slot);
        if (!offset) continue;
        ++matches;
        out.slot = slot;
        out.transformOffset = *offset;
    }
    Require(matches == 1, "camera compute slot/64-byte output copy is missing, inconsistent or ambiguous");
    for (Camera& c : out.cameras) c.function = image.Pointer(SlotAddress(c, out.slot));
    return out;
}

}  // namespace

Resolution Resolve(const std::uint8_t* image, std::size_t size, std::uintptr_t base, const std::vector<std::string>& classes) {
    try {
        return {Discover(Image({image, size, base}), classes), {}};
    } catch (const Rejected& e) {
        return {std::nullopt, e.what()};
    }
}

}  // namespace ace_ht::builds
