// SPDX-License-Identifier: MIT
// Copyright (c) 2026 itsloopyo

// Discovery on synthetic images laid out every which way and broken one piece
// at a time, and, when ACE_GAME_EXE names one, on a game EXE mapped as the
// loader maps it.

#include "builds/runtime_discovery.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "test_support.h"

#define CHECK(condition) ace_test::Check((condition), #condition)

namespace {

// ---- synthetic images ------------------------------------------------------

const std::vector<std::string> kClasses = {"CockpitCamera", "DashCamera", "BonnetCamera", "ExternalFixedCamera", "ExternalDampedCamera"};

struct Fixture {
    std::uintptr_t base;
    std::vector<std::uint8_t> data;
    std::uint32_t text, rdata, writable, pdata;
    unsigned slot, offset;
    template <class T>
    void Put(std::uint32_t at, T value) { std::memcpy(data.data() + at, &value, sizeof(value)); }
    void Bytes(std::uint32_t at, std::initializer_list<std::uint8_t> bytes) { std::copy(bytes.begin(), bytes.end(), data.begin() + at); }
    std::uint32_t Body(unsigned i) const { return text + 0x1000 + i * 0x800; }
    std::uint32_t Table(unsigned i) const { return rdata + 0x108 + i * 0x100; }
    std::uint32_t Unwind(unsigned i) const { return rdata + 0x1000 + i * 0x40; }
    std::uint32_t Code(unsigned i) const { return Body(i) + 0x200; }
    explicit Fixture(std::uint32_t delta = 0, std::uintptr_t address = 0x140000000ull, unsigned method = 2, unsigned field = 0x2c, bool alias = false)
        : base(address), data(0x12000 + delta), text(0x1000 + delta), rdata(0x8000 + delta), writable(0xe000 + delta),
          pdata(0x10000 + delta), slot(method), offset(field) {
        Put<std::uint16_t>(0, 0x5a4d);
        Put<std::uint32_t>(0x3c, 0x80);
        Put<std::uint32_t>(0x80, 0x4550);
        Put<std::uint16_t>(0x84, 0x8664);
        Put<std::uint16_t>(0x86, 4);
        Put<std::uint16_t>(0x94, 240);
        Put<std::uint16_t>(0x98, 0x20b);
        Put<std::uint32_t>(0xd0, static_cast<std::uint32_t>(data.size()));
        Put<std::uint32_t>(0x120, pdata);
        Put<std::uint32_t>(0x124, 5 * 24);
        Section(0, ".text", text, 0x6000, 0x60000020);
        Section(1, ".rdata", rdata, 0x6000, 0x40000040);
        Section(2, ".data", writable, 0x2000, 0xc0000040);
        Section(3, ".pdata", pdata, 0x1000, 0x40000040);
        data[text + 0x20] = 0xc3;
        for (unsigned i = 0; i < 5; ++i) {
            const auto descriptor = writable + 0x100 + i * 0x100;
            const auto name = ".?AV" + kClasses[i] + "@@";
            std::memcpy(data.data() + descriptor + 16, name.c_str(), name.size() + 1);
            const auto col = rdata + 0x800 + i * 0x20;
            Put<std::uint32_t>(col, 1);
            Put<std::uint32_t>(col + 12, descriptor);
            Put<std::uint32_t>(col + 20, col);
            Put<std::uint64_t>(Table(i) - 8, base + col);
            for (unsigned j = 0; j < 6; ++j) Put<std::uint64_t>(Table(i) + j * 8, base + text + 0x20);
            Put<std::uint64_t>(Table(i) + slot * 8, base + text + 0x100 + i * 8);
            const auto thunk = text + 0x100 + i * 8;
            data[thunk] = 0xe9;
            Put<std::int32_t>(thunk + 1, static_cast<std::int32_t>(Body(i) - thunk - 5));
            Function(i * 2, Body(i), Body(i) + 0x20, Unwind(i));
            Function(i * 2 + 1, Code(i), Code(i) + 0x180, Unwind(i) + 8);
            data[Unwind(i)] = 1;
            data[Unwind(i) + 8] = 0x21;
            Put<std::uint32_t>(Unwind(i) + 12, Body(i));
            Put<std::uint32_t>(Unwind(i) + 16, Body(i) + 0x20);
            Put<std::uint32_t>(Unwind(i) + 20, Unwind(i));
            Bytes(Body(i), {
                               0x4d, 0x8b, 0xe8,  // mov r13, r8
                               0xc3,              // ret
                           });
            Copy(i, alias);
        }
    }
    void Section(unsigned i, const char* name, std::uint32_t at, std::uint32_t size, std::uint32_t flags) {
        const auto header = 0x188 + i * 40;
        std::memcpy(data.data() + header, name, std::strlen(name));
        Put(header + 8, size);
        Put(header + 12, at);
        Put(header + 36, flags);
    }
    void Function(unsigned i, std::uint32_t begin, std::uint32_t end, std::uint32_t unwind) {
        Put(pdata + i * 12, begin);
        Put(pdata + i * 12 + 4, end);
        Put(pdata + i * 12 + 8, unwind);
    }
    // Adds a chunk between each method and its copy: the copy's unwind info
    // chains to it, and its own chains to the method.
    void ChainThroughMiddle() {
        Put<std::uint32_t>(0x124, 5 * 3 * 12);
        for (unsigned i = 0; i < 5; ++i) {
            const auto middle = Body(i) + 0x100, info = Unwind(i);
            Function(i * 3, Body(i), Body(i) + 0x20, info);
            Function(i * 3 + 1, middle, middle + 0x20, info + 0x30);
            Function(i * 3 + 2, Code(i), Code(i) + 0x180, info + 0x18);
            data[info + 0x18] = 0x21;
            Put<std::uint32_t>(info + 0x1c, middle);
            Put<std::uint32_t>(info + 0x20, middle + 0x20);
            Put<std::uint32_t>(info + 0x24, info + 0x30);
            data[info + 0x30] = 0x21;
            Put<std::uint32_t>(info + 0x34, Body(i));
            Put<std::uint32_t>(info + 0x38, Body(i) + 0x20);
            Put<std::uint32_t>(info + 0x3c, info);
        }
    }
    void Copy(unsigned i, bool alias, unsigned words = 16) {
        auto at = Code(i);
        std::fill(data.begin() + at, data.begin() + at + 0x180, std::uint8_t{0xcc});
        if (alias) {
            Bytes(at, {0x49, 0x8d, 0xbd});  // lea rdi, [r13+disp32]
            Put(at + 3, offset);
            at += 7;
        }
        Bytes(at, {0x48, 0x8b, 0xd0});  // mov rdx, rax
        at += 3;
        for (unsigned word = 0; word < words; ++word) {
            Bytes(at, {0x8b, 0x42, static_cast<std::uint8_t>(word * 4)});  // mov eax, [rdx+4w]
            at += 3;
            if (alias) {
                Bytes(at, {0x89, 0x47, static_cast<std::uint8_t>(word * 4)});  // mov [rdi+4w], eax
                at += 3;
            } else {
                Bytes(at, {0x41, 0x89, 0x85});  // mov [r13+disp32], eax
                Put(at + 3, offset + word * 4);
                at += 7;
            }
        }
        data[at] = 0xc3;  // ret
    }
    // Replaces every camera's copy chunk with `code`, padded with int3.
    void Emit(const std::vector<std::uint8_t>& code) {
        for (unsigned i = 0; i < 5; ++i) {
            std::fill(data.begin() + Code(i), data.begin() + Code(i) + 0x180, std::uint8_t{0xcc});
            std::copy(code.begin(), code.end(), data.begin() + Code(i));
        }
    }
    // Replaces every camera's entry body, where the output register is saved.
    void Entry(std::initializer_list<std::uint8_t> bytes) {
        for (unsigned i = 0; i < 5; ++i) Bytes(Body(i), bytes);
    }
    ace_ht::builds::Resolution Discover() const { return ace_ht::builds::Resolve(data.data(), data.size(), base, kClasses); }
};

// x64 machine code for the copy, a piece at a time. The output is in r13 and
// rax holds the source, as the fixture's entry body and Resolve's start state
// set them up.
struct Asm {
    std::vector<std::uint8_t> code;
    Asm& Raw(std::initializer_list<std::uint8_t> bytes) {
        code.insert(code.end(), bytes);
        return *this;
    }
    Asm& U32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) code.push_back(static_cast<std::uint8_t>(v >> (i * 8)));
        return *this;
    }
    static std::uint8_t B(unsigned v) { return static_cast<std::uint8_t>(v); }
};

