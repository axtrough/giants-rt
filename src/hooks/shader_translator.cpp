// Instruction layouts and meanings: rex/graphics/format/ucode.h.

#include "shader_translator.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <set>
#include <stdlib.h>

namespace {

constexpr char kXyzw[] = "xyzw";

uint32_t Bits(uint32_t word, int first, int count) { return (word >> first) & ((1u << count) - 1); }

int SignedBits(uint32_t word, int first, int count) {
  return int32_t(word << (32 - first - count)) >> (32 - count);
}

std::string Format(const char* format, ...) {
  char text[768];
  va_list arguments;
  va_start(arguments, format);
  std::vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  return text;
}

struct ControlFlow {
  uint32_t low, high;
  uint32_t Opcode() const { return Bits(high, 12, 4); }
  bool IsExec() const {
    const uint32_t op = Opcode();
    return (op >= 1 && op <= 6) || op == 13 || op == 14;
  }
  bool Ends() const {
    const uint32_t op = Opcode();
    return op == 2 || op == 4 || op == 6 || op == 14;
  }
  bool OnBoolean() const {
    const uint32_t op = Opcode();
    return op == 3 || op == 4 || op == 13 || op == 14 || (op == 11 && !Bits(low, 13, 2));
  }
  bool OnPredicate() const {
    const uint32_t op = Opcode();
    return op == 5 || op == 6 || (op == 11 && !Bits(low, 13, 1) && Bits(low, 14, 1));
  }
  uint32_t Boolean() const { return Bits(high, 2, 8); }
  uint32_t Condition() const { return Bits(high, 10, 1); }
};

class Translator {
 public:
  Translator(const std::vector<uint32_t>& microcode, bool pixel, const uint32_t* booleans)
      : pixel_(pixel), booleans_(booleans) {
    for (uint32_t word : microcode) words_.push_back(_byteswap_ulong(word));
    size_t end = words_.size();  // of the control flow: where the first instruction block starts
    for (size_t i = 0; i + 2 < end; i += 3) {
      const uint32_t a = words_[i], b = words_[i + 1], c = words_[i + 2];
      for (const ControlFlow& flow : {ControlFlow{a, b & 0xFFFF}, ControlFlow{(b >> 16) | (c << 16), c >> 16}}) {
        flow_.push_back(flow);
        if (flow.IsExec()) end = std::min(end, size_t(Bits(flow.low, 0, 12)) * 3);
      }
    }
  }

  const std::vector<ControlFlow>& Flow() const { return flow_; }

  TranslatedShader Translate();

 private:
  void Fail(const std::string& reason) {
    if (result_.error.empty()) result_.error = reason;
  }
  void Line(const std::string& text) { body_ += "  " + text + "\n"; }
  std::string Register(uint32_t index) {
    registers_.insert(index);
    return Format("r%u", index);
  }
  std::string Constant(uint32_t index, bool addressed) {
    if (addressed && !Bits(alu_[1], 29, 1)) Fail("constant addressed by the loop counter");
    return addressed ? Format("C[clamp(a0 + %u, 0, 255)]", index) : Format("C[%u]", index);
  }
  bool IsRegister(int operand) const { return Bits(alu_[2], 31 - operand, 1); }
  // An operand (0-2) with its swizzle, absolute value and sign.
  std::string Source(int operand) {
    const uint32_t index = Bits(alu_[2], 16 - 8 * operand, 8);
    const uint32_t swizzle = Bits(alu_[1], 16 - 8 * operand, 8);
    std::string value;
    bool absolute;
    if (IsRegister(operand)) {
      if (index & 0x40) Fail("register addressed by the loop counter");
      value = Register(index & 0x3F);
      absolute = index & 0x80;
    } else {
      // The first constant operand takes one "addressed" bit, the ones after it the other.
      bool first = true;
      for (int i = 0; i < operand; ++i) first &= IsRegister(i);
      value = Constant(index, Bits(alu_[1], first ? 31 : 30, 1));
      absolute = Bits(alu_[0], 7, 1);
    }
    value += '.';
    for (int i = 0; i < 4; ++i) value += kXyzw[((swizzle >> (2 * i)) + i) & 3];
    if (absolute) value = "abs(" + value + ")";
    return Bits(alu_[1], 26 - operand, 1) ? "(-" + value + ")" : value;
  }
  void Fetch(const uint32_t words[3]);
  void VertexFetch(const uint32_t words[3]);
  void Alu();
  std::string VectorOperation(uint32_t opcode);
  std::string ScalarOperation(uint32_t opcode);
  void Store(bool vector, uint32_t mask, const char* value);

