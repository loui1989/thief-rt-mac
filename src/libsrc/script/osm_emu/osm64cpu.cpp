// Portable x86-64 interpreter for Thief Gold Remastered's script modules.
// (See osm64cpu.h.) The instructions a Visual C++ 2019+ build uses for its
// code and its static runtime: the integer set, scalar and packed SSE/SSE2
// (its floating point), and the x87 the runtime's maths falls back to. CPUID
// says SSE2 and no more, so the runtime keeps to those paths (no AVX, SSE4).

#include <osm_emu/osm64cpu.h>

#pragma pack(push, 8)
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <limits>
#pragma pack(pop)

namespace osm64
{

namespace
{

bool Fail(std::string *error, const char *message)
{
   if (error)
      *error = message;
   return false;
}

bool FailAt(std::string *error, const char *message, uint64_t address, unsigned op = 0x100)
{
   if (error)
   {
      char text[160];
      if (op < 0x100)
         snprintf(text, sizeof(text), "%s 0x%02x at 0x%08llx", message, op,
                  static_cast<unsigned long long>(address));
      else
         snprintf(text, sizeof(text), "%s at 0x%08llx", message,
                  static_cast<unsigned long long>(address));
      *error = text;
   }
   return false;
}

inline uint64_t Mask(unsigned size)
{
   return size >= 8 ? ~0ull : (1ull << (size * 8)) - 1;
}

inline uint64_t SignBit(unsigned size)
{
   return 1ull << (size * 8 - 1);
}

inline int64_t SignExtend(uint64_t value, unsigned size)
{
   switch (size)
   {
      case 1: return static_cast<int8_t>(value);
      case 2: return static_cast<int16_t>(value);
      case 4: return static_cast<int32_t>(value);
      default: return static_cast<int64_t>(value);
   }
}

inline bool Parity(uint64_t value)
{
   uint8_t v = static_cast<uint8_t>(value);
   v ^= v >> 4;
   v ^= v >> 2;
   v ^= v >> 1;
   return (v & 1) == 0;
}

inline float XmmF(const uint8_t *x, int i) { float f; memcpy(&f, x + 4 * i, 4); return f; }
inline void SetXmmF(uint8_t *x, int i, float f) { memcpy(x + 4 * i, &f, 4); }
inline double XmmD(const uint8_t *x, int i) { double d; memcpy(&d, x + 8 * i, 8); return d; }
inline void SetXmmD(uint8_t *x, int i, double d) { memcpy(x + 8 * i, &d, 8); }
inline uint64_t XmmQ(const uint8_t *x, int i) { uint64_t v; memcpy(&v, x + 8 * i, 8); return v; }
inline void SetXmmQ(uint8_t *x, int i, uint64_t v) { memcpy(x + 8 * i, &v, 8); }
inline uint32_t XmmD32(const uint8_t *x, int i) { uint32_t v; memcpy(&v, x + 4 * i, 4); return v; }
inline void SetXmmD32(uint8_t *x, int i, uint32_t v) { memcpy(x + 4 * i, &v, 4); }
inline uint16_t XmmW(const uint8_t *x, int i) { uint16_t v; memcpy(&v, x + 2 * i, 2); return v; }
inline void SetXmmW(uint8_t *x, int i, uint16_t v) { memcpy(x + 2 * i, &v, 2); }

// SSE's conversion to an integer: rounded (by MXCSR) or truncated; NaN or out
// of range the "integer indefinite" (the lowest value)
int64_t SseToInt(double value, bool truncate, uint32_t mxcsr, bool wide)
{
   const double lo = wide ? -9223372036854775808.0 : -2147483648.0;
   const double hi = wide ? 9223372036854775808.0 : 2147483648.0;
   const int64_t indefinite = wide ? std::numeric_limits<int64_t>::min()
                                   : static_cast<int64_t>(std::numeric_limits<int32_t>::min());
   if (value != value)
      return indefinite;
   double r;
   if (truncate)
      r = trunc(value);
   else
      switch ((mxcsr >> 13) & 3)
      {
         case 0: r = nearbyint(value); break;   // (the host's default: nearest even)
         case 1: r = floor(value); break;
         case 2: r = ceil(value); break;
         default: r = trunc(value); break;
      }
   if (r < lo || r >= hi)
      return indefinite;
   return static_cast<int64_t>(r);
}

} // namespace

sState::sState()
{
   memset(r, 0, sizeof(r));
   rip = 0;
   flags = 0x202;
   memset(xmm, 0, sizeof(xmm));
   mxcsr = 0x1f80;
   fsBase = gsBase = 0;
   memset(x87, 0, sizeof(x87));
   x87Depth = 0;
   x87Status = 0;
   x87Control = 0x27f;
}

cCpu::cCpu()
 : m_host(0),
   m_instructions(0)
{
}

// ---- memory --------------------------------------------------------------

bool cCpu::ReadMem(uint64_t address, unsigned size, uint64_t *value, std::string *error) const
{
   if (address >> 32)
      return FailAt(error, "guest read above 4 GB", address);
   const uint32_t a = static_cast<uint32_t>(address);
   switch (size)
   {
      case 1: { uint8_t v; if (!m_memory.Read8(a, &v, error)) return false; *value = v; return true; }
      case 2: { uint16_t v; if (!m_memory.Read16(a, &v, error)) return false; *value = v; return true; }
      case 4: { uint32_t v; if (!m_memory.Read32(a, &v, error)) return false; *value = v; return true; }
      default: return m_memory.Read64(a, value, error);
   }
}

bool cCpu::WriteMem(uint64_t address, unsigned size, uint64_t value, std::string *error)
{
   if (address >> 32)
      return FailAt(error, "guest write above 4 GB", address);
   const uint32_t a = static_cast<uint32_t>(address);
   switch (size)
   {
      case 1: return m_memory.Write8(a, static_cast<uint8_t>(value), error);
      case 2: return m_memory.Write16(a, static_cast<uint16_t>(value), error);
      case 4: return m_memory.Write32(a, static_cast<uint32_t>(value), error);
      default: return m_memory.Write64(a, value, error);
   }
}

bool cCpu::ReadBytes(uint64_t address, uint8_t *out, unsigned size, std::string *error) const
{
   for (unsigned i = 0; i < size; i += 8)
   {
      uint64_t v;
      const unsigned n = size - i >= 8 ? 8 : size - i;
      if (!ReadMem(address + i, n == 8 ? 8 : n == 4 ? 4 : n == 2 ? 2 : 1, &v, error))
         return false;
      memcpy(out + i, &v, n);
   }
   return true;
}

bool cCpu::WriteBytes(uint64_t address, const uint8_t *in, unsigned size, std::string *error)
{
   for (unsigned i = 0; i < size; i += 8)
   {
      uint64_t v = 0;
      const unsigned n = size - i >= 8 ? 8 : size - i;
      memcpy(&v, in + i, n);
      if (!WriteMem(address + i, n == 8 ? 8 : n == 4 ? 4 : n == 2 ? 2 : 1, v, error))
         return false;
   }
   return true;
}

bool cCpu::Push(uint64_t value, std::string *error)
{
   m_state.r[kRsp] -= 8;
   return WriteMem(m_state.r[kRsp], 8, value, error);
}

bool cCpu::Pop(uint64_t *value, std::string *error)
{
   if (!ReadMem(m_state.r[kRsp], 8, value, error))
      return false;
   m_state.r[kRsp] += 8;
   return true;
}

// ---- fetch and decode ----------------------------------------------------

bool cCpu::Fetch8(uint8_t *v, std::string *error)
{
   if (m_state.rip >> 32)
      return FailAt(error, "guest code above 4 GB", m_state.rip);
   if (!m_memory.Fetch8(static_cast<uint32_t>(m_state.rip), v, error))
      return false;
   ++m_state.rip;
   return true;
}

bool cCpu::Fetch16(uint16_t *v, std::string *error)
{
   uint8_t a, b;
   if (!Fetch8(&a, error) || !Fetch8(&b, error))
      return false;
   *v = static_cast<uint16_t>(a | (b << 8));
   return true;
}

bool cCpu::Fetch32(uint32_t *v, std::string *error)
{
   uint16_t a, b;
   if (!Fetch16(&a, error) || !Fetch16(&b, error))
      return false;
   *v = a | (static_cast<uint32_t>(b) << 16);
   return true;
}

bool cCpu::Fetch64(uint64_t *v, std::string *error)
{
   uint32_t a, b;
   if (!Fetch32(&a, error) || !Fetch32(&b, error))
      return false;
   *v = a | (static_cast<uint64_t>(b) << 32);
   return true;
}

// an immediate of 'size' bytes (1, 2 or 4: an operand of 8 has 4, sign
// extended), sign-extended to 64 bits
bool cCpu::FetchImm(unsigned size, uint64_t *v, std::string *error)
{
   if (size == 1)
   {
      uint8_t b;
      if (!Fetch8(&b, error)) return false;
      *v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(b)));
      return true;
   }
   if (size == 2)
   {
      uint16_t w;
      if (!Fetch16(&w, error)) return false;
      *v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(w)));
      return true;
   }
   uint32_t d;
   if (!Fetch32(&d, error)) return false;
   *v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(d)));
   return true;
}

bool cCpu::DecodeModRM(const sDecode &d, uint8_t modrm, sOperand *o,
                       unsigned *reg, std::string *error)
{
   const unsigned mod = modrm >> 6;
   const unsigned rm = modrm & 7;
   *reg = ((modrm >> 3) & 7) | (d.rexR ? 8 : 0);
   o->ripRelative = false;
   if (mod == 3)
   {
      o->isRegister = true;
      o->reg = rm | (d.rexB ? 8 : 0);
      o->address = 0;
      return true;
   }
   o->isRegister = false;
   o->reg = 0;
   uint64_t address = 0;
   if (rm == 4)
   {
      uint8_t sib;
      if (!Fetch8(&sib, error)) return false;
      const unsigned scale = sib >> 6;
      const unsigned index = ((sib >> 3) & 7) | (d.rexX ? 8 : 0);
      const unsigned base = (sib & 7) | (d.rexB ? 8 : 0);
      if (index != 4)
         address += m_state.r[index] << scale;
      if ((sib & 7) == 5 && mod == 0)
      {
         uint64_t disp;
         if (!FetchImm(4, &disp, error)) return false;
         address += disp;
      }
      else
         address += m_state.r[base];
   }
   else if (rm == 5 && mod == 0)
   {
      uint64_t disp;
      if (!FetchImm(4, &disp, error)) return false;
      o->ripRelative = true;
      o->address = disp;   // (from the instruction's end: Address())
      return true;
   }
   else
      address = m_state.r[rm | (d.rexB ? 8 : 0)];
   if (mod == 1)
   {
      uint64_t disp;
      if (!FetchImm(1, &disp, error)) return false;
      address += disp;
   }
   else if (mod == 2)
   {
      uint64_t disp;
      if (!FetchImm(4, &disp, error)) return false;
      address += disp;
   }
   if (d.addrsizePrefix)
      address &= 0xffffffffull;
   o->address = address;
   return true;
}