void Accept(const Fixture& f, const char* name) {
    const auto r = f.Discover();
    if (!r.found) std::printf("  %s: %s\n", name, r.why.c_str());
    CHECK(r.found.has_value());
    if (!r.found) return;
    CHECK(r.found->slot == f.slot && r.found->transformOffset == f.offset);
    for (unsigned i = 0; i < 5; ++i) {
        CHECK(r.found->cameras[i].vtable == f.Table(i) && r.found->cameras[i].name == kClasses[i]);
        CHECK(r.found->cameras[i].function == f.text + 0x100 + i * 8);
    }
}

void Reject(const Fixture& f, const char* name, const char* why = nullptr) {
    const auto r = f.Discover();
    if (r.found) std::printf("  %s: accepted\n", name);
    CHECK(!r.found && !r.why.empty());
    if (why) CHECK(r.why == why);
}

void SyntheticImages() {
    std::printf("Discovery on synthetic images\n");
    Accept(Fixture(), "scalar copy");
    Accept(Fixture(0x5000, 0x7ff612340000ull, 4, 0x120, true), "relocated image, moved slot and output, aliased copy");
    {
        Fixture f;
        f.offset = 0x40;
        f.Copy(4, false);
        Reject(f, "one camera disagrees");
    }
    {
        Fixture f;
        f.Copy(2, false, 15);
        Reject(f, "incomplete matrix copy");
    }
    {
        Fixture f;
        f.Copy(2, false, 17);
        Reject(f, "a longer copy is not a matrix");
    }
    {
        Fixture f;
        f.data[f.Code(0) + 6] = 0x49;
        Reject(f, "64-bit element store");
    }
    {
        Fixture f;
        f.data[f.writable + 0x110] = 'X';
        Reject(f, "missing RTTI name");
    }
    {
        Fixture f;
        for (unsigned i = 0; i < 5; ++i) f.Put<std::uint64_t>(f.Table(i) + 3 * 8, f.base + f.Body(i));
        Reject(f, "two matching virtual slots");
    }
    {
        Fixture f;
        f.Put<std::uint64_t>(f.rdata + 0x5000, f.base + f.rdata + 0x800);
        f.Put<std::uint64_t>(f.rdata + 0x5008, f.base + f.Body(0));
        Reject(f, "duplicate primary RTTI table");
    }
    {
        Fixture f;
        f.data[f.Unwind(2) + 8] = 1;
        Reject(f, "unrelated adjacent code");
    }
    {
        Fixture f;
        f.Put<std::int32_t>(f.text + 0x101, -5);
        Reject(f, "cyclic entry thunk");
    }
    {
        Fixture f;
        f.Put<std::uint32_t>(f.Unwind(0) + 12, 0);
        Reject(f, "invalid unwind parent");
    }
    {
        Fixture f;
        f.data[f.Code(0) + 3 + 2] = 4;
        Reject(f, "source words must start at zero");
    }
    {
        Fixture f;
        f.data[f.Body(0) + 2] = 0xe9;
        Reject(f, "output must come from r8");
    }
    {
        Fixture f;
        f.Put<std::uint64_t>(f.Table(0) + 16, f.base + f.writable);
        Reject(f, "non-executable virtual target");
    }
    {
        Fixture f;
        f.data.resize(0x100);
        Reject(f, "truncated image");
    }
    {
        Fixture f;
        f.base += 0x100000;
        Reject(f, "wrong relocation base");
    }
    {
        Fixture f;
        f.ChainThroughMiddle();
        Accept(f, "copy chunk two unwind links from the method");
    }
    {
        Fixture f;
        f.ChainThroughMiddle();
        f.data[f.Unwind(3)] = 0x21;
        f.Put<std::uint32_t>(f.Unwind(3) + 4, f.Code(3));
        f.Put<std::uint32_t>(f.Unwind(3) + 8, f.Code(3) + 0x180);
        f.Put<std::uint32_t>(f.Unwind(3) + 12, f.Unwind(3) + 0x18);
        Reject(f, "cyclic unwind chain", "cyclic unwind chain");
    }
    {
        const Fixture f;
        CHECK(!ace_ht::builds::Resolve(f.data.data(), f.data.size(), f.base, {}).found);
        CHECK(!ace_ht::builds::Resolve(f.data.data(), f.data.size(), f.base, {"CockpitCamera", "NoSuchCamera"}).found);
    }
}

