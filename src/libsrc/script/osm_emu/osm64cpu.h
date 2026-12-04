// Portable x86-64 interpreter for Thief Gold Remastered's script modules
// (Nightdive's: the game's Looking Glass scripts compiled as 64-bit Windows
// DLLs, *-windows-x86_64.dll). The 32-bit one (osm32cpu) runs the original
// game's; this one the same scripts built for x64. Its memory is osm32's: the
// module and everything it is given are kept below 4 GB, so a guest address
// is 32 bits wide whatever the code's own pointers are (a higher one faults).
#ifndef __OSM64CPU_H
#define __OSM64CPU_H

#include <osm_emu/osm32cpu.h>

#pragma pack(push, 8)
#include <stdint.h>
#include <string>
#pragma pack(pop)

namespace osm64
{

using osm32::cMemory;

enum eRegister
{
   kRax, kRcx, kRdx, kRbx, kRsp, kRbp, kRsi, kRdi,
   kR8, kR9, kR10, kR11, kR12, kR13, kR14, kR15,
   kRegisterCount
};

enum eFlag
{
   kCF = 1u << 0,
   kPF = 1u << 2,
   kAF = 1u << 4,
   kZF = 1u << 6,
   kSF = 1u << 7,
   kTF = 1u << 8,
   kIF = 1u << 9,
   kDF = 1u << 10,
   kOF = 1u << 11,
};

struct sState
{
   uint64_t r[kRegisterCount];
   uint64_t rip;
   uint32_t flags;
   uint8_t xmm[16][16];
   uint32_t mxcsr;
   uint64_t fsBase, gsBase;   // GS: the thread's TEB, as Windows has it
   double x87[8];             // the stack: x87[depth - 1] its top
   unsigned x87Depth;
   uint16_t x87Status, x87Control;
   sState();
};

// calls into the host: a guest address that is a host function (an import,
// a proxy's method), run by the host when the guest gets there
class iHost
{
public:
   virtual ~iHost() {}
   virtual bool Handles(uint64_t address) const = 0;
   virtual bool Invoke(uint64_t address, sState *state, cMemory *memory,
                       std::string *error) = 0;
};

class cCpu
{
public:
   enum eRunResult
   {
      kRunStopped,
      kRunFault,
      kRunLimit
   };

   cCpu();

   cMemory &Memory() { return m_memory; }
   const cMemory &Memory() const { return m_memory; }
   sState &State() { return m_state; }
   const sState &State() const { return m_state; }
   void SetHost(iHost *host) { m_host = host; }

   bool Push(uint64_t value, std::string *error);
   bool Pop(uint64_t *value, std::string *error);

   bool Step(std::string *error);
   // until RIP is stopAddress (a return to it), or a fault, or the limit
   eRunResult Run(uint64_t stopAddress, uint64_t instructionLimit,
                  std::string *error);

   uint64_t Instructions() const { return m_instructions; }

private:
   struct sOperand
   {
      bool isRegister;
      unsigned reg;
      uint64_t address;    // (RIP-relative: its displacement until resolved)
      bool ripRelative;
   };

   // the instruction being decoded
   struct sDecode
   {
      uint64_t start;
      unsigned opsize;     // 1, 2, 4, 8 (bytes)
      bool rex, rexW, rexR, rexX, rexB;
      bool opsizePrefix, addrsizePrefix;
      uint8_t repPrefix;   // 0, 0xF2, 0xF3
      uint64_t segment;    // FS's or GS's base, else 0
   };

   bool Fetch8(uint8_t *v, std::string *error);
   bool Fetch16(uint16_t *v, std::string *error);
   bool Fetch32(uint32_t *v, std::string *error);
   bool Fetch64(uint64_t *v, std::string *error);
   bool FetchImm(unsigned size, uint64_t *v, std::string *error);   // sign-extended to 64 from up to 4 bytes

   bool DecodeModRM(const sDecode &d, uint8_t modrm, sOperand *o,
                    unsigned *reg, std::string *error);
   uint64_t Address(const sDecode &d, const sOperand &o) const;

   bool ReadMem(uint64_t address, unsigned size, uint64_t *value, std::string *error) const;
   bool WriteMem(uint64_t address, unsigned size, uint64_t value, std::string *error);
   bool ReadBytes(uint64_t address, uint8_t *out, unsigned size, std::string *error) const;
   bool WriteBytes(uint64_t address, const uint8_t *in, unsigned size, std::string *error);

   uint64_t GetReg(unsigned reg, unsigned size, bool rex) const;
   void SetReg(unsigned reg, unsigned size, bool rex, uint64_t value);
   bool ReadOp(const sDecode &d, const sOperand &o, unsigned size, uint64_t *v, std::string *error);
   bool WriteOp(const sDecode &d, const sOperand &o, unsigned size, uint64_t v, std::string *error);

   uint64_t Alu(unsigned op, unsigned size, uint64_t a, uint64_t b);   // ADD OR ADC SBB AND SUB XOR CMP
   void LogicFlags(unsigned size, uint64_t result);
   uint64_t Shift(unsigned op, unsigned size, uint64_t value, unsigned count);
   bool Condition(unsigned cc) const;

   bool ExecuteTwoByte(sDecode &d, std::string *error);
   bool ExecuteSse(sDecode &d, uint8_t op, std::string *error);
   bool ExecuteX87(sDecode &d, uint8_t op, std::string *error);
   bool StringOp(sDecode &d, uint8_t op, std::string *error);

   cMemory m_memory;
   sState m_state;
   iHost *m_host;
   uint64_t m_instructions;
};

} // namespace osm64

#endif // __OSM64CPU_H