// a memory operand's address (RIP-relative: from the end of the instruction,
// so only once all of it is fetched -- its immediates too)
uint64_t cCpu::Address(const sDecode &d, const sOperand &o) const
{
   uint64_t a = o.ripRelative ? m_state.rip + o.address : o.address;
   return a + d.segment;
}

uint64_t cCpu::GetReg(unsigned reg, unsigned size, bool rex) const
{
   if (size == 1 && !rex && reg >= 4 && reg < 8)
      return (m_state.r[reg - 4] >> 8) & 0xff;   // AH CH DH BH
   return m_state.r[reg] & Mask(size);
}

void cCpu::SetReg(unsigned reg, unsigned size, bool rex, uint64_t value)
{
   if (size == 1)
   {
      if (!rex && reg >= 4 && reg < 8)
         m_state.r[reg - 4] = (m_state.r[reg - 4] & ~0xff00ull) | ((value & 0xff) << 8);
      else
         m_state.r[reg] = (m_state.r[reg] & ~0xffull) | (value & 0xff);
   }
   else if (size == 2)
      m_state.r[reg] = (m_state.r[reg] & ~0xffffull) | (value & 0xffff);
   else if (size == 4)
      m_state.r[reg] = value & 0xffffffffull;   // (zero-extended)
   else
      m_state.r[reg] = value;
}

bool cCpu::ReadOp(const sDecode &d, const sOperand &o, unsigned size, uint64_t *v, std::string *error)
{
   if (o.isRegister)
   {
      *v = GetReg(o.reg, size, d.rex);
      return true;
   }
   return ReadMem(Address(d, o), size, v, error);
}

bool cCpu::WriteOp(const sDecode &d, const sOperand &o, unsigned size, uint64_t v, std::string *error)
{
   if (o.isRegister)
   {
      SetReg(o.reg, size, d.rex, v);
      return true;
   }
   return WriteMem(Address(d, o), size, v & Mask(size), error);
}

// ---- arithmetic ----------------------------------------------------------

void cCpu::LogicFlags(unsigned size, uint64_t result)
{
   result &= Mask(size);
   uint32_t f = m_state.flags & ~(kCF | kPF | kAF | kZF | kSF | kOF);
   if (!result) f |= kZF;
   if (result & SignBit(size)) f |= kSF;
   if (Parity(result)) f |= kPF;
   m_state.flags = f;
}

// op: 0 ADD 1 OR 2 ADC 3 SBB 4 AND 5 SUB 6 XOR 7 CMP (the result: CMP's too)
uint64_t cCpu::Alu(unsigned op, unsigned size, uint64_t a, uint64_t b)
{
   const uint64_t m = Mask(size), s = SignBit(size);
   a &= m;
   b &= m;
   uint64_t r;
   bool cf = false, of = false;
   const bool carry = (m_state.flags & kCF) != 0;
   switch (op)
   {
      case 0: r = (a + b) & m; cf = r < a; of = ((a ^ r) & (b ^ r) & s) != 0; break;
      case 2:
         r = (a + b + (carry ? 1 : 0)) & m;
         cf = carry ? r <= a : r < a;
         of = ((a ^ r) & (b ^ r) & s) != 0;
         break;
      case 3:
         r = (a - b - (carry ? 1 : 0)) & m;
         cf = carry ? a <= b : a < b;
         of = ((a ^ b) & (a ^ r) & s) != 0;
         break;
      case 5: case 7: r = (a - b) & m; cf = a < b; of = ((a ^ b) & (a ^ r) & s) != 0; break;
      case 1: r = a | b; break;
      case 4: r = a & b; break;
      default: r = a ^ b; break;
   }
   uint32_t f = m_state.flags & ~(kCF | kPF | kAF | kZF | kSF | kOF);
   if (cf) f |= kCF;
   if (of) f |= kOF;
   if (!r) f |= kZF;
   if (r & s) f |= kSF;
   if (Parity(r)) f |= kPF;
   if ((op == 0 || op == 2 || op == 3 || op == 5 || op == 7) && ((a ^ b ^ r) & 0x10)) f |= kAF;
   m_state.flags = f;
   return r;
}

// op: 0 ROL 1 ROR 2 RCL 3 RCR 4 SHL 5 SHR 6 SAL 7 SAR
uint64_t cCpu::Shift(unsigned op, unsigned size, uint64_t value, unsigned count)
{
   const unsigned bits = size * 8;
   count &= size == 8 ? 63 : 31;
   const uint64_t m = Mask(size), s = SignBit(size);
   value &= m;
   if (!count)
      return value;
   uint64_t r = value;
   uint32_t f = m_state.flags;
   switch (op)
   {
      case 0: case 1:
      {
         const unsigned c = count % bits;
         if (op == 0)
            r = c ? ((value << c) | (value >> (bits - c))) & m : value;
         else
            r = c ? ((value >> c) | (value << (bits - c))) & m : value;
         f &= ~(kCF | kOF);
         if (op == 0)
         {
            if (r & 1) f |= kCF;
            if (((r & s) != 0) != ((r & 1) != 0)) f |= kOF;
         }
         else
         {
            if (r & s) f |= kCF;
            if (((r ^ (r << 1)) & s) != 0) f |= kOF;
         }
         m_state.flags = f;
         return r;
      }
      case 2: case 3:
      {
         unsigned c = count % (bits + 1);
         bool cf = (f & kCF) != 0;
         for (unsigned i = 0; i < c; ++i)
         {
            if (op == 2)
            {
               const bool out = (r & s) != 0;
               r = ((r << 1) | (cf ? 1 : 0)) & m;
               cf = out;
            }
            else
            {
               const bool out = (r & 1) != 0;
               r = (r >> 1) | (cf ? s : 0);
               cf = out;
            }
         }
         f &= ~(kCF | kOF);
         if (cf) f |= kCF;
         if (op == 2 ? (((r & s) != 0) != cf) : (((r ^ (r << 1)) & s) != 0)) f |= kOF;
         m_state.flags = f;
         return r;
      }
      case 4: case 6:
      {
         const bool cf = count <= bits ? ((value >> (bits - count)) & 1) != 0 : false;
         r = count < 64 ? (value << count) & m : 0;
         LogicFlags(size, r);
         if (cf) m_state.flags |= kCF;
         if (((r & s) != 0) != cf) m_state.flags |= kOF;
         return r;
      }
      case 5:
      {
         const bool cf = ((value >> (count - 1)) & 1) != 0;
         r = value >> count;
         LogicFlags(size, r);
         if (cf) m_state.flags |= kCF;
         if (value & s) m_state.flags |= kOF;   // (a count of 1: the sign before)
         return r;
      }
      default:
      {
         const int64_t sv = SignExtend(value, size);
         const unsigned c = count >= bits ? bits - 1 : count;
         const bool cf = ((sv >> (count >= bits ? bits - 1 : count - 1)) & 1) != 0;
         r = static_cast<uint64_t>(sv >> c) & m;
         LogicFlags(size, r);
         if (cf) m_state.flags |= kCF;
         return r;
      }
   }
}

bool cCpu::Condition(unsigned cc) const
{
   const uint32_t f = m_state.flags;
   bool r;
   switch (cc >> 1)
   {
      case 0: r = (f & kOF) != 0; break;
      case 1: r = (f & kCF) != 0; break;
      case 2: r = (f & kZF) != 0; break;
      case 3: r = (f & (kCF | kZF)) != 0; break;
      case 4: r = (f & kSF) != 0; break;
      case 5: r = (f & kPF) != 0; break;
      case 6: r = ((f & kSF) != 0) != ((f & kOF) != 0); break;
      default: r = (f & kZF) != 0 || (((f & kSF) != 0) != ((f & kOF) != 0)); break;
   }
   return (cc & 1) ? !r : r;
}

// ---- string instructions -------------------------------------------------

bool cCpu::StringOp(sDecode &d, uint8_t op, std::string *error)
{
   const unsigned size = (op & 1) ? d.opsize : 1;
   const int64_t step = (m_state.flags & kDF) ? -static_cast<int64_t>(size) : size;
   const bool rep = d.repPrefix != 0;
   uint64_t &rsi = m_state.r[kRsi], &rdi = m_state.r[kRdi], &rcx = m_state.r[kRcx];
   const uint64_t am = d.addrsizePrefix ? 0xffffffffull : ~0ull;
   for (;;)
   {
      if (rep && !(rcx & am))
         return true;
      uint64_t a, b;
      switch (op & ~1)
      {
         case 0xa4:   // MOVS
            if (!ReadMem((rsi & am) + d.segment, size, &a, error) || !WriteMem(rdi & am, size, a, error)) return false;
            rsi += step; rdi += step;
            break;
         case 0xaa:   // STOS
            if (!WriteMem(rdi & am, size, m_state.r[kRax] & Mask(size), error)) return false;
            rdi += step;
            break;
         case 0xac:   // LODS
            if (!ReadMem((rsi & am) + d.segment, size, &a, error)) return false;
            SetReg(kRax, size, true, a);
            rsi += step;
            break;
         case 0xae:   // SCAS
            if (!ReadMem(rdi & am, size, &b, error)) return false;
            Alu(7, size, m_state.r[kRax], b);
            rdi += step;
            break;
         case 0xa6:   // CMPS
            if (!ReadMem((rsi & am) + d.segment, size, &a, error) || !ReadMem(rdi & am, size, &b, error)) return false;
            Alu(7, size, a, b);
            rsi += step; rdi += step;
            break;
         default:
            return FailAt(error, "unsupported string instruction", d.start, op);
      }
      if (!rep)
         return true;
      --rcx;
      if ((op & ~1) == 0xa6 || (op & ~1) == 0xae)
      {
         const bool zf = (m_state.flags & kZF) != 0;
         if (d.repPrefix == 0xf3 && !zf) return true;   // REPE
         if (d.repPrefix == 0xf2 && zf) return true;    // REPNE
      }
   }
}

// ---- one instruction -----------------------------------------------------