// mov rdx, rax, then each word loaded from [rdx + 4w] into eax and stored at
// [r13 + offset + 4w].
Asm ScalarCopy(unsigned offset, unsigned words = 16) {
    Asm a;
    a.Raw({0x48, 0x8b, 0xd0});  // mov rdx, rax
    for (unsigned w = 0; w < words; ++w)
        a.Raw({0x8b, 0x42, Asm::B(w * 4)})  // mov eax, [rdx+4w]
            .Raw({0x41, 0x89, 0x85})        // mov [r13+offset+4w], eax
            .U32(offset + w * 4);
    return a;
}

void CopyForms() {
    std::printf("Discovery reads each form of the copy the decoder knows, and refuses the rest\n");
    {
        // vmovss through xmm0 (two-byte VEX load, three-byte VEX store to r13)
        // and xmm9 (three-byte VEX load, two-byte VEX store through lea rdi).
        Fixture f;
        Asm a;
        a.Raw({0x48, 0x8b, 0xd0})  // mov rdx, rax
            .Raw({0x49, 0x8d, 0xbd})  // lea rdi, [r13+offset]
            .U32(f.offset);
        for (unsigned w = 0; w < 16; ++w) {
            if (w % 2 == 0)
                a.Raw({0xc5, 0xfa, 0x10, 0x42, Asm::B(w * 4)})  // vmovss xmm0, [rdx+4w]
                    .Raw({0xc4, 0xc1, 0x7a, 0x11, 0x85})        // vmovss [r13+offset+4w], xmm0
                    .U32(f.offset + w * 4);
            else
                a.Raw({0xc4, 0x61, 0x7a, 0x10, 0x4a, Asm::B(w * 4)})  // vmovss xmm9, [rdx+4w]
                    .Raw({0xc5, 0x7a, 0x11, 0x4f, Asm::B(w * 4)});    // vmovss [rdi+4w], xmm9
        }
        f.Emit(a.Raw({0xc3}).code);  // ret
        Accept(f, "VEX scalar moves through xmm0 and xmm9");
    }
    {
        // mov ecx, w; mov eax, [rdx + rcx*4]
        Fixture f;
        Asm a;
        a.Raw({0x48, 0x8b, 0xd0});  // mov rdx, rax
        for (unsigned w = 0; w < 16; ++w)
            a.Raw({0xb9})                // mov ecx, w
                .U32(w)
                .Raw({0x8b, 0x04, 0x8a})  // mov eax, [rdx+rcx*4]
                .Raw({0x41, 0x89, 0x85})  // mov [r13+offset+4w], eax
                .U32(f.offset + w * 4);
        f.Emit(a.Raw({0xc3}).code);  // ret
        Accept(f, "source indexed by an immediate through SIB");
    }
    {
        Fixture f;
        Asm a;
        a.Raw({0x48, 0x8b, 0xd0})  // mov rdx, rax
            .Raw({0xeb, 0x02,       // jmp +2
                  0xcc, 0xcc});     // int3 padding
        for (unsigned w = 0; w < 16; ++w) {
            a.Raw({0x8b, 0x42, Asm::B(w * 4)})  // mov eax, [rdx+4w]
                .Raw({0x41, 0x89, 0x85})        // mov [r13+offset+4w], eax
                .U32(f.offset + w * 4);
            if (w == 7)
                a.Raw({0xe9})              // jmp +2
                    .U32(2)
                    .Raw({0xcc, 0xcc});    // int3 padding
        }
        f.Emit(a.Raw({0xc3}).code);  // ret
        Accept(f, "short and near jumps followed");
    }
    {
        Fixture f;
        // mov rdx, rax encoded as 89 /r: the register copy in the other direction.
        Asm a;
        a.Raw({0x48, 0x89, 0xc2});  // mov rdx, rax
        for (unsigned w = 0; w < 16; ++w)
            a.Raw({0x8b, 0x42, Asm::B(w * 4)})  // mov eax, [rdx+4w]
                .Raw({0x41, 0x89, 0x85})        // mov [r13+offset+4w], eax
                .U32(f.offset + w * 4);
        f.Emit(a.Raw({0xc3}).code);  // ret
        Accept(f, "source moved by 89 /r");
    }
    {
        Fixture f;
        f.Emit(ScalarCopy(f.offset)
                   .Raw({0x8b, 0x42, 0x3c,  // mov eax, [rdx+3Ch]
                         0xc3})             // ret
                   .code);
        Accept(f, "a read inside the matrix after the copy");
    }
    {
        Fixture f;
        f.Emit(ScalarCopy(f.offset)
                   .Raw({0x8b, 0x42, 0x40,  // mov eax, [rdx+40h]
                         0xc3})             // ret
                   .code);
        Reject(f, "a read past the matrix right after the copy");
    }
    {
        Fixture f;
        Asm a = ScalarCopy(f.offset);
        const Asm second = ScalarCopy(0x80);
        a.code.insert(a.code.end(), second.code.begin(), second.code.end());
        f.Emit(a.Raw({0xc3}).code);  // ret
        Reject(f, "two copy destinations in one method");
    }
    {
        Fixture f;
        Asm a;
        a.Raw({0x48, 0x8b, 0xd0})     // mov rdx, rax
            .Raw({0x49, 0x8d, 0xbd})  // lea rdi, [r13+offset]
            .U32(f.offset);
        for (unsigned w = 0; w < 16; ++w)
            a.Raw({0xc5, 0xfe, 0x10, 0x42, Asm::B(w * 4)})  // VEX.L1 F3 0F 10: vmovss xmm0, [rdx+4w] with L set
                .Raw({0xc5, 0xfe, 0x11, 0x47, Asm::B(w * 4)});  // VEX.L1 F3 0F 11: vmovss [rdi+4w], xmm0 with L set
        f.Emit(a.Raw({0xc3}).code);  // ret
        Reject(f, "256-bit VEX moves");
    }
    {
        Fixture f;
        Asm a;
        a.Raw({0x8b, 0xd0});  // mov edx, eax
        for (unsigned w = 0; w < 16; ++w)
            a.Raw({0x8b, 0x42, Asm::B(w * 4)})  // mov eax, [rdx+4w]
                .Raw({0x41, 0x89, 0x85})        // mov [r13+offset+4w], eax
                .U32(f.offset + w * 4);
        f.Emit(a.Raw({0xc3}).code);  // ret
        Reject(f, "a 32-bit register move of the source");
    }
    {
        Fixture f;
        f.Entry({
            0x4d, 0x8b, 0xe8,  // mov r13, r8
            0x49, 0x8b, 0xd8,  // mov rbx, r8
            0xc3,              // ret
        });
        Reject(f, "the output saved in two registers");
    }
    {
        Fixture f;
        f.Entry({
            0x49, 0x8b, 0xc8,  // mov rcx, r8
            0xc3,              // ret
        });
        Reject(f, "the output kept only in a volatile register");
    }
}