  bool pixel_;
  const uint32_t* booleans_;
  std::vector<uint32_t> words_;
  std::vector<ControlFlow> flow_;
  const uint32_t* alu_ = nullptr;
  std::string body_;
  std::set<uint32_t> registers_;
  uint32_t vertex_stream_ = 0, vertex_stride_ = 0;
  int logarithms_ = 0, logarithm_ = 0;  // in all, and the number of the next
  // By register * 4 + component: the logarithm it holds, or a multiple of it.
  std::map<uint32_t, int> logarithm_of_;
  std::map<uint32_t, int> light_uses_;  // by constant
  TranslatedShader result_;
};

void Translator::Fetch(const uint32_t words[3]) {
  if (Bits(words[0], 0, 5) == 0) return VertexFetch(words);
  if (Bits(words[0], 0, 5) != 1) return Fail(Format("fetch operation %u", Bits(words[0], 0, 5)));
  const uint32_t dimensions = Bits(words[2], 14, 2) + 1;
  if (dimensions > 2) return Fail("a texture that isn't 2D");
  if (!pixel_) return Fail("a texture in a vertex shader");
  if (Bits(words[0], 11, 1) || Bits(words[0], 18, 1)) return Fail("register addressed by the loop counter");
  if (Bits(words[0], 25, 1) || Bits(words[2], 16, 10)) return Fail("texture coordinates in texels");
  const uint32_t sampler = Bits(words[0], 20, 5), swizzle = Bits(words[0], 26, 6);
  if (sampler > 15) return Fail(Format("sampler %u", sampler));
  result_.textures |= 1u << sampler;
  const std::string source = Register(Bits(words[0], 5, 6));
  Line(dimensions == 1 ? Format("f = Fetch(%u, float2(%s.%c, 0));", sampler, source.c_str(), kXyzw[swizzle & 3])
                       : Format("f = Fetch(%u, %s.%c%c);", sampler, source.c_str(), kXyzw[swizzle & 3],
                                kXyzw[(swizzle >> 2) & 3]));
}

void Translator::VertexFetch(const uint32_t words[3]) {
  if (pixel_) return Fail("a vertex fetch in a pixel shader");
  if (Bits(words[0], 11, 1) || Bits(words[0], 18, 1)) return Fail("register addressed by the loop counter");
  if (!Bits(words[1], 30, 1)) {  // a full fetch: the ones after it may reuse its address
    const uint32_t constant = Bits(words[0], 20, 5) * 3 + Bits(words[0], 25, 2);
    auto it = std::find(result_.streams.begin(), result_.streams.end(), constant);
    vertex_stream_ = uint32_t(it - result_.streams.begin());
    if (it == result_.streams.end()) result_.streams.push_back(constant);
    vertex_stride_ = Bits(words[2], 0, 8);
    Line(Format("address = int(floor(%s.%c%s)) * %u;", Register(Bits(words[0], 5, 6)).c_str(),
                kXyzw[Bits(words[0], 30, 2)], Bits(words[1], 15, 1) ? " + 0.5" : "", vertex_stride_ * 4));
  }
  const int offset = SignedBits(words[2], 8, 23) * 4;
  auto word = [&](int i) { return Format("Vertex(%u, address + %d)", vertex_stream_, offset + 4 * i); };
  const uint32_t format = Bits(words[1], 16, 6);
  const bool is_signed = Bits(words[1], 12, 1), integer = Bits(words[1], 13, 1);
  // Packed whole numbers: shifts and sizes of the components.
  auto packed = [&](int x, int y, int z, int w) {
    const int sizes[] = {x, y, z, w};
    std::string values[4] = {"0", "0", "0", "1"};
    int shift = 0;
    for (int i = 0; i < 4; ++i) {
      if (!sizes[i]) continue;
      const int size = sizes[i];
      const std::string source = shift >= 32 ? "q" : "p";
      const int up = 32 - shift % 32 - size;
      values[i] = Format("float(%s(%s << %d) >> %d)", is_signed ? "int" : "", source.c_str(), up, 32 - size);
      shift += size;
      if (integer) continue;
      if (!is_signed) values[i] += Format(" / %u.0", (1u << size) - 1);
      else if (Bits(words[1], 14, 1)) values[i] = Format("(2 * %s + 1) / %u.0", values[i].c_str(), (1u << size) - 1);
      else values[i] = Format("max(%s / %u.0, -1)", values[i].c_str(), (1u << (size - 1)) - 1);
    }
    Line(Format("p = %s;", word(0).c_str()));
    if (shift > 32) Line(Format("q = %s;", word(1).c_str()));
    Line("f = float4(" + values[0] + ", " + values[1] + ", " + values[2] + ", " + values[3] + ");");
  };
  auto floats = [&](int count) {
    std::string list;
    for (int i = 0; i < 4; ++i) {
      list += i < count ? "asfloat(" + word(i) + ")" : i == 3 ? "1" : "0";
      if (i < 3) list += ", ";
    }
    Line("f = float4(" + list + ");");
  };
  switch (format) {
    case 6: packed(8, 8, 8, 8); break;
    case 7: packed(10, 10, 10, 2); break;
    case 25: packed(16, 16, 0, 0); break;
    case 26: packed(16, 16, 16, 16); break;
    case 31:
      Line(Format("p = %s;", word(0).c_str()));
      Line("f = float4(f16tof32(p), f16tof32(p >> 16), 0, 1);");
      break;
    case 32:
      Line(Format("p = %s; q = %s;", word(0).c_str(), word(1).c_str()));
      Line("f = float4(f16tof32(p), f16tof32(p >> 16), f16tof32(q), f16tof32(q >> 16));");
      break;
    case 36: floats(1); break;
    case 37: floats(2); break;
    case 57: floats(3); break;
    case 38: floats(4); break;
    default: return Fail(Format("vertex format %u", format));
  }
  if (const int exponent = SignedBits(words[1], 24, 6)) Line(Format("f *= exp2(%d);", exponent));
}

std::string Translator::VectorOperation(uint32_t opcode) {
  const std::string a = Source(0);
  auto b = [&] { return Source(1); };
  auto c = [&] { return Source(2); };
  auto kill = [&](const char* compare) {
    Line("kill = any(" + a + " " + compare + " " + b() + ");");
    Line("if (kill) discard;");
    return std::string("kill ? 1.0 : 0.0");
  };
  auto push = [&](const char* compare) {
    Line("x = " + a + "; y = " + b() + ";");
    Line(Format("p0 = x.w == 0 && y.w %s 0;", compare));
    return Format("x.x == 0 && y.x %s 0 ? 0.0 : x.x + 1", compare);
  };
  switch (opcode) {
    case 0: return a + " + " + b();
    case 1: return "Mul(" + a + ", " + b() + ")";
    case 2: return "Max(" + a + ", " + b() + ")";
    case 3: return "Min(" + a + ", " + b() + ")";
    case 4: return "float4(" + a + " == " + b() + ")";
    case 5: return "float4(" + a + " > " + b() + ")";
    case 6: return "float4(" + a + " >= " + b() + ")";
    case 7: return "float4(" + a + " != " + b() + ")";
    case 8: return "frac(" + a + ")";
    case 9: return "trunc(" + a + ")";
    case 10: return "floor(" + a + ")";
    case 11: return "Mul(" + a + ", " + b() + ") + " + c();
    case 12: return a + " == 0 ? " + b() + " : " + c();
    case 13: return a + " >= 0 ? " + b() + " : " + c();
    case 14: return a + " > 0 ? " + b() + " : " + c();
    case 15: return "dot(Mul(" + a + ", " + b() + "), 1)";
    case 16:
      // Only light directions are used like this: dp3 normal, -direction.
      if (!IsRegister(1) && Bits(alu_[1], 25, 1)) ++light_uses_[Bits(alu_[2], 8, 8)];
      return "dot(Mul(" + a + ", " + b() + ").xyz, 1)";
    case 17: return "dot(Mul(" + a + ", " + b() + ").xy, 1) + " + c() + ".x";
    case 19: return "max(max(" + a + ".x, " + a + ".y), max(" + a + ".z, " + a + ".w))";
    case 20: return push("==");
    case 21: return push("!=");
    case 22: return push(">");
    case 23: return push(">=");
    case 24: return kill("==");
    case 25: return kill(">");
    case 26: return kill(">=");
    case 27: return kill("!=");
    case 28:
      Line("x = " + a + "; y = " + b() + ";");
      return "float4(1, Mul(x, y).y, x.z, y.w)";
    case 29:
      Line("a0 = int(clamp(floor(" + a + ".w + 0.5), -256, 255));");
      return "Max(" + a + ", " + b() + ")";
    default: Fail(Format("vector operation %u", opcode)); return "0";
  }
}

std::string Translator::ScalarOperation(uint32_t opcode) {
  if (opcode == 50) return "ps";
  if (opcode >= 42 && opcode <= 47) {
    // A constant's w and a register's x, the register's number put together from spare bits.
    const uint32_t swizzle = Bits(alu_[1], 0, 8);
    const bool first = IsRegister(0) && IsRegister(1), absolute = Bits(alu_[0], 7, 1),
               negative = Bits(alu_[1], 24, 1);
    std::string a = Constant(Bits(alu_[2], 0, 8), Bits(alu_[1], first ? 31 : 30, 1)) + "." +
                    kXyzw[((swizzle >> 6) + 3) & 3];
    std::string b = Register((opcode & 1) | (Bits(alu_[2], 29, 1) << 1) | (swizzle & 0x3C)) + "." +
                    kXyzw[swizzle & 3];
    for (std::string* value : {&a, &b}) {
      if (absolute) *value = "abs(" + *value + ")";
      if (negative) *value = "(-" + *value + ")";
    }
    if (opcode < 44) return "Mul(" + a + ", " + b + ").x";
    return a + (opcode < 46 ? " + " : " - ") + b;
  }
  const std::string a = Source(2) + ".w", b = Source(2) + ".x";
  auto predicate = [&](const char* compare) {
    Line("p0 = " + a + " " + compare + " 0;");
    return std::string("p0 ? 0.0 : 1.0");
  };
  auto kill = [&](const char* compare) {
    Line("kill = " + a + " " + compare + ";");
    Line("if (kill) discard;");
    return std::string("kill ? 1.0 : 0.0");
  };
  switch (opcode) {
    case 0: return a + " + " + b;
    case 1: return a + " + ps";
    case 2: return "Mul(" + a + ", " + b + ").x";
    case 3: return "Mul(" + a + ", ps).x";
    case 5: return a + " >= " + b + " ? " + a + " : " + b;
    case 6: return a + " < " + b + " ? " + a + " : " + b;
    case 7: return a + " == 0 ? 1.0 : 0.0";
    case 8: return a + " > 0 ? 1.0 : 0.0";
    case 9: return a + " >= 0 ? 1.0 : 0.0";
    case 10: return a + " != 0 ? 1.0 : 0.0";
    case 11: return "frac(" + a + ")";
    case 12: return "trunc(" + a + ")";
    case 13: return "floor(" + a + ")";
    case 14: {
      // The powers of highlights: for each texture layer three, one per light.
      const uint32_t swizzle = Bits(alu_[1], 0, 8), index = Bits(alu_[2], 0, 6);
      const auto from = logarithm_of_.find(index * 4 + (((swizzle >> 6) + 3) & 3));
      if (from == logarithm_of_.end() || logarithms_ % 3) return "min(exp2(" + a + "), 1e12)";
      return Format("Highlight(%d, %s, cosine[%d])", from->second / 3, a.c_str(), from->second);
    }
    case 15:
    case 16: {
      if (logarithm_ < 16) Line(Format("cosine[%d] = %s;", logarithm_, a.c_str()));
      return "max(log2(" + a + "), -1e12)";
    }
    // Bounded, so that some of them multiplied with each other still have an end: Mul() relies on it.
    case 17:
    case 19: return "clamp(1 / " + a + ", -1e12, 1e12)";
    case 18: return a + " == 0 ? 0 : clamp(1 / " + a + ", -1e12, 1e12)";
    case 20:
    case 22: return "min(rsqrt(" + a + "), 1e12)";
    case 21: return a + " == 0 ? 0 : min(rsqrt(" + a + "), 1e12)";
    case 23:
    case 24:
      Line("a0 = int(clamp(floor(" + a + (opcode == 23 ? " + 0.5" : "") + "), -256, 255));");
      return a + " >= " + b + " ? " + a + " : " + b;
    case 25: return a + " - " + b;
    case 26: return a + " - ps";
    case 27: return predicate("==");
    case 28: return predicate("!=");
    case 29: return predicate(">");
    case 30: return predicate(">=");
    case 31:
      Line("p0 = " + a + " == 1;");
      return "p0 ? 0.0 : " + a + " == 0 ? 1.0 : " + a;
    case 32:
      Line("p0 = " + a + " <= 1;");
      return "p0 ? 0.0 : " + a + " - 1";
    case 33: Line("p0 = false;"); return "3.4e38";
    case 34: Line("p0 = " + a + " == 0;"); return "p0 ? 0.0 : " + a;
    case 35: return kill("== 0");
    case 36: return kill("> 0");
    case 37: return kill(">= 0");
    case 38: return kill("!= 0");
    case 39: return kill("== 1");
    case 40: return "sqrt(max(" + a + ", 0))";
    case 48: return "sin(" + a + ")";
    case 49: return "cos(" + a + ")";
    default: Fail(Format("scalar operation %u", opcode)); return "0";
  }
}

void Translator::Store(bool vector, uint32_t mask, const char* value) {
  if (!mask) return;
  const bool exported = Bits(alu_[0], 15, 1);
  uint32_t index = Bits(alu_[0], vector || exported ? 0 : 8, 6);
  if (Bits(alu_[0], vector || exported ? 6 : 14, 1) && !exported) {
    return Fail("register addressed by the loop counter");
  }
  std::string components;
  for (int i = 0; i < 4; ++i) {
    if (mask & (1u << i)) components += kXyzw[i];
  }
  std::string target;
  if (!exported) {
    target = Register(index);
  } else if (index < 16) {
    target = Format("o[%u]", index);
  } else if (index == 62 && !pixel_) {
    target = "position";
  } else if (index == 61 && pixel_) {
    target = "position";
    result_.writes_depth = true;
  } else if (index == 63 && !pixel_) {
    return;  // point size and edge flags
  } else {
    return Fail(Format("export %u", index));
  }
  Line(target + "." + components + " = " + value + (vector ? "." + components : "") + ";");
}

void Translator::Alu() {
  const uint32_t vector = Bits(alu_[2], 24, 5), scalar = Bits(alu_[0], 26, 6);
  uint32_t vector_mask = Bits(alu_[0], 16, 4), scalar_mask = Bits(alu_[0], 20, 4), zeros = 0, ones = 0;
  if (Bits(alu_[0], 15, 1)) {  // exports: both masks set mean one, none and a flag mean zero
    ones = vector_mask & scalar_mask;
    zeros = Bits(alu_[0], 14, 1) ? ~(vector_mask | scalar_mask) & 15 : 0;
    vector_mask &= ~ones;
    scalar_mask &= ~ones;
  }
  const bool vector_acts = vector_mask || (vector >= 20 && vector <= 27) || vector == 29;
  // Both operations read the registers before either writes.
  if (vector_acts) {
    const std::string value = VectorOperation(vector);
    Line((Bits(alu_[0], 24, 1) ? "v = saturate(" : "v = (") + value + ");");
  }
  if (scalar != 50) Line("ps = " + ScalarOperation(scalar) + ";");
  if (!Bits(alu_[0], 15, 1)) {
    std::map<uint32_t, int> now;
    for (uint32_t i = 0; i < 4; ++i) {
      if (vector_mask & (1u << i)) {
        int& number = now[Bits(alu_[0], 0, 6) * 4 + i];
        number = -1;
        for (int operand = 0; operand < 2 && vector == 1; ++operand) {
          const uint32_t from = Bits(alu_[2], 16 - 8 * operand, 6) * 4 +
                                (((Bits(alu_[1], 16 - 8 * operand, 8) >> (2 * i)) + i) & 3);
          const auto it = logarithm_of_.find(from);
          if (IsRegister(operand) && it != logarithm_of_.end()) number = it->second;
        }
      }
      if (scalar_mask & (1u << i)) {
        now[Bits(alu_[0], 8, 6) * 4 + i] = scalar == 15 || scalar == 16 ? logarithm_ : -1;
      }
    }
    for (const auto& [component, number] : now) {
      if (number < 0 || number > 15) logarithm_of_.erase(component);
      else logarithm_of_[component] = number;
    }
  }
  logarithm_ += scalar == 15 || scalar == 16;
  if (scalar_mask) Line(Bits(alu_[0], 25, 1) ? "s = saturate(ps);" : "s = ps;");
  Store(true, vector_mask, "v");
  Store(false, scalar_mask, "s");
  Store(false, ones, "1");
  Store(false, zeros, "0");
}

TranslatedShader Translator::Translate() {
  for (const ControlFlow& flow : flow_) {
    for (uint32_t k = 0; flow.IsExec() && k < Bits(flow.low, 12, 3); ++k) {
      const size_t at = size_t(Bits(flow.low, 0, 12) + k) * 3;
      const uint32_t scalar = at < words_.size() ? Bits(words_[at], 26, 6) : 0;
      logarithms_ += !Bits(flow.low, 16 + 2 * k, 1) && (scalar == 15 || scalar == 16);
    }
  }
  for (uint32_t n = 0; n < flow_.size() && result_.error.empty(); ++n) {
    const ControlFlow& flow = flow_[n];
    const uint32_t opcode = flow.Opcode();
    if (opcode == 0 || opcode == 12 || opcode == 15) continue;  // nothing, allocations
    if (!flow.IsExec() && opcode != 11) {
      Fail(Format("control flow %u", opcode));
      break;
    }
    // Jumps only go forward: what they pass over is skipped.
    std::string condition = Format("pc <= %u", n);
    if (flow.OnBoolean()) {
      const uint32_t index = flow.Boolean();
      condition += ((booleans_[index / 32] >> (index % 32)) & 1) == flow.Condition() ? " && true" : " && false";
    } else if (flow.OnPredicate()) {
      condition += flow.Condition() ? " && p0" : " && !p0";
    }
    if (opcode == 11) {
      const uint32_t target = Bits(flow.low, 0, 13);
      if (target <= n) Fail("a jump back");
      Line(Format("if (%s) pc = %u;", condition.c_str(), target));
      continue;
    }
    Line("if (" + condition + ") {");
    const uint32_t address = Bits(flow.low, 0, 12), count = Bits(flow.low, 12, 3);
    for (uint32_t k = 0; k < count; ++k) {
      const size_t at = size_t(address + k) * 3;
      if (at + 3 > words_.size()) {
        Fail("cut short");
        break;
      }
      const uint32_t* words = &words_[at];
      const bool fetch = Bits(flow.low, 16 + 2 * k, 1);
      const bool predicated = Bits(words[1], fetch ? 31 : 28, 1);
      if (predicated) {
        Line(Bits(fetch ? words[2] : words[1], fetch ? 31 : 27, 1) ? "if (p0) {" : "if (!p0) {");
      }
      if (fetch) {
        Fetch(words);
        const uint32_t swizzle = Bits(words[1], 0, 12);
        const std::string target = Register(Bits(words[0], 12, 6));
        for (int i = 0; i < 4; ++i) {
          const uint32_t from = (swizzle >> (3 * i)) & 7;
          if (from == 7) continue;  // kept
          Line(Format("%s.%c = %s;", target.c_str(), kXyzw[i],
                      from < 4 ? Format("f.%c", kXyzw[from]).c_str() : from == 5 ? "1" : "0"));
        }
      } else {
        alu_ = words;
        Alu();
      }
      if (predicated) Line("}");
    }
    Line("}");
    if (flow.Ends()) Line(Format("if (pc <= %u) pc = 4096;", n));
  }
  if (!result_.error.empty()) return result_;
  if (!light_uses_.empty()) {
    const auto [first, uses] = *light_uses_.begin();
    result_.lights = int(first);
    // 9: after three highlight colours of its own. Baked light needs each light twice, on the vertex
    // normal and on the normal map's.
    result_.lit = first == 9 || (uses == 1 && first > 3);
    result_.shines = first == 9 ? 6 : first == 6 && uses > 1 ? 3 : first == 3 && uses == 1 ? 0 : -1;
  }
  std::string code = "void Shader(float4 input[16], out float4 o[16], out float4 position) {\n";
  for (uint32_t index : registers_) {
    code += Format("  float4 r%u = %s;\n", index, index < 16 ? Format("input[%u]", index).c_str() : "0");
  }
  code += "  float4 v = 0, f = 0, x = 0, y = 0;\n  float ps = 0, s = 0, cosine[16] = (float[16])0;\n"
          "  bool p0 = false, kill = false;\n  int a0 = 0, pc = 0, address = 0;\n  uint p = 0, q = 0;\n"
          "  o = (float4[16])0;\n  position = 0;\n";
  result_.code = code + body_ + "}\n";
  return result_;
}

}  // namespace

std::vector<uint32_t> ShaderBooleans(const std::vector<uint32_t>& microcode) {
  std::set<uint32_t> used;
  for (const ControlFlow& flow : Translator(microcode, false, nullptr).Flow()) {
    if (flow.OnBoolean()) used.insert(flow.Boolean());
  }
  return {used.begin(), used.end()};
}

TranslatedShader TranslateShader(const std::vector<uint32_t>& microcode, bool pixel,
                                 const uint32_t booleans[8]) {
  return Translator(microcode, pixel, booleans).Translate();
}