bool cCpu::Step(std::string *error)
{
   sDecode d;
   d.start = m_state.rip;
   d.rex = d.rexW = d.rexR = d.rexX = d.rexB = false;
   d.opsizePrefix = d.addrsizePrefix = false;
   d.repPrefix = 0;
   d.segment = 0;
   ++m_instructions;

   uint8_t op;
   for (;;)
   {
      if (!Fetch8(&op, error)) return false;
      if (op == 0x66) d.opsizePrefix = true;
      else if (op == 0x67) d.addrsizePrefix = true;
      else if (op == 0xf2 || op == 0xf3) d.repPrefix = op;
      else if (op == 0xf0 || op == 0x2e || op == 0x36 || op == 0x3e || op == 0x26) {}
      else if (op == 0x64) d.segment = m_state.fsBase;
      else if (op == 0x65) d.segment = m_state.gsBase;
      else break;
   }
   if (op >= 0x40 && op <= 0x4f)
   {
      d.rex = true;
      d.rexW = (op & 8) != 0;
      d.rexR = (op & 4) != 0;
      d.rexX = (op & 2) != 0;
      d.rexB = (op & 1) != 0;
      if (!Fetch8(&op, error)) return false;
   }
   d.opsize = d.rexW ? 8 : d.opsizePrefix ? 2 : 4;
   const unsigned vs = d.opsize;   // an instruction's operand size (v)

   sOperand o;
   unsigned reg;
   uint64_t a, b, imm;
   uint8_t modrm;

   // ALU: ADD OR ADC SBB AND SUB XOR CMP, six forms each
   if (op < 0x40 && (op & 7) < 6)
   {
      const unsigned aluop = op >> 3, form = op & 7;
      if (form < 4)
      {
         const unsigned size = (form & 1) ? vs : 1;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         if (form < 2)
         {
            if (!ReadOp(d, o, size, &a, error)) return false;
            b = GetReg(reg, size, d.rex);
            const uint64_t r = Alu(aluop, size, a, b);
            return aluop == 7 || WriteOp(d, o, size, r, error);
         }
         if (!ReadOp(d, o, size, &b, error)) return false;
         a = GetReg(reg, size, d.rex);
         const uint64_t r = Alu(aluop, size, a, b);
         if (aluop != 7) SetReg(reg, size, d.rex, r);
         return true;
      }
      const unsigned size = form == 4 ? 1 : vs;
      if (!FetchImm(size == 1 ? 1 : size == 2 ? 2 : 4, &imm, error)) return false;
      const uint64_t r = Alu(aluop, size, m_state.r[kRax], imm);
      if (aluop != 7) SetReg(kRax, size, true, r);
      return true;
   }

   switch (op)
   {
      case 0x0f:
         return ExecuteTwoByte(d, error);

      case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
      {
         const unsigned r = (op & 7) | (d.rexB ? 8 : 0);
         if (d.opsizePrefix)
         {
            m_state.r[kRsp] -= 2;
            return WriteMem(m_state.r[kRsp], 2, m_state.r[r] & 0xffff, error);
         }
         return Push(m_state.r[r], error);
      }
      case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
      {
         const unsigned r = (op & 7) | (d.rexB ? 8 : 0);
         uint64_t v;
         if (d.opsizePrefix)
         {
            if (!ReadMem(m_state.r[kRsp], 2, &v, error)) return false;
            m_state.r[kRsp] += 2;
            SetReg(r, 2, true, v);
            return true;
         }
         if (!Pop(&v, error)) return false;
         m_state.r[r] = v;
         return true;
      }
      case 0x63:   // MOVSXD Gv, Ed
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, 4, &a, error)) return false;
         SetReg(reg, vs, d.rex, vs == 8 ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(a))) : a);
         return true;
      case 0x68:
         if (!FetchImm(4, &imm, error)) return false;
         return Push(imm, error);
      case 0x6a:
         if (!FetchImm(1, &imm, error)) return false;
         return Push(imm, error);
      case 0x69: case 0x6b:   // IMUL Gv, Ev, Iz/Ib
      {
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         if (!FetchImm(op == 0x6b ? 1 : (vs == 2 ? 2 : 4), &imm, error)) return false;
         if (!ReadOp(d, o, vs, &a, error)) return false;
         const int64_t x = SignExtend(a, vs), y = SignExtend(imm, vs);
         bool over;
         int64_t r;
         if (vs == 8)
         {
            __int128 p = static_cast<__int128>(x) * y;
            r = static_cast<int64_t>(p);
            over = p != static_cast<__int128>(r);
         }
         else
         {
            const int64_t p = x * y;
            r = SignExtend(static_cast<uint64_t>(p), vs);
            over = p != r;
         }
         SetReg(reg, vs, d.rex, static_cast<uint64_t>(r));
         LogicFlags(vs, static_cast<uint64_t>(r));
         if (over) m_state.flags |= kCF | kOF;
         return true;
      }
      case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
      case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f:
         if (!FetchImm(1, &imm, error)) return false;
         if (Condition(op & 15)) m_state.rip += imm;
         return true;
      case 0x80: case 0x81: case 0x83:
      {
         const unsigned size = op == 0x80 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         if (!FetchImm(op == 0x81 ? (size == 2 ? 2 : 4) : 1, &imm, error)) return false;
         if (!ReadOp(d, o, size, &a, error)) return false;
         const unsigned aluop = reg & 7;
         const uint64_t r = Alu(aluop, size, a, imm);
         return aluop == 7 || WriteOp(d, o, size, r, error);
      }
      case 0x84: case 0x85:
      {
         const unsigned size = op == 0x84 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, size, &a, error)) return false;
         Alu(4, size, a, GetReg(reg, size, d.rex));
         return true;
      }
      case 0x86: case 0x87:
      {
         const unsigned size = op == 0x86 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, size, &a, error)) return false;
         b = GetReg(reg, size, d.rex);
         if (!WriteOp(d, o, size, b, error)) return false;
         SetReg(reg, size, d.rex, a);
         return true;
      }
      case 0x88: case 0x89:
      {
         const unsigned size = op == 0x88 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         return WriteOp(d, o, size, GetReg(reg, size, d.rex), error);
      }
      case 0x8a: case 0x8b:
      {
         const unsigned size = op == 0x8a ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, size, &a, error)) return false;
         SetReg(reg, size, d.rex, a);
         return true;
      }
      case 0x8d:   // LEA
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         if (o.isRegister) return FailAt(error, "LEA of a register", d.start);
         {
            uint64_t ea = o.ripRelative ? m_state.rip + o.address : o.address;
            SetReg(reg, vs, d.rex, ea);
         }
         return true;
      case 0x8f:   // POP Ev
      {
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         uint64_t v;
         if (!Pop(&v, error)) return false;
         return WriteOp(d, o, 8, v, error);
      }
      case 0x90:
         if (d.rexB)
         {
            const uint64_t t = m_state.r[kR8];
            SetReg(kR8, vs, true, m_state.r[kRax]);
            SetReg(kRax, vs, true, t);
         }
         return true;   // NOP, PAUSE
      case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
      {
         const unsigned r = (op & 7) | (d.rexB ? 8 : 0);
         const uint64_t t = GetReg(r, vs, true);
         SetReg(r, vs, true, GetReg(kRax, vs, true));
         SetReg(kRax, vs, true, t);
         return true;
      }
      case 0x98:   // CBW CWDE CDQE
         if (vs == 8) m_state.r[kRax] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(m_state.r[kRax])));
         else if (vs == 4) SetReg(kRax, 4, true, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(m_state.r[kRax]))));
         else SetReg(kRax, 2, true, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(m_state.r[kRax]))));
         return true;
      case 0x99:   // CWD CDQ CQO
      {
         const bool negative = (m_state.r[kRax] & SignBit(vs)) != 0;
         SetReg(kRdx, vs, true, negative ? ~0ull : 0);
         return true;
      }
      case 0x9c:
         return Push(m_state.flags | 2, error);
      case 0x9d:
      {
         uint64_t v;
         if (!Pop(&v, error)) return false;
         m_state.flags = (static_cast<uint32_t>(v) & 0xcd5) | 2 | kIF;
         return true;
      }
      case 0x9e:   // SAHF
         m_state.flags = (m_state.flags & ~0xd5u) | ((m_state.r[kRax] >> 8) & 0xd5);
         return true;
      case 0x9f:   // LAHF
         SetReg(kRsp, 1, false, (m_state.flags & 0xd5) | 2);   // (AH: reg 4 without REX)
         return true;
      case 0xa8: case 0xa9:
      {
         const unsigned size = op == 0xa8 ? 1 : vs;
         if (!FetchImm(size == 1 ? 1 : size == 2 ? 2 : 4, &imm, error)) return false;
         Alu(4, size, m_state.r[kRax], imm);
         return true;
      }
      case 0xa4: case 0xa5: case 0xa6: case 0xa7: case 0xaa: case 0xab:
      case 0xac: case 0xad: case 0xae: case 0xaf:
         return StringOp(d, op, error);
      case 0xb0: case 0xb1: case 0xb2: case 0xb3: case 0xb4: case 0xb5: case 0xb6: case 0xb7:
      {
         uint8_t v;
         if (!Fetch8(&v, error)) return false;
         SetReg((op & 7) | (d.rexB ? 8 : 0), 1, d.rex, v);
         return true;
      }
      case 0xb8: case 0xb9: case 0xba: case 0xbb: case 0xbc: case 0xbd: case 0xbe: case 0xbf:
      {
         const unsigned r = (op & 7) | (d.rexB ? 8 : 0);
         if (vs == 8)
         {
            uint64_t v;
            if (!Fetch64(&v, error)) return false;
            m_state.r[r] = v;
         }
         else if (vs == 2)
         {
            uint16_t v;
            if (!Fetch16(&v, error)) return false;
            SetReg(r, 2, true, v);
         }
         else
         {
            uint32_t v;
            if (!Fetch32(&v, error)) return false;
            SetReg(r, 4, true, v);
         }
         return true;
      }
      case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3:
      {
         const unsigned size = (op & 1) ? vs : 1;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         unsigned count;
         if (op <= 0xc1)
         {
            uint8_t c;
            if (!Fetch8(&c, error)) return false;
            count = c;
         }
         else
            count = op <= 0xd1 ? 1 : static_cast<unsigned>(m_state.r[kRcx] & 0xff);
         if (!ReadOp(d, o, size, &a, error)) return false;
         return WriteOp(d, o, size, Shift(reg & 7, size, a, count), error);
      }
      case 0xc2: case 0xc3:
      {
         uint16_t extra = 0;
         if (op == 0xc2 && !Fetch16(&extra, error)) return false;
         uint64_t v;
         if (!Pop(&v, error)) return false;
         m_state.r[kRsp] += extra;
         m_state.rip = v;
         return true;
      }
      case 0xc6: case 0xc7:
      {
         const unsigned size = op == 0xc6 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         if (!FetchImm(size == 1 ? 1 : size == 2 ? 2 : 4, &imm, error)) return false;
         return WriteOp(d, o, size, imm, error);
      }
      case 0xc9:   // LEAVE
      {
         m_state.r[kRsp] = m_state.r[kRbp];
         uint64_t v;
         if (!Pop(&v, error)) return false;
         m_state.r[kRbp] = v;
         return true;
      }
      case 0xcc: case 0xcd: case 0xf4:
         return FailAt(error, "the guest stopped (INT3/INT/HLT)", d.start, op);
      case 0xd8: case 0xd9: case 0xda: case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf:
         return ExecuteX87(d, op, error);
      case 0xe0: case 0xe1: case 0xe2: case 0xe3:   // LOOPNE LOOPE LOOP JRCXZ
      {
         if (!FetchImm(1, &imm, error)) return false;
         bool go;
         if (op == 0xe3)
            go = (m_state.r[kRcx] & (d.addrsizePrefix ? 0xffffffffull : ~0ull)) == 0;
         else
         {
            --m_state.r[kRcx];
            go = m_state.r[kRcx] != 0;
            if (op == 0xe0) go = go && !(m_state.flags & kZF);
            if (op == 0xe1) go = go && (m_state.flags & kZF);
         }
         if (go) m_state.rip += imm;
         return true;
      }
      case 0xe8:
         if (!FetchImm(4, &imm, error)) return false;
         if (!Push(m_state.rip, error)) return false;
         m_state.rip += imm;
         return true;
      case 0xe9:
         if (!FetchImm(4, &imm, error)) return false;
         m_state.rip += imm;
         return true;
      case 0xeb:
         if (!FetchImm(1, &imm, error)) return false;
         m_state.rip += imm;
         return true;
      case 0xf5: m_state.flags ^= kCF; return true;
      case 0xf8: m_state.flags &= ~kCF; return true;
      case 0xf9: m_state.flags |= kCF; return true;
      case 0xfa: case 0xfb: return true;
      case 0xfc: m_state.flags &= ~kDF; return true;
      case 0xfd: m_state.flags |= kDF; return true;
      case 0xf6: case 0xf7:
      {
         const unsigned size = op == 0xf6 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         const unsigned sub = reg & 7;
         if (sub <= 1)   // TEST Ev, Iz
         {
            if (!FetchImm(size == 1 ? 1 : size == 2 ? 2 : 4, &imm, error)) return false;
            if (!ReadOp(d, o, size, &a, error)) return false;
            Alu(4, size, a, imm);
            return true;
         }
         if (!ReadOp(d, o, size, &a, error)) return false;
         if (sub == 2) return WriteOp(d, o, size, ~a, error);
         if (sub == 3)
         {
            const uint64_t r = Alu(5, size, 0, a);
            if (a & Mask(size)) m_state.flags |= kCF; else m_state.flags &= ~kCF;
            return WriteOp(d, o, size, r, error);
         }
         const uint64_t m = Mask(size);
         if (sub == 4 || sub == 5)   // MUL IMUL: rDX:rAX = rAX * Ev
         {
            uint64_t lo, hi;
            bool over;
            if (sub == 4)
            {
               const unsigned __int128 p = static_cast<unsigned __int128>(m_state.r[kRax] & m) * (a & m);
               lo = static_cast<uint64_t>(p) & m;
               hi = size == 8 ? static_cast<uint64_t>(p >> 64) : static_cast<uint64_t>(p >> (size * 8)) & m;
               over = hi != 0;
            }
            else
            {
               const __int128 p = static_cast<__int128>(SignExtend(m_state.r[kRax], size)) * SignExtend(a, size);
               lo = static_cast<uint64_t>(p) & m;
               hi = size == 8 ? static_cast<uint64_t>(p >> 64) : static_cast<uint64_t>(p >> (size * 8)) & m;
               over = p != static_cast<__int128>(SignExtend(lo, size));
            }
            if (size == 1)
               SetReg(kRax, 2, true, lo | (hi << 8));
            else
            {
               SetReg(kRax, size, true, lo);
               SetReg(kRdx, size, true, hi);
            }
            LogicFlags(size, lo);
            if (over) m_state.flags |= kCF | kOF;
            return true;
         }
         // DIV IDIV
         if (!(a & m))
            return FailAt(error, "the guest divided by zero", d.start);
         if (size == 1)
         {
            const uint64_t ax = m_state.r[kRax] & 0xffff;
            uint64_t q, r;
            if (sub == 6) { q = ax / a; r = ax % a; if (q > 0xff) return FailAt(error, "divide overflow", d.start); }
            else
            {
               const int64_t n = static_cast<int16_t>(ax), dv = static_cast<int8_t>(a);
               const int64_t qq = n / dv;
               if (qq > 127 || qq < -128) return FailAt(error, "divide overflow", d.start);
               q = static_cast<uint64_t>(qq) & 0xff; r = static_cast<uint64_t>(n % dv) & 0xff;
            }
            SetReg(kRax, 2, true, (q & 0xff) | ((r & 0xff) << 8));
            return true;
         }
         const unsigned bits = size * 8;
         if (sub == 6)
         {
            const unsigned __int128 n = (static_cast<unsigned __int128>(m_state.r[kRdx] & m) << bits) |
                                        (m_state.r[kRax] & m);
            const unsigned __int128 q = n / (a & m);
            if (q >> bits) return FailAt(error, "divide overflow", d.start);
            SetReg(kRax, size, true, static_cast<uint64_t>(q));
            SetReg(kRdx, size, true, static_cast<uint64_t>(n % (a & m)));
         }
         else
         {
            const __int128 n = static_cast<__int128>(
               (static_cast<unsigned __int128>(m_state.r[kRdx] & m) << bits) | (m_state.r[kRax] & m))
               << (128 - 2 * bits) >> (128 - 2 * bits);   // (sign-extended from 2*bits)
            const __int128 dv = SignExtend(a, size);
            const __int128 q = n / dv;
            const __int128 lim = static_cast<__int128>(1) << (bits - 1);
            if (q >= lim || q < -lim) return FailAt(error, "divide overflow", d.start);
            SetReg(kRax, size, true, static_cast<uint64_t>(q));
            SetReg(kRdx, size, true, static_cast<uint64_t>(n % dv));
         }
         return true;
      }
      case 0xfe: case 0xff:
      {
         const unsigned size = op == 0xfe ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         const unsigned sub = reg & 7;
         if (sub <= 1)
         {
            if (!ReadOp(d, o, size, &a, error)) return false;
            const uint32_t cf = m_state.flags & kCF;
            const uint64_t r = Alu(sub == 0 ? 0 : 5, size, a, 1);
            m_state.flags = (m_state.flags & ~kCF) | cf;
            return WriteOp(d, o, size, r, error);
         }
         if (op == 0xfe) return FailAt(error, "unsupported FE", d.start, modrm);
         uint64_t target;
         if (sub == 2 || sub == 4 || sub == 6)
         {
            if (!ReadOp(d, o, 8, &target, error)) return false;
            if (sub == 2) { if (!Push(m_state.rip, error)) return false; m_state.rip = target; return true; }
            if (sub == 4) { m_state.rip = target; return true; }
            return Push(target, error);
         }
         return FailAt(error, "unsupported FF", d.start, modrm);
      }
   }
   return FailAt(error, "unsupported opcode", d.start, op);
}