// ---- the installed game ----------------------------------------------------

struct Mapped {
    std::vector<std::uint8_t> bytes;
    std::uint64_t imageBase = 0;
};

std::uint32_t U32(const std::vector<std::uint8_t>& b, std::size_t at) {
    std::uint32_t x;
    std::memcpy(&x, b.data() + at, 4);
    return x;
}

bool MapFromFile(const std::string& path, Mapped& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (file.size() < 0x400) return false;
    const std::uint32_t nt = U32(file, 0x3C), opt = nt + 0x18;
    const std::uint32_t sizeOfImage = U32(file, opt + 0x38), sizeOfHeaders = U32(file, opt + 0x3C);
    std::memcpy(&out.imageBase, file.data() + opt + 0x18, 8);
    out.bytes.assign(sizeOfImage, 0);
    std::memcpy(out.bytes.data(), file.data(), sizeOfHeaders);
    std::uint16_t nsec, optSize;
    std::memcpy(&nsec, file.data() + nt + 6, 2);
    std::memcpy(&optSize, file.data() + nt + 0x14, 2);
    for (std::uint16_t i = 0; i < nsec; ++i) {
        const std::uint32_t s = opt + optSize + i * 40u;
        const std::uint32_t vsize = U32(file, s + 8), rva = U32(file, s + 12), rawSize = U32(file, s + 16), raw = U32(file, s + 20);
        const std::uint32_t n = rawSize < vsize ? rawSize : vsize;
        if (raw + n > file.size() || rva + n > sizeOfImage) return false;
        std::memcpy(out.bytes.data() + rva, file.data() + raw, n);
    }
    return true;
}

