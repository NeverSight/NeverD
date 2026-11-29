//===- RISCVPack.inc - Assembled Zbkb test instructions ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

namespace pack_fixture {
constexpr uint32_t Pack = 0x08b54533;          // pack a0,a0,a1
constexpr uint32_t PackH = 0x08b57533;         // packh a0,a0,a1
constexpr uint32_t PackW = 0x08b5453b;         // packw a0,a0,a1
constexpr uint32_t PackIntoHigh = 0x08b545b3;  // pack a1,a0,a1
constexpr uint32_t PackZeroHigh = 0x08054533;  // pack a0,a0,zero
constexpr uint32_t PackWZeroHigh = 0x0805453b; // packw a0,a0,zero
constexpr uint32_t PackHZeroLow = 0x08b07533;  // packh a0,zero,a1
constexpr uint32_t PackDiscard = 0x08b54033;   // pack zero,a0,a1
constexpr uint32_t Brev8 = 0x68755513;         // brev8 a0,a0
constexpr uint32_t Zip = 0x08f51513;           // zip a0,a0
constexpr uint32_t Unzip = 0x08f55513;         // unzip a0,a0
constexpr uint32_t ZipToA1 = 0x08f51593;       // zip a1,a0
constexpr uint32_t Brev8Discard = 0x68755013;  // brev8 zero,a0
constexpr uint32_t ReservedBrev = 0x68655513;  // different GREVI immediate
constexpr uint32_t ReservedZip = 0x08e51513;   // different SHFLI immediate
constexpr uint32_t ReservedUnzip = 0x08e55513;
} // namespace pack_fixture