// ---- two-byte opcodes ----------------------------------------------------

bool cCpu::ExecuteTwoByte(sDecode &d, std::string *error)
{
   uint8_t op, modrm;
   if (!Fetch8(&op, error)) return false;
   const unsigned vs = d.opsize;
   sOperand o;
   unsigned reg;
   uint64_t a, b, imm;

   switch (op)
   {
      case 0x0b:
         return FailAt(error, "the guest stopped (UD2)", d.start);
      case 0x0d: case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
         // NOP Ev, prefetches
         return Fetch8(&modrm, error) && DecodeModRM(d, modrm, &o, &reg, error);
      case 0x31:   // RDTSC
      {
         const uint64_t t = m_instructions * 4;
         SetReg(kRax, 4, true, t & 0xffffffff);
         SetReg(kRdx, 4, true, t >> 32);
         return true;
      }
      case 0xa2:   // CPUID: an SSE2 CPU and no more
      {
         const uint32_t leaf = static_cast<uint32_t>(m_state.r[kRax]);
         uint32_t ra = 0, rb = 0, rc = 0, rd = 0;
         if (leaf == 0)
         {
            ra = 1;
            rb = 0x756e6547; rd = 0x49656e69; rc = 0x6c65746e;   // GenuineIntel
         }
         else if (leaf == 1)
         {
            ra = 0x000006f6;
            rd = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24) |
                 (1u << 25) | (1u << 26);   // FPU TSC CX8 CMOV MMX FXSR SSE SSE2
         }
         SetReg(kRax, 4, true, ra);
         SetReg(kRbx, 4, true, rb);
         SetReg(kRcx, 4, true, rc);
         SetReg(kRdx, 4, true, rd);
         return true;
      }
      case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
      case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f:
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, vs, &a, error)) return false;
         if (Condition(op & 15))
            SetReg(reg, vs, d.rex, a);
         else if (vs == 4)
            SetReg(reg, 4, true, m_state.r[reg]);   // (32-bit: zero-extended either way)
         return true;
      case 0x80: case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86: case 0x87:
      case 0x88: case 0x89: case 0x8a: case 0x8b: case 0x8c: case 0x8d: case 0x8e: case 0x8f:
         if (!FetchImm(4, &imm, error)) return false;
         if (Condition(op & 15)) m_state.rip += imm;
         return true;
      case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
      case 0x98: case 0x99: case 0x9a: case 0x9b: case 0x9c: case 0x9d: case 0x9e: case 0x9f:
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         return WriteOp(d, o, 1, Condition(op & 15) ? 1 : 0, error);
      case 0xa3: case 0xab: case 0xb3: case 0xbb: case 0xba:   // BT BTS BTR BTC
      {
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         unsigned kind;
         int64_t bit;
         if (op == 0xba)
         {
            uint8_t ib;
            if (!Fetch8(&ib, error)) return false;
            kind = reg & 7;
            if (kind < 4) return FailAt(error, "unsupported 0F BA", d.start, modrm);
            kind -= 4;
            bit = ib & (vs * 8 - 1);
         }
         else
         {
            kind = op == 0xa3 ? 0 : op == 0xab ? 1 : op == 0xb3 ? 2 : 3;
            bit = SignExtend(GetReg(reg, vs, d.rex), vs);
         }
         sOperand t = o;
         if (!o.isRegister && op != 0xba)
         {
            const int64_t bits = vs * 8;
            int64_t word = bit >= 0 ? bit / bits : -((-bit + bits - 1) / bits);
            t.address = o.address + static_cast<uint64_t>(word * static_cast<int64_t>(vs));
            bit -= word * bits;
         }
         else
            bit &= vs * 8 - 1;
         if (!ReadOp(d, t, vs, &a, error)) return false;
         const uint64_t m = 1ull << bit;
         if (a & m) m_state.flags |= kCF; else m_state.flags &= ~kCF;
         if (kind == 0) return true;
         const uint64_t r = kind == 1 ? (a | m) : kind == 2 ? (a & ~m) : (a ^ m);
         return WriteOp(d, t, vs, r, error);
      }
      case 0xa4: case 0xa5: case 0xac: case 0xad:   // SHLD SHRD
      {
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         unsigned count;
         if (op == 0xa4 || op == 0xac)
         {
            uint8_t c;
            if (!Fetch8(&c, error)) return false;
            count = c;
         }
         else
            count = static_cast<unsigned>(m_state.r[kRcx] & 0xff);
         count &= vs == 8 ? 63 : 31;
         if (!ReadOp(d, o, vs, &a, error)) return false;
         if (!count) return true;
         const unsigned bits = vs * 8;
         const uint64_t m = Mask(vs), other = GetReg(reg, vs, d.rex);
         uint64_t r;
         bool cf;
         if (op == 0xa4 || op == 0xa5)
         {
            r = ((a << count) | (count < bits ? other >> (bits - count) : 0)) & m;
            cf = ((a >> (bits - count)) & 1) != 0;
         }
         else
         {
            r = ((a >> count) | (count < bits ? other << (bits - count) : 0)) & m;
            cf = ((a >> (count - 1)) & 1) != 0;
         }
         LogicFlags(vs, r);
         if (cf) m_state.flags |= kCF;
         return WriteOp(d, o, vs, r, error);
      }
      case 0xae:   // LDMXCSR STMXCSR, fences
      {
         if (!Fetch8(&modrm, error)) return false;
         if ((modrm >> 6) == 3) return true;   // LFENCE MFENCE SFENCE
         if (!DecodeModRM(d, modrm, &o, &reg, error)) return false;
         if ((reg & 7) == 2) { if (!ReadOp(d, o, 4, &a, error)) return false; m_state.mxcsr = static_cast<uint32_t>(a); return true; }
         if ((reg & 7) == 3) return WriteOp(d, o, 4, m_state.mxcsr, error);
         if ((reg & 7) == 7) return true;   // CLFLUSH
         return FailAt(error, "unsupported 0F AE", d.start, modrm);
      }
      case 0xaf:
      {
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, vs, &a, error)) return false;
         const int64_t x = SignExtend(GetReg(reg, vs, d.rex), vs), y = SignExtend(a, vs);
         int64_t r;
         bool over;
         if (vs == 8)
         {
            const __int128 p = static_cast<__int128>(x) * y;
            r = static_cast<int64_t>(p);
            over = p != static_cast<__int128>(r);
         }
         else
         {
            const int64_t p = x * y;
            r = SignExtend(static_cast<uint64_t>(p), vs);
            over = p != r;
         }
         SetReg(reg, vs, d.rex, static_cast<uint64_t>(r));
         LogicFlags(vs, static_cast<uint64_t>(r));
         if (over) m_state.flags |= kCF | kOF;
         return true;
      }
      case 0xb0: case 0xb1:   // CMPXCHG
      {
         const unsigned size = op == 0xb0 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, size, &a, error)) return false;
         Alu(7, size, m_state.r[kRax], a);
         if (m_state.flags & kZF)
            return WriteOp(d, o, size, GetReg(reg, size, d.rex), error);
         SetReg(kRax, size, true, a);
         return true;
      }
      case 0xb6: case 0xb7: case 0xbe: case 0xbf:
      {
         const unsigned from = (op & 1) ? 2 : 1;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, from, &a, error)) return false;
         if (op >= 0xbe) a = static_cast<uint64_t>(SignExtend(a, from));
         SetReg(reg, vs, d.rex, a);
         return true;
      }
      case 0xbc: case 0xbd:   // BSF BSR (and TZCNT LZCNT run as them, as a CPU without them does)
      {
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, vs, &a, error)) return false;
         a &= Mask(vs);
         if (!a) { m_state.flags |= kZF; return true; }
         m_state.flags &= ~kZF;
         unsigned i;
         if (op == 0xbc) { i = 0; while (!((a >> i) & 1)) ++i; }
         else { i = vs * 8 - 1; while (!((a >> i) & 1)) --i; }
         SetReg(reg, vs, d.rex, i);
         return true;
      }
      case 0xc0: case 0xc1:   // XADD
      {
         const unsigned size = op == 0xc0 ? 1 : vs;
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error) ||
             !ReadOp(d, o, size, &a, error)) return false;
         b = GetReg(reg, size, d.rex);
         const uint64_t r = Alu(0, size, a, b);
         SetReg(reg, size, d.rex, a);
         return WriteOp(d, o, size, r, error);
      }
      case 0xc7:   // CMPXCHG8B / CMPXCHG16B
      {
         if (!Fetch8(&modrm, error) || !DecodeModRM(d, modrm, &o, &reg, error)) return false;
         if ((reg & 7) != 1 || o.isRegister) return FailAt(error, "unsupported 0F C7", d.start, modrm);
         const uint64_t at = Address(d, o);
         if (d.rexW)
         {
            uint64_t lo, hi;
            if (!ReadMem(at, 8, &lo, error) || !ReadMem(at + 8, 8, &hi, error)) return false;
            if (lo == m_state.r[kRax] && hi == m_state.r[kRdx])
            {
               m_state.flags |= kZF;
               return WriteMem(at, 8, m_state.r[kRbx], error) && WriteMem(at + 8, 8, m_state.r[kRcx], error);
            }
            m_state.flags &= ~kZF;
            m_state.r[kRax] = lo; m_state.r[kRdx] = hi;
            return true;
         }
         uint64_t v;
         if (!ReadMem(at, 8, &v, error)) return false;
         const uint64_t cmp = (m_state.r[kRax] & 0xffffffff) | ((m_state.r[kRdx] & 0xffffffff) << 32);
         if (v == cmp)
         {
            m_state.flags |= kZF;
            return WriteMem(at, 8, (m_state.r[kRbx] & 0xffffffff) | ((m_state.r[kRcx] & 0xffffffff) << 32), error);
         }
         m_state.flags &= ~kZF;
         SetReg(kRax, 4, true, v & 0xffffffff);
         SetReg(kRdx, 4, true, v >> 32);
         return true;
      }
      case 0xc8: case 0xc9: case 0xca: case 0xcb: case 0xcc: case 0xcd: case 0xce: case 0xcf:
      {
         const unsigned r = (op & 7) | (d.rexB ? 8 : 0);
         if (vs == 8) m_state.r[r] = __builtin_bswap64(m_state.r[r]);
         else SetReg(r, 4, true, __builtin_bswap32(static_cast<uint32_t>(m_state.r[r])));
         return true;
      }
   }
   return ExecuteSse(d, op, error);
}