void InstalledGame(const std::string& path) {
    std::printf("The installed %s\n", path.c_str());
    Mapped img;
    CHECK(MapFromFile(path, img));
    if (img.bytes.empty()) return;
    const auto t0 = std::chrono::steady_clock::now();
    const auto r = ace_ht::builds::Resolve(img.bytes.data(), img.bytes.size(), img.imageBase, kClasses);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    if (!r.found) std::printf("  failed after %lld ms: %s\n", static_cast<long long>(ms), r.why.c_str());
    CHECK(r.found.has_value());
    if (!r.found) return;
    std::printf("  resolved in %lld ms: slot %u, transform at output +0x%X\n", static_cast<long long>(ms), r.found->slot, r.found->transformOffset);
    for (const auto& c : r.found->cameras) std::printf("  %s vtable 0x%X, slot holds 0x%X\n", c.name.c_str(), c.vtable, c.function);
}

}  // namespace

int main() {
    SyntheticImages();
    CopyForms();
    const char* exe = std::getenv("ACE_GAME_EXE");
    if (exe == nullptr || *exe == '\0') std::printf("ACE_GAME_EXE is not set: the real-image check did not run.\n");
    else InstalledGame(exe);
    std::printf("%d failures\n", ace_test::g_failures);
    return ace_test::g_failures ? 1 : 0;
}
