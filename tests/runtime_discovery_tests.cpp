// SPDX-License-Identifier: MIT
// Copyright (c) 2026 itsloopyo
#include "builds/runtime_discovery.h"
#include <cstring>
#include <iostream>
#include <vector>

namespace {
using ace_ht::builds::DiscoveredCamera;
int checks = 0;
int failures = 0;
void Check(bool ok, const char* name) {
    ++checks;
    if (!ok) { ++failures; std::cerr << "FAIL: " << name << '\n'; }
}
struct Fixture {
    std::uint32_t shift;
    std::uintptr_t base;
    std::vector<std::uint8_t> data;
    std::uint32_t text, rdata, writable, pdata;
    unsigned slot, offset;
    template<class T> void Put(std::uint32_t at, T value) { std::memcpy(data.data() + at, &value, sizeof(value)); }
    void Bytes(std::uint32_t at, std::initializer_list<std::uint8_t> bytes) { std::copy(bytes.begin(), bytes.end(), data.begin() + at); }
    std::uint32_t Body(unsigned i) const { return text + 0x1000 + i * 0x800; }
    std::uint32_t Table(unsigned i) const { return rdata + 0x108 + i * 0x100; }
    std::uint32_t Unwind(unsigned i) const { return rdata + 0x1000 + i * 0x40; }
    std::uint32_t Code(unsigned i) const { return Body(i) + 0x200; }
    Fixture(std::uint32_t delta = 0, std::uintptr_t address = 0x140000000ull,
            unsigned method = 2, unsigned field = 0x2c, bool alias = false)
        : shift(delta), base(address), data(0x12000 + delta), text(0x1000 + delta),
          rdata(0x8000 + delta), writable(0xe000 + delta), pdata(0x10000 + delta), slot(method), offset(field) {
        Put<std::uint16_t>(0, 0x5a4d); Put<std::uint32_t>(0x3c, 0x80);
        Put<std::uint32_t>(0x80, 0x4550); Put<std::uint16_t>(0x84, 0x8664);
        Put<std::uint16_t>(0x86, 4); Put<std::uint16_t>(0x94, 240);
        Put<std::uint16_t>(0x98, 0x20b); Put<std::uint32_t>(0xd0, static_cast<std::uint32_t>(data.size()));
        Put<std::uint32_t>(0x120, pdata); Put<std::uint32_t>(0x124, 5 * 24);
        Section(0, ".text", text, 0x6000, 0x60000020);
        Section(1, ".rdata", rdata, 0x6000, 0x40000040);
        Section(2, ".data", writable, 0x2000, 0xc0000040);
        Section(3, ".pdata", pdata, 0x1000, 0x40000040);
        data[text + 0x20] = 0xc3;
        for (unsigned i = 0; i < 5; ++i) {
            const auto descriptor = writable + 0x100 + i * 0x100;
            const auto name = std::string(".?AV") + ace_ht::builds::kCameraNames[i] + "@@";
            std::memcpy(data.data() + descriptor + 16, name.c_str(), name.size() + 1);
            const auto col = rdata + 0x800 + i * 0x20;
            Put<std::uint32_t>(col, 1); Put<std::uint32_t>(col + 12, descriptor); Put<std::uint32_t>(col + 20, col);
            Put<std::uint64_t>(Table(i) - 8, base + col);
            for (unsigned j = 0; j < 6; ++j) Put<std::uint64_t>(Table(i) + j * 8, base + text + 0x20);
            Put<std::uint64_t>(Table(i) + slot * 8, base + text + 0x100 + i * 8);
            const auto thunk = text + 0x100 + i * 8;
            data[thunk] = 0xe9; Put<std::int32_t>(thunk + 1, static_cast<std::int32_t>(Body(i) - thunk - 5));
            Function(i * 2, Body(i), Body(i) + 0x20, Unwind(i));
            Function(i * 2 + 1, Code(i), Code(i) + 0x180, Unwind(i) + 8);
            data[Unwind(i)] = 1;
            data[Unwind(i) + 8] = 0x21;
            Put<std::uint32_t>(Unwind(i) + 12, Body(i));
            Put<std::uint32_t>(Unwind(i) + 16, Body(i) + 0x20);
            Put<std::uint32_t>(Unwind(i) + 20, Unwind(i));
            Bytes(Body(i), {0x4d, 0x8b, 0xe8, 0xc3});
            Copy(i, alias);
        }
    }
    void Section(unsigned i, const char* name, std::uint32_t at, std::uint32_t size, std::uint32_t flags) {
        const auto header = 0x188 + i * 40;
        std::memcpy(data.data() + header, name, std::strlen(name));
        Put(header + 8, size); Put(header + 12, at); Put(header + 36, flags);
    }
    void Function(unsigned i, std::uint32_t begin, std::uint32_t end, std::uint32_t unwind) {
        Put(pdata + i * 12, begin); Put(pdata + i * 12 + 4, end); Put(pdata + i * 12 + 8, unwind);
    }
    void Copy(unsigned i, bool alias, unsigned words = 16) {
        auto at = Code(i);
        std::fill(data.begin() + at, data.begin() + at + 0x180, std::uint8_t{0xcc});
        if (alias) { Bytes(at, {0x49, 0x8d, 0xbd}); Put(at + 3, offset); at += 7; }
        Bytes(at, {0x48, 0x8b, 0xd0}); at += 3;
        for (unsigned word = 0; word < words; ++word) {
            Bytes(at, {0x8b, 0x42, static_cast<std::uint8_t>(word * 4)}); at += 3;
            if (alias) { Bytes(at, {0x89, 0x47, static_cast<std::uint8_t>(word * 4)}); at += 3; }
            else { Bytes(at, {0x41, 0x89, 0x85}); Put(at + 3, offset + word * 4); at += 7; }
        }
        data[at] = 0xc3;
    }
    bool Discover(DiscoveredCamera& result, std::string& reason) const {
        return ace_ht::builds::DiscoverCamera(data.data(), data.size(), base, result, reason);
    }
};
void Accept(Fixture& fixture, const char* name) {
    DiscoveredCamera result{}; std::string reason;
    const bool ok = fixture.Discover(result, reason);
    if (!ok) std::cerr << reason << '\n';
    Check(ok, name);
    Check(result.slot == fixture.slot && result.transformOffset == fixture.offset, "derived slot and field");
    for (unsigned i = 0; i < 5; ++i) Check(result.vtables[i] == fixture.Table(i), "derived vtable");
}
void Reject(Fixture& fixture, const char* name) {
    DiscoveredCamera result{}; result.slot = 99; std::string reason;
    Check(!fixture.Discover(result, reason), name);
    Check(!reason.empty(), "diagnostic on rejection");
    Check(result.slot == 99, "rejection leaves result untouched");
}
}
int main() {
    Fixture original; Accept(original, "scalar copy");
    Fixture moved(0x5000, 0x7ff612340000ull, 4, 0x120, true); Accept(moved, "relocated image, moved slot and output, aliased copy");
    Fixture changed; changed.offset = 0x40; changed.Copy(4, false); Reject(changed, "one camera disagrees");
    Fixture shortCopy; shortCopy.Copy(2, false, 15); Reject(shortCopy, "incomplete matrix copy");
    Fixture longCopy; longCopy.Copy(2, false, 17); Reject(longCopy, "longer structure copy is not a matrix");
    Fixture doubleCopy; doubleCopy.data[doubleCopy.Code(0) + 6] = 0x49; Reject(doubleCopy, "64-bit element store rejected");
    Fixture missing; missing.data[missing.writable + 0x110] = 'X'; Reject(missing, "missing RTTI name");
    Fixture ambiguous;
    for (unsigned i = 0; i < 5; ++i) ambiguous.Put<std::uint64_t>(ambiguous.Table(i) + 3 * 8, ambiguous.base + ambiguous.Body(i));
    Reject(ambiguous, "two matching virtual slots");
    Fixture duplicate; duplicate.Put<std::uint64_t>(duplicate.rdata + 0x5000, duplicate.base + duplicate.rdata + 0x800);
    duplicate.Put<std::uint64_t>(duplicate.rdata + 0x5008, duplicate.base + duplicate.Body(0)); Reject(duplicate, "duplicate primary RTTI table");
    Fixture detached; detached.data[detached.Unwind(2) + 8] = 1; Reject(detached, "unrelated adjacent code cannot validate camera");
    Fixture cycle; cycle.Put<std::int32_t>(cycle.text + 0x101, -5); Reject(cycle, "cyclic entry thunk");
    Fixture unwind; unwind.Put<std::uint32_t>(unwind.Unwind(0) + 12, 0); Reject(unwind, "invalid unwind parent");
    Fixture wrongSource; wrongSource.data[wrongSource.Code(0) + 3 + 2] = 4; Reject(wrongSource, "source words must start at zero");
    Fixture wrongRegister; wrongRegister.data[wrongRegister.Body(0) + 2] = 0xe9; Reject(wrongRegister, "output must originate in r8");
    Fixture outside; outside.Put<std::uint64_t>(outside.Table(0) + 16, outside.base + outside.writable); Reject(outside, "non-executable virtual target");
    Fixture truncated; truncated.data.resize(0x100); Reject(truncated, "truncated PE image");
    Fixture wrongBase; wrongBase.base += 0x100000; Reject(wrongBase, "incorrect relocation base");
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