// ---- SSE and SSE2 --------------------------------------------------------

bool cCpu::ExecuteSse(sDecode &d, uint8_t op, std::string *error)
{
   // (66 as an SSE prefix, not an operand size; F2 F3 likewise)
   const unsigned prefix = d.repPrefix ? d.repPrefix : d.opsizePrefix ? 0x66 : 0;
   uint8_t (*X)[16] = m_state.xmm;
   uint8_t modrm;
   sOperand o;
   unsigned r;
   uint8_t s[16];
   uint64_t a;

   auto modRM = [&]() -> bool { return Fetch8(&modrm, error) && DecodeModRM(d, modrm, &o, &r, error); };
   // the source: an XMM register, or 'bytes' from memory (the rest zero)
   auto source = [&](unsigned bytes) -> bool {
      if (o.isRegister) { memcpy(s, X[o.reg], 16); return true; }
      memset(s, 0, 16);
      return ReadBytes(Address(d, o), s, bytes, error);
   };
   auto fail = [&]() -> bool {
      char text[80];
      snprintf(text, sizeof(text), "unsupported SSE opcode (%s0F)",
               prefix == 0x66 ? "66 " : prefix == 0xf3 ? "F3 " : prefix == 0xf2 ? "F2 " : "");
      return FailAt(error, text, d.start, op);
   };

   switch (op)
   {
      case 0x10: case 0x11:   // MOVUPS MOVUPD MOVSS MOVSD
      {
         if (!modRM()) return false;
         const unsigned bytes = prefix == 0xf3 ? 4 : prefix == 0xf2 ? 8 : 16;
         if (op == 0x10)
         {
            if (!source(bytes)) return false;
            if (bytes == 16 || !o.isRegister) memcpy(X[r], s, 16);
            else memcpy(X[r], s, bytes);
            return true;
         }
         if (o.isRegister) { memcpy(X[o.reg], X[r], bytes); return true; }
         return WriteBytes(Address(d, o), X[r], bytes, error);
      }
      case 0x12: case 0x13: case 0x16: case 0x17:   // MOVLPS/MOVLPD MOVHPS/MOVHPD (MOVHLPS MOVLHPS)
      {
         if (!modRM()) return false;
         const int half = (op >= 0x16) ? 1 : 0;
         if (op == 0x12 || op == 0x16)
         {
            if (o.isRegister)
            {
               if (op == 0x12) SetXmmQ(X[r], 0, XmmQ(X[o.reg], 1));   // MOVHLPS
               else SetXmmQ(X[r], 1, XmmQ(X[o.reg], 0));              // MOVLHPS
               return true;
            }
            if (!ReadMem(Address(d, o), 8, &a, error)) return false;
            SetXmmQ(X[r], half, a);
            return true;
         }
         return WriteMem(Address(d, o), 8, XmmQ(X[r], half), error);
      }
      case 0x14: case 0x15:   // UNPCKLPS/PD UNPCKHPS/PD
      {
         if (!modRM() || !source(16)) return false;
         uint8_t t[16];
         if (prefix == 0x66)
         {
            const int h = op == 0x15;
            SetXmmQ(t, 0, XmmQ(X[r], h));
            SetXmmQ(t, 1, XmmQ(s, h));
         }
         else
         {
            const int h = op == 0x15 ? 2 : 0;
            SetXmmD32(t, 0, XmmD32(X[r], h));
            SetXmmD32(t, 1, XmmD32(s, h));
            SetXmmD32(t, 2, XmmD32(X[r], h + 1));
            SetXmmD32(t, 3, XmmD32(s, h + 1));
         }
         memcpy(X[r], t, 16);
         return true;
      }
      case 0x28: case 0x29:   // MOVAPS MOVAPD
         if (!modRM()) return false;
         if (op == 0x28) { if (!source(16)) return false; memcpy(X[r], s, 16); return true; }
         if (o.isRegister) { memcpy(X[o.reg], X[r], 16); return true; }
         return WriteBytes(Address(d, o), X[r], 16, error);
      case 0x2a:   // CVTSI2SS CVTSI2SD
      {
         if (!modRM()) return false;
         const unsigned size = d.rexW ? 8 : 4;
         if (!ReadOp(d, o, size, &a, error)) return false;
         const int64_t v = SignExtend(a, size);
         if (prefix == 0xf3) SetXmmF(X[r], 0, static_cast<float>(v));
         else if (prefix == 0xf2) SetXmmD(X[r], 0, static_cast<double>(v));
         else return fail();
         return true;
      }
      case 0x2c: case 0x2d:   // CVTT/CVT SS SD 2SI
      {
         if (!modRM()) return false;
         if (prefix != 0xf3 && prefix != 0xf2) return fail();
         if (!source(prefix == 0xf3 ? 4 : 8)) return false;
         const double v = prefix == 0xf3 ? XmmF(s, 0) : XmmD(s, 0);
         const int64_t i = SseToInt(v, op == 0x2c, m_state.mxcsr, d.rexW);
         SetReg(r, d.rexW ? 8 : 4, true, static_cast<uint64_t>(i));
         return true;
      }
      case 0x2e: case 0x2f:   // UCOMISS COMISS UCOMISD COMISD
      {
         if (!modRM() || !source(prefix == 0x66 ? 8 : 4)) return false;
         const double x = prefix == 0x66 ? XmmD(X[r], 0) : XmmF(X[r], 0);
         const double y = prefix == 0x66 ? XmmD(s, 0) : XmmF(s, 0);
         uint32_t f = m_state.flags & ~(kCF | kPF | kAF | kZF | kSF | kOF);
         if (x != x || y != y) f |= kZF | kPF | kCF;
         else if (x < y) f |= kCF;
         else if (x == y) f |= kZF;
         m_state.flags = f;
         return true;
      }
      case 0x50:   // MOVMSKPS MOVMSKPD
      {
         if (!modRM() || !o.isRegister) return fail();
         uint32_t m = 0;
         if (prefix == 0x66) { for (int i = 0; i < 2; ++i) if (XmmQ(X[o.reg], i) >> 63) m |= 1u << i; }
         else for (int i = 0; i < 4; ++i) if (XmmD32(X[o.reg], i) >> 31) m |= 1u << i;
         SetReg(r, 4, true, m);
         return true;
      }
      case 0x51: case 0x58: case 0x59: case 0x5c: case 0x5d: case 0x5e: case 0x5f:   // SQRT ADD MUL SUB MIN DIV MAX
      {
         if (!modRM()) return false;
         const bool scalar = prefix == 0xf3 || prefix == 0xf2;
         const bool dbl = prefix == 0x66 || prefix == 0xf2;
         if (!source(scalar ? (dbl ? 8 : 4) : 16)) return false;
         const int n = scalar ? 1 : (dbl ? 2 : 4);
         for (int i = 0; i < n; ++i)
         {
            const double x = dbl ? XmmD(X[r], i) : XmmF(X[r], i);
            const double y = dbl ? XmmD(s, i) : XmmF(s, i);
            double z;
            switch (op)
            {
               case 0x51: z = sqrt(y); break;
               case 0x58: z = x + y; break;
               case 0x59: z = x * y; break;
               case 0x5c: z = x - y; break;
               case 0x5d: z = (x < y) ? x : y; break;   // (the source when unordered, as SSE)
               case 0x5e: z = x / y; break;
               default: z = (x > y) ? x : y; break;
            }
            if (dbl) SetXmmD(X[r], i, z);
            else
            {
               // single: computed in single (float arithmetic rounds per step)
               float fz;
               const float fx = static_cast<float>(x), fy = static_cast<float>(y);
               switch (op)
               {
                  case 0x51: fz = sqrtf(fy); break;
                  case 0x58: fz = fx + fy; break;
                  case 0x59: fz = fx * fy; break;
                  case 0x5c: fz = fx - fy; break;
                  case 0x5e: fz = fx / fy; break;
                  default: fz = static_cast<float>(z); break;
               }
               SetXmmF(X[r], i, fz);
            }
         }
         return true;
      }
      case 0x54: case 0x55: case 0x56: case 0x57:   // AND ANDN OR XOR (PS PD)
      case 0xdb: case 0xdf: case 0xeb: case 0xef:   // PAND PANDN POR PXOR
      {
         if (!modRM() || !source(16)) return false;
         for (int i = 0; i < 2; ++i)
         {
            const uint64_t x = XmmQ(X[r], i), y = XmmQ(s, i);
            uint64_t z;
            switch (op)
            {
               case 0x54: case 0xdb: z = x & y; break;
               case 0x55: case 0xdf: z = ~x & y; break;
               case 0x56: case 0xeb: z = x | y; break;
               default: z = x ^ y; break;
            }
            SetXmmQ(X[r], i, z);
         }
         return true;
      }
      case 0x5a:   // CVTSS2SD CVTSD2SS CVTPS2PD CVTPD2PS
      {
         if (!modRM()) return false;
         if (prefix == 0xf3) { if (!source(4)) return false; SetXmmD(X[r], 0, XmmF(s, 0)); return true; }
         if (prefix == 0xf2) { if (!source(8)) return false; SetXmmF(X[r], 0, static_cast<float>(XmmD(s, 0))); return true; }
         if (prefix == 0x66)
         {
            if (!source(16)) return false;
            uint8_t t[16] = {};
            SetXmmF(t, 0, static_cast<float>(XmmD(s, 0)));
            SetXmmF(t, 1, static_cast<float>(XmmD(s, 1)));
            memcpy(X[r], t, 16);
            return true;
         }
         if (!source(8)) return false;
         {
            uint8_t t[16];
            SetXmmD(t, 0, XmmF(s, 0));
            SetXmmD(t, 1, XmmF(s, 1));
            memcpy(X[r], t, 16);
         }
         return true;
      }
      case 0x5b:   // CVTDQ2PS CVTPS2DQ CVTTPS2DQ
      {
         if (!modRM() || !source(16)) return false;
         uint8_t t[16];
         for (int i = 0; i < 4; ++i)
         {
            if (prefix == 0) SetXmmF(t, i, static_cast<float>(static_cast<int32_t>(XmmD32(s, i))));
            else SetXmmD32(t, i, static_cast<uint32_t>(SseToInt(XmmF(s, i), prefix == 0xf3, m_state.mxcsr, false)));
         }
         memcpy(X[r], t, 16);
         return true;
      }
      case 0xe6:   // CVTDQ2PD (F3) CVTTPD2DQ (66) CVTPD2DQ (F2)
      {
         if (!modRM()) return false;
         uint8_t t[16] = {};
         if (prefix == 0xf3)
         {
            if (!source(8)) return false;
            SetXmmD(t, 0, static_cast<int32_t>(XmmD32(s, 0)));
            SetXmmD(t, 1, static_cast<int32_t>(XmmD32(s, 1)));
         }
         else if (prefix == 0x66 || prefix == 0xf2)
         {
            if (!source(16)) return false;
            for (int i = 0; i < 2; ++i)
               SetXmmD32(t, i, static_cast<uint32_t>(SseToInt(XmmD(s, i), prefix == 0x66, m_state.mxcsr, false)));
         }
         else return fail();
         memcpy(X[r], t, 16);
         return true;
      }
      case 0x60: case 0x61: case 0x62: case 0x6c:   // PUNPCKL BW WD DQ QDQ
      case 0x68: case 0x69: case 0x6a: case 0x6d:   // PUNPCKH
      {
         if (prefix != 0x66) return fail();
         if (!modRM() || !source(16)) return false;
         const bool high = op >= 0x68 && op != 0x6c;
         const unsigned unit = (op == 0x60 || op == 0x68) ? 1 : (op == 0x61 || op == 0x69) ? 2 :
                               (op == 0x62 || op == 0x6a) ? 4 : 8;
         uint8_t t[16];
         const unsigned n = 8 / unit;
         for (unsigned i = 0; i < n; ++i)
         {
            memcpy(t + (2 * i) * unit, X[r] + (high ? 8 : 0) + i * unit, unit);
            memcpy(t + (2 * i + 1) * unit, s + (high ? 8 : 0) + i * unit, unit);
         }
         memcpy(X[r], t, 16);
         return true;
      }
      case 0x6e: case 0x7e:   // MOVD MOVQ (with REX.W) to and from XMM; F3 0F 7E: MOVQ xmm, xmm/m64
      {
         if (!modRM()) return false;
         if (op == 0x7e && prefix == 0xf3)
         {
            if (!source(8)) return false;
            memset(X[r], 0, 16);
            memcpy(X[r], s, 8);
            return true;
         }
         if (prefix != 0x66) return fail();
         const unsigned size = d.rexW ? 8 : 4;
         if (op == 0x6e)
         {
            if (!ReadOp(d, o, size, &a, error)) return false;
            memset(X[r], 0, 16);
            memcpy(X[r], &a, size);
            return true;
         }
         a = 0;
         memcpy(&a, X[r], size);
         if (o.isRegister) { SetReg(o.reg, size, true, a); return true; }
         return WriteMem(Address(d, o), size, a, error);
      }
      case 0x6f: case 0x7f:   // MOVDQA MOVDQU
         if (prefix != 0x66 && prefix != 0xf3) return fail();
         if (!modRM()) return false;
         if (op == 0x6f) { if (!source(16)) return false; memcpy(X[r], s, 16); return true; }
         if (o.isRegister) { memcpy(X[o.reg], X[r], 16); return true; }
         return WriteBytes(Address(d, o), X[r], 16, error);
      case 0x70:   // PSHUFD (66) PSHUFHW (F3) PSHUFLW (F2)
      {
         if (!modRM()) return false;
         uint8_t ib;
         if (!Fetch8(&ib, error) || !source(16)) return false;
         uint8_t t[16];
         memcpy(t, s, 16);
         if (prefix == 0x66)
            for (int i = 0; i < 4; ++i) SetXmmD32(t, i, XmmD32(s, (ib >> (2 * i)) & 3));
         else if (prefix == 0xf2)
            for (int i = 0; i < 4; ++i) SetXmmW(t, i, XmmW(s, (ib >> (2 * i)) & 3));
         else if (prefix == 0xf3)
            for (int i = 0; i < 4; ++i) SetXmmW(t, 4 + i, XmmW(s, 4 + ((ib >> (2 * i)) & 3)));
         else return fail();
         memcpy(X[r], t, 16);
         return true;
      }
      case 0x71: case 0x72: case 0x73:   // shifts by an immediate (and PSRLDQ PSLLDQ)
      {
         if (prefix != 0x66) return fail();
         if (!Fetch8(&modrm, error)) return false;
         uint8_t ib;
         if (!Fetch8(&ib, error)) return false;
         const unsigned sub = (modrm >> 3) & 7;
         uint8_t *x = X[(modrm & 7) | (d.rexB ? 8 : 0)];
         if (op == 0x73 && (sub == 3 || sub == 7))   // PSRLDQ PSLLDQ (bytes)
         {
            uint8_t t[16] = {};
            const unsigned n = ib > 16 ? 16 : ib;
            if (sub == 3) memcpy(t, x + n, 16 - n);
            else memcpy(t + n, x, 16 - n);
            memcpy(x, t, 16);
            return true;
         }
         const unsigned unit = op == 0x71 ? 2 : op == 0x72 ? 4 : 8;
         const unsigned bits = unit * 8;
         for (unsigned i = 0; i < 16 / unit; ++i)
         {
            uint64_t v = 0;
            memcpy(&v, x + i * unit, unit);
            if (sub == 2) v = ib >= bits ? 0 : v >> ib;
            else if (sub == 6) v = ib >= bits ? 0 : (v << ib) & Mask(unit);
            else if (sub == 4)
            {
               const int64_t sv = SignExtend(v, unit);
               v = static_cast<uint64_t>(sv >> (ib >= bits ? bits - 1 : ib)) & Mask(unit);
            }
            else return fail();
            memcpy(x + i * unit, &v, unit);
         }
         return true;
      }
      case 0x74: case 0x75: case 0x76:   // PCMPEQB W D
      case 0x64: case 0x65: case 0x66:   // PCMPGTB W D
      {
         if (prefix != 0x66) return fail();
         if (!modRM() || !source(16)) return false;
         const unsigned unit = (op == 0x74 || op == 0x64) ? 1 : (op == 0x75 || op == 0x65) ? 2 : 4;
         for (unsigned i = 0; i < 16 / unit; ++i)
         {
            uint64_t x = 0, y = 0;
            memcpy(&x, X[r] + i * unit, unit);
            memcpy(&y, s + i * unit, unit);
            const bool t = op >= 0x74 ? x == y : SignExtend(x, unit) > SignExtend(y, unit);
            const uint64_t v = t ? Mask(unit) : 0;
            memcpy(X[r] + i * unit, &v, unit);
         }
         return true;
      }
      case 0xd7:   // PMOVMSKB
      {
         if (prefix != 0x66) return fail();
         if (!Fetch8(&modrm, error)) return false;
         const unsigned src = (modrm & 7) | (d.rexB ? 8 : 0);
         const unsigned dst = ((modrm >> 3) & 7) | (d.rexR ? 8 : 0);
         uint32_t m = 0;
         for (int i = 0; i < 16; ++i) if (X[src][i] & 0x80) m |= 1u << i;
         SetReg(dst, 4, true, m);
         return true;
      }
      case 0xd6:   // MOVQ xmm/m64, xmm
         if (prefix != 0x66) return fail();
         if (!modRM()) return false;
         if (o.isRegister) { SetXmmQ(X[o.reg], 0, XmmQ(X[r], 0)); SetXmmQ(X[o.reg], 1, 0); return true; }
         return WriteMem(Address(d, o), 8, XmmQ(X[r], 0), error);
      case 0xe7:   // MOVNTDQ
      case 0x2b:   // MOVNTPS
         if (!modRM() || o.isRegister) return fail();
         return WriteBytes(Address(d, o), X[r], 16, error);
      case 0xc2:   // CMPPS CMPSS CMPPD CMPSD
      {
         if (!modRM()) return false;
         uint8_t ib;
         const bool scalar = prefix == 0xf3 || prefix == 0xf2;
         const bool dbl = prefix == 0x66 || prefix == 0xf2;
         if (!Fetch8(&ib, error) || !source(scalar ? (dbl ? 8 : 4) : 16)) return false;
         const int n = scalar ? 1 : (dbl ? 2 : 4);
         for (int i = 0; i < n; ++i)
         {
            const double x = dbl ? XmmD(X[r], i) : XmmF(X[r], i);
            const double y = dbl ? XmmD(s, i) : XmmF(s, i);
            const bool un = x != x || y != y;
            bool t;
            switch (ib & 7)
            {
               case 0: t = !un && x == y; break;
               case 1: t = !un && x < y; break;
               case 2: t = !un && x <= y; break;
               case 3: t = un; break;
               case 4: t = un || x != y; break;
               case 5: t = un || !(x < y); break;
               case 6: t = un || !(x <= y); break;
               default: t = !un; break;
            }
            if (dbl) SetXmmQ(X[r], i, t ? ~0ull : 0);
            else SetXmmD32(X[r], i, t ? ~0u : 0);
         }
         return true;
      }
      case 0xc6:   // SHUFPS SHUFPD
      {
         if (!modRM()) return false;
         uint8_t ib;
         if (!Fetch8(&ib, error) || !source(16)) return false;
         uint8_t t[16];
         if (prefix == 0x66)
         {
            SetXmmQ(t, 0, XmmQ(X[r], ib & 1));
            SetXmmQ(t, 1, XmmQ(s, (ib >> 1) & 1));
         }
         else
         {
            SetXmmD32(t, 0, XmmD32(X[r], ib & 3));
            SetXmmD32(t, 1, XmmD32(X[r], (ib >> 2) & 3));
            SetXmmD32(t, 2, XmmD32(s, (ib >> 4) & 3));
            SetXmmD32(t, 3, XmmD32(s, (ib >> 6) & 3));
         }
         memcpy(X[r], t, 16);
         return true;
      }
      case 0xd4: case 0xfb: case 0xfc: case 0xfd: case 0xfe:   // PADDQ PSUBQ PADDB PADDW PADDD
      case 0xf8: case 0xf9: case 0xfa:                         // PSUBB PSUBW PSUBD
      {
         if (prefix != 0x66) return fail();
         if (!modRM() || !source(16)) return false;
         const unsigned unit = (op == 0xd4 || op == 0xfb) ? 8 : (op == 0xfc || op == 0xf8) ? 1 :
                               (op == 0xfd || op == 0xf9) ? 2 : 4;
         const bool sub = op == 0xfb || (op >= 0xf8 && op <= 0xfa);
         for (unsigned i = 0; i < 16 / unit; ++i)
         {
            uint64_t x = 0, y = 0;
            memcpy(&x, X[r] + i * unit, unit);
            memcpy(&y, s + i * unit, unit);
            const uint64_t v = (sub ? x - y : x + y) & Mask(unit);
            memcpy(X[r] + i * unit, &v, unit);
         }
         return true;
      }
      case 0xd1: case 0xd2: case 0xd3: case 0xe1: case 0xe2: case 0xf1: case 0xf2: case 0xf3:
      {
         // PSRLW D Q, PSRAW D, PSLLW D Q by a register's count
         if (prefix != 0x66) return fail();
         if (!modRM() || !source(16)) return false;
         const uint64_t count = XmmQ(s, 0);
         const unsigned unit = (op == 0xd1 || op == 0xe1 || op == 0xf1) ? 2 :
                               (op == 0xd2 || op == 0xe2 || op == 0xf2) ? 4 : 8;
         const unsigned bits = unit * 8;
         for (unsigned i = 0; i < 16 / unit; ++i)
         {
            uint64_t v = 0;
            memcpy(&v, X[r] + i * unit, unit);
            if (op >= 0xd1 && op <= 0xd3) v = count >= bits ? 0 : v >> count;
            else if (op >= 0xf1) v = count >= bits ? 0 : (v << count) & Mask(unit);
            else v = static_cast<uint64_t>(SignExtend(v, unit) >> (count >= bits ? bits - 1 : count)) & Mask(unit);
            memcpy(X[r] + i * unit, &v, unit);
         }
         return true;
      }
      case 0xda: case 0xde: case 0xea: case 0xee:   // PMINUB PMAXUB PMINSW PMAXSW
      {
         if (prefix != 0x66) return fail();
         if (!modRM() || !source(16)) return false;
         if (op == 0xda || op == 0xde)
            for (int i = 0; i < 16; ++i)
               X[r][i] = op == 0xda ? (X[r][i] < s[i] ? X[r][i] : s[i]) : (X[r][i] > s[i] ? X[r][i] : s[i]);
         else
            for (int i = 0; i < 8; ++i)
            {
               const int16_t x = static_cast<int16_t>(XmmW(X[r], i)), y = static_cast<int16_t>(XmmW(s, i));
               SetXmmW(X[r], i, static_cast<uint16_t>(op == 0xea ? (x < y ? x : y) : (x > y ? x : y)));
            }
         return true;
      }
      case 0x67: case 0x63: case 0x6b:   // PACKUSWB PACKSSWB PACKSSDW
      {
         if (prefix != 0x66) return fail();
         if (!modRM() || !source(16)) return false;
         uint8_t t[16];
         if (op == 0x6b)
         {
            for (int i = 0; i < 8; ++i)
            {
               const int32_t v = static_cast<int32_t>(XmmD32(i < 4 ? X[r] : s, i & 3));
               SetXmmW(t, i, static_cast<uint16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v));
            }
         }
         else
            for (int i = 0; i < 16; ++i)
            {
               const int16_t v = static_cast<int16_t>(XmmW(i < 8 ? X[r] : s, i & 7));
               if (op == 0x67) t[i] = static_cast<uint8_t>(v > 255 ? 255 : v < 0 ? 0 : v);
               else t[i] = static_cast<uint8_t>(static_cast<int8_t>(v > 127 ? 127 : v < -128 ? -128 : v));
            }
         memcpy(X[r], t, 16);
         return true;
      }
      case 0xc4: case 0xc5:   // PINSRW PEXTRW
      {
         if (prefix != 0x66) return fail();
         if (!modRM()) return false;
         uint8_t ib;
         if (!Fetch8(&ib, error)) return false;
         if (op == 0xc4)
         {
            if (!ReadOp(d, o, 2, &a, error)) return false;
            SetXmmW(X[r], ib & 7, static_cast<uint16_t>(a));
            return true;
         }
         if (!o.isRegister) return fail();
         SetReg(r, 4, true, XmmW(X[o.reg], ib & 7));
         return true;
      }
      case 0xf4:   // PMULUDQ
      {
         if (prefix != 0x66) return fail();
         if (!modRM() || !source(16)) return false;
         for (int i = 0; i < 2; ++i)
            SetXmmQ(X[r], i, static_cast<uint64_t>(XmmD32(X[r], 2 * i)) * XmmD32(s, 2 * i));
         return true;
      }
   }
   return fail();
}

