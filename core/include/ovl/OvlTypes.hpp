#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ovl {

// Magic at byte 0 of every RCT3 OVL: 'F' 'G' 'R' 'K' little-endian = 0x4B524746.
inline constexpr std::uint32_t kOvlMagic = 0x4B524746u;

// RCT3 OVLs come paired: <name>.common.ovl + <name>.unique.ovl. The legacy
// OVLReader uses an int [0,1] to address them; we use a strong enum.
enum class OvlSide : std::uint32_t {
    Common = 0,
    Unique = 1,
};

inline const char* side_name(OvlSide s) {
    return s == OvlSide::Common ? "common" : "unique";
}

struct Reference {
    std::uint16_t length;
    std::string   file;
};

struct Loader {
    std::string   loader;
    std::string   name;
    std::uint32_t type;
    std::string   tag;
};

struct Block {
    std::uint32_t size;
    std::uint64_t position;          // absolute file offset
    std::uint32_t internal_offset;
};

struct Chunk {
    std::uint32_t      num_blocks;
    std::vector<Block> blocks;
};

struct SymbolString {
    std::uint64_t pos;
    std::uint32_t internal_offset;
    std::string   data;
};

struct SymbolStruct {
    std::uint32_t stringpointer;
    std::uint32_t datapointer;
    // +8 u16: 1 when a loader reference owns the symbol (data = loader
    // object), 0 for plain data symbols (`:flt`, `:int`). Exact over the
    // whole install (docs §21.1).
    std::uint16_t ispointer;
    // +0xA u16: side-stream id the game checks before handing out the
    // symbol; 0xFFFF = none on v5, 0 = none on v1/v4.
    std::uint16_t side_stream;
    std::uint32_t hash;               // +0xC, v4/v5 only (v1 entries are 12 B)
    std::uint32_t internal_offset;
};

struct LoadReference {
    std::uint32_t loadernumber;
    std::uint32_t datapointer;
    std::uint16_t extradata_count;    // +8: {u32 size, bytes} records in the extra-data stream
    std::uint16_t side_stream;        // +0xA: side-stream id (0 almost everywhere)
    std::uint32_t symbolstructpointer;
    std::uint32_t num_symbolsresolve;
    std::uint32_t internal_offset;
};

// One "extra data" chunk of a loader: a {u32 size, bytes} record in the stream
// that follows the relocation table (docs §4.1). The loader-reference list
// consumes that stream in order, `extradata_count` chunks per loader; the bytes
// are not part of any relocatable block, so they are addressed by absolute
// file position rather than by internal offset.
struct ExtraChunk {
    std::uint64_t position;   // absolute file offset of the first byte of data
    std::uint32_t size;       // byte count
};

struct SymbolResolve {
    std::uint32_t pointer;
    std::uint32_t stringpointer;
    std::uint32_t loadpointer;
    std::uint32_t stringhash;
    std::uint32_t internal_offset;
};

struct LinkedFiles {
    LoadReference loaderreference;
    SymbolStruct  symbolresolve;
};

struct PreResolved {
    std::uint32_t offset;
    std::string   name;
    std::uint32_t size;
    std::uint32_t count1;
    std::uint32_t count2;
    std::uint32_t count3;
};

struct PositionReturn {
    OvlSide       currentOVL = OvlSide::Common;
    std::uint64_t position   = static_cast<std::uint64_t>(-1);
    bool          found      = false;
};

}  // namespace ovl