// ---- x87 (the runtime's maths falls back to it, a little) ----------------

bool cCpu::ExecuteX87(sDecode &d, uint8_t op, std::string *error)
{
   uint8_t modrm;
   if (!Fetch8(&modrm, error)) return false;
   double *st = m_state.x87;
   unsigned &depth = m_state.x87Depth;
   auto top = [&](unsigned i) -> double & { return st[(depth - 1 - i) & 7]; };
   auto push = [&](double v) { if (depth < 8) ++depth; top(0) = v; };
   auto pop = [&]() -> double { const double v = top(0); if (depth) --depth; return v; };
   const unsigned sub = (modrm >> 3) & 7;

   if ((modrm >> 6) != 3)
   {
      sOperand o;
      unsigned reg;
      if (!DecodeModRM(d, modrm, &o, &reg, error)) return false;
      const uint64_t at = Address(d, o);
      uint64_t v;
      auto f32 = [&](double *out) -> bool { if (!ReadMem(at, 4, &v, error)) return false; float f; uint32_t u = static_cast<uint32_t>(v); memcpy(&f, &u, 4); *out = f; return true; };
      auto f64 = [&](double *out) -> bool { if (!ReadMem(at, 8, &v, error)) return false; memcpy(out, &v, 8); return true; };
      auto i32 = [&](double *out) -> bool { if (!ReadMem(at, 4, &v, error)) return false; *out = static_cast<int32_t>(v); return true; };
      auto i16 = [&](double *out) -> bool { if (!ReadMem(at, 2, &v, error)) return false; *out = static_cast<int16_t>(v); return true; };
      auto arith = [&](unsigned k, double x) {
         double &t = top(0);
         switch (k)
         {
            case 0: t = t + x; break;
            case 1: t = t * x; break;
            case 2: case 3:
            {
               uint16_t f = m_state.x87Status & ~0x4500;
               if (t != t || x != x) f |= 0x4500; else if (t < x) f |= 0x0100; else if (t == x) f |= 0x4000;
               m_state.x87Status = f;
               if (k == 3) pop();
               break;
            }
            case 4: t = t - x; break;
            case 5: t = x - t; break;
            case 6: t = t / x; break;
            default: t = x / t; break;
         }
      };
      double x;
      switch (op)
      {
         case 0xd8: if (!f32(&x)) return false; arith(sub, x); return true;
         case 0xdc: if (!f64(&x)) return false; arith(sub, x); return true;
         case 0xda: if (!i32(&x)) return false; arith(sub, x); return true;
         case 0xde: if (!i16(&x)) return false; arith(sub, x); return true;
         case 0xd9:
            if (sub == 0) { if (!f32(&x)) return false; push(x); return true; }
            if (sub == 2 || sub == 3)
            {
               const float f = static_cast<float>(sub == 3 ? pop() : top(0));
               uint32_t u; memcpy(&u, &f, 4);
               return WriteMem(at, 4, u, error);
            }
            if (sub == 5) { if (!ReadMem(at, 2, &v, error)) return false; m_state.x87Control = static_cast<uint16_t>(v); return true; }
            if (sub == 7) return WriteMem(at, 2, m_state.x87Control, error);
            break;
         case 0xdd:
            if (sub == 0) { if (!f64(&x)) return false; push(x); return true; }
            if (sub == 2 || sub == 3)
            {
               const double f = sub == 3 ? pop() : top(0);
               uint64_t u; memcpy(&u, &f, 8);
               return WriteMem(at, 8, u, error);
            }
            if (sub == 7) return WriteMem(at, 2, m_state.x87Status | ((8 - depth) & 7) << 11, error);
            break;
         case 0xdb:
            if (sub == 0) { if (!i32(&x)) return false; push(x); return true; }
            if (sub == 1 || sub == 2 || sub == 3)
            {
               const double f = sub == 2 ? top(0) : pop();
               const int64_t i = sub == 1 ? static_cast<int64_t>(trunc(f)) : static_cast<int64_t>(nearbyint(f));
               return WriteMem(at, 4, static_cast<uint32_t>(static_cast<int32_t>(i)), error);
            }
            break;
         case 0xdf:
            if (sub == 0) { if (!i16(&x)) return false; push(x); return true; }
            if (sub == 5) { if (!ReadMem(at, 8, &v, error)) return false; push(static_cast<double>(static_cast<int64_t>(v))); return true; }
            if (sub == 7 || sub == 1)
            {
               const double f = pop();
               return WriteMem(at, 8, static_cast<uint64_t>(sub == 1 ? static_cast<int64_t>(trunc(f)) : static_cast<int64_t>(nearbyint(f))), error);
            }
            if (sub == 2 || sub == 3)
            {
               const double f = sub == 3 ? pop() : top(0);
               return WriteMem(at, 2, static_cast<uint16_t>(static_cast<int16_t>(nearbyint(f))), error);
            }
            break;
      }
      return FailAt(error, "unsupported x87 memory instruction", d.start, op);
   }

   const unsigned i = modrm & 7;
   switch (op)
   {
      case 0xd8: case 0xdc: case 0xde:
      {
         double &a0 = (op == 0xd8) ? top(0) : top(i);
         const double b0 = (op == 0xd8) ? top(i) : top(0);
         switch (sub)
         {
            case 0: a0 = a0 + b0; break;
            case 1: a0 = a0 * b0; break;
            case 4: a0 = op == 0xd8 ? a0 - b0 : b0 - a0; break;   // (DC/DE E0: the reversed, as the manual has them)
            case 5: a0 = op == 0xd8 ? b0 - a0 : a0 - b0; break;
            case 6: a0 = op == 0xd8 ? a0 / b0 : b0 / a0; break;
            case 7: a0 = op == 0xd8 ? b0 / a0 : a0 / b0; break;
            default: return FailAt(error, "unsupported x87 compare", d.start, op);
         }
         if (op == 0xde) pop();
         return true;
      }
      case 0xd9:
         if (sub == 0) { push(top(i)); return true; }                 // FLD ST(i)
         if (sub == 1) { const double t = top(0); top(0) = top(i); top(i) = t; return true; }   // FXCH
         if (modrm == 0xe0) { top(0) = -top(0); return true; }        // FCHS
         if (modrm == 0xe1) { top(0) = fabs(top(0)); return true; }   // FABS
         if (modrm == 0xe8) { push(1.0); return true; }
         if (modrm == 0xee) { push(0.0); return true; }
         if (modrm == 0xfa) { top(0) = sqrt(top(0)); return true; }
         if (modrm == 0xfc) { top(0) = nearbyint(top(0)); return true; }
         if (modrm == 0xe4)   // FTST
         {
            uint16_t f = m_state.x87Status & ~0x4500;
            const double t = top(0);
            if (t != t) f |= 0x4500; else if (t < 0) f |= 0x0100; else if (t == 0) f |= 0x4000;
            m_state.x87Status = f;
            return true;
         }
         break;
      case 0xdd:
         if (sub == 2) { top(i) = top(0); return true; }               // FST ST(i)
         if (sub == 3) { top(i) = top(0); pop(); return true; }        // FSTP ST(i)
         if (sub == 0) return true;                                    // FFREE
         break;
      case 0xdf:
         if (modrm == 0xe0)   // FNSTSW AX
         {
            SetReg(kRax, 2, true, m_state.x87Status | (((8 - depth) & 7) << 11));
            return true;
         }
         if (sub == 5 || sub == 6)   // FUCOMIP FCOMIP
         {
            const double x = top(0), y = top(i);
            uint32_t f = m_state.flags & ~(kZF | kPF | kCF);
            if (x != x || y != y) f |= kZF | kPF | kCF; else if (x < y) f |= kCF; else if (x == y) f |= kZF;
            m_state.flags = f;
            pop();
            return true;
         }
         break;
      case 0xdb:
         if (sub == 5 || sub == 6)   // FUCOMI FCOMI
         {
            const double x = top(0), y = top(i);
            uint32_t f = m_state.flags & ~(kZF | kPF | kCF);
            if (x != x || y != y) f |= kZF | kPF | kCF; else if (x < y) f |= kCF; else if (x == y) f |= kZF;
            m_state.flags = f;
            return true;
         }
         if (modrm == 0xe2 || modrm == 0xe3) { if (modrm == 0xe3) depth = 0; return true; }   // FNCLEX FNINIT
         if (sub <= 3)   // FCMOVNB NE NBE NU
         {
            const bool c = sub == 0 ? !(m_state.flags & kCF) : sub == 1 ? !(m_state.flags & kZF) :
                           sub == 2 ? !(m_state.flags & (kCF | kZF)) : !(m_state.flags & kPF);
            if (c) top(0) = top(i);
            return true;
         }
         break;
      case 0xda:
         if (sub <= 3)   // FCMOVB E BE U
         {
            const bool c = sub == 0 ? (m_state.flags & kCF) != 0 : sub == 1 ? (m_state.flags & kZF) != 0 :
                           sub == 2 ? (m_state.flags & (kCF | kZF)) != 0 : (m_state.flags & kPF) != 0;
            if (c) top(0) = top(i);
            return true;
         }
         break;
   }
   return FailAt(error, "unsupported x87 instruction", d.start, op);
}

// ---- running -------------------------------------------------------------

cCpu::eRunResult cCpu::Run(uint64_t stopAddress, uint64_t instructionLimit,
                           std::string *error)
{
   const uint64_t end = m_instructions + instructionLimit;
   while (m_state.rip != stopAddress)
   {
      if (m_host && m_host->Handles(m_state.rip))
      {
         if (!m_host->Invoke(m_state.rip, &m_state, &m_memory, error))
            return kRunFault;
         continue;
      }
      if (instructionLimit && m_instructions >= end)
      {
         if (error) *error = "the guest ran too long";
         return kRunLimit;
      }
      if (!Step(error))
         return kRunFault;
   }
   return kRunStopped;
}

} // namespace osm64
