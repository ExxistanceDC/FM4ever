#include "vulkan/wrap_patch.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>

namespace renderer::vulkan {

WrapMode WrapModeFromEnvironment() {
  static const WrapMode mode = [] {
    const char* value = FM4_TEST_ENV("FM4_VULKAN_WRAP_PS");
    // Unset (the default) or 1: barycentric where the device has the extension; 0: the geometry
    // shader; 2: the derivative form (a test).
    const int v = value && *value ? std::atoi(value) : 1;
    return v == 1 ? WrapMode::kBarycentric : v == 2 ? WrapMode::kDerivative : WrapMode::kGeometryShader;
  }();
  return mode;
}

namespace {

// SPIR-V opcodes, decorations and enumerants used here (the SPIR-V 1.6 specification).
enum : uint32_t {
  kOpExtension = 10, kOpExtInstImport = 11, kOpExtInst = 12, kOpMemoryModel = 14, kOpEntryPoint = 15,
  kOpCapability = 17, kOpTypeBool = 20, kOpTypeInt = 21, kOpTypeFloat = 22, kOpTypeVector = 23,
  kOpTypeArray = 28, kOpTypePointer = 32, kOpConstant = 43, kOpFunction = 54, kOpVariable = 59,
  kOpLoad = 61, kOpStore = 62, kOpAccessChain = 65, kOpDecorate = 71, kOpMemberDecorate = 72,
  kOpDecorationGroup = 73, kOpGroupDecorate = 74, kOpGroupMemberDecorate = 75, kOpCompositeExtract = 81, kOpCompositeInsert = 82,
  kOpFAdd = 129, kOpFSub = 131, kOpFMul = 133, kOpLogicalOr = 166, kOpSelect = 169, kOpFOrdLessThan = 184,
  kOpFUnordNotEqual = 183, kOpFwidth = 209, kOpDecorateId = 332, kOpDecorateString = 5632,
  kOpMemberDecorateString = 5633,
};
enum : uint32_t {
  kDecorationNoPerspective = 13, kDecorationFlat = 14, kDecorationCentroid = 16, kDecorationSample = 17,
  kDecorationBuiltIn = 11, kDecorationLocation = 30, kDecorationPerVertexKHR = 5285,
};
enum : uint32_t { kBuiltInBaryCoordKHR = 5286, kBuiltInBaryCoordNoPerspKHR = 5287 };
enum : uint32_t { kStorageInput = 1, kStorageOutput = 3 };
enum : uint32_t { kCapabilityFragmentBarycentricKHR = 5284 };
enum : uint32_t { kGlslRoundEven = 2, kGlslFract = 10 };

using Inst = std::vector<uint32_t>;

uint32_t OpOf(const Inst& i) { return i[0] & 0xFFFF; }
Inst Make(uint32_t op, std::initializer_list<uint32_t> operands) {
  Inst i;
  i.push_back(uint32_t(operands.size() + 1) << 16 | op);
  i.insert(i.end(), operands);
  return i;
}
bool IsAnnotation(uint32_t op) {
  return op == kOpDecorate || op == kOpMemberDecorate || op == kOpDecorationGroup || op == kOpGroupDecorate ||
         op == kOpGroupMemberDecorate || op == kOpDecorateId || op == kOpDecorateString ||
         op == kOpMemberDecorateString;
}
std::vector<uint32_t> StringWords(const char* s) {
  std::vector<uint32_t> w((std::strlen(s) + 4) / 4, 0);
  std::memcpy(w.data(), s, std::strlen(s));
  return w;
}

class Module {
 public:
  bool Parse(const std::vector<uint32_t>& words) {
    if (words.size() < 5 || words[0] != 0x07230203) return false;
    header_.assign(words.begin(), words.begin() + 5);
    bound_ = words[3];
    for (size_t at = 5; at < words.size();) {
      const uint32_t count = words[at] >> 16;
      if (!count || at + count > words.size()) return false;
      insts_.emplace_back(words.begin() + ptrdiff_t(at), words.begin() + ptrdiff_t(at + count));
      at += count;
    }
    return true;
  }
  std::vector<uint32_t> Write() {
    std::vector<uint32_t> out = header_;
    out[3] = bound_;
    for (Inst& i : insts_) {
      i[0] = uint32_t(i.size()) << 16 | OpOf(i);
      out.insert(out.end(), i.begin(), i.end());
    }
    return out;
  }
  uint32_t NewId() { return bound_++; }
  std::vector<Inst>& insts() { return insts_; }

  // Declarations (types, constants, global variables) go at the end of their section, before the
  // first function, in the order they are made.
  size_t FunctionsStart() const {
    for (size_t i = 0; i < insts_.size(); ++i) {
      if (OpOf(insts_[i]) == kOpFunction) return i;
    }
    return insts_.size();
  }
  void AddDeclaration(Inst inst) { insts_.insert(insts_.begin() + ptrdiff_t(FunctionsStart()), std::move(inst)); }
  // A type whose operands are these (the result id is word 1), made if the module has none.
  uint32_t Type(uint32_t op, std::initializer_list<uint32_t> operands) {
    for (const Inst& i : insts_) {
      if (OpOf(i) == op && i.size() == operands.size() + 2 && std::equal(operands.begin(), operands.end(), i.begin() + 2)) {
        return i[1];
      }
    }
    const uint32_t id = NewId();
    Inst inst;
    inst.push_back(0);
    inst.push_back(id);
    inst.insert(inst.end(), operands);
    inst[0] = uint32_t(inst.size()) << 16 | op;
    AddDeclaration(std::move(inst));
    return id;
  }
  uint32_t Constant(uint32_t type, uint32_t value) {
    for (const Inst& i : insts_) {
      if (OpOf(i) == kOpConstant && i.size() == 4 && i[1] == type && i[3] == value) return i[2];
    }
    const uint32_t id = NewId();
    AddDeclaration(Make(kOpConstant, {type, id, value}));
    return id;
  }
  uint32_t Float() { return Type(kOpTypeFloat, {32}); }
  uint32_t Uint() { return Type(kOpTypeInt, {32, 0}); }
  uint32_t FloatConstant(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    return Constant(Float(), bits);
  }
  // A new pointer type (pointer types may repeat).
  uint32_t Pointer(uint32_t storage, uint32_t type) { return Type(kOpTypePointer, {storage, type}); }
  uint32_t Variable(uint32_t pointer, uint32_t storage) {
    const uint32_t id = NewId();
    AddDeclaration(Make(kOpVariable, {pointer, id, storage}));
    AddInterface(id);
    return id;
  }
  void AddInterface(uint32_t id) {
    for (Inst& i : insts_) {
      if (OpOf(i) == kOpEntryPoint) i.push_back(id);
    }
  }
  void Decorate(std::initializer_list<uint32_t> operands) {
    size_t at = 0;
    for (size_t i = 0; i < insts_.size(); ++i) {
      if (IsAnnotation(OpOf(insts_[i]))) at = i + 1;
    }
    insts_.insert(insts_.begin() + ptrdiff_t(at), Make(kOpDecorate, operands));
  }
  void Capability(uint32_t capability) {
    size_t at = 0;
    for (size_t i = 0; i < insts_.size(); ++i) {
      if (OpOf(insts_[i]) != kOpCapability) continue;
      if (insts_[i][1] == capability) return;
      at = i + 1;
    }
    insts_.insert(insts_.begin() + ptrdiff_t(at), Make(kOpCapability, {capability}));
  }
  void Extension(const char* name) {
    size_t at = 0;
    for (size_t i = 0; i < insts_.size(); ++i) {
      const uint32_t op = OpOf(insts_[i]);
      if (op == kOpExtension) {
        const std::vector<uint32_t> w = StringWords(name);
        if (insts_[i].size() == w.size() + 1 && std::equal(w.begin(), w.end(), insts_[i].begin() + 1)) return;
      }
      if (op == kOpCapability || op == kOpExtension) at = i + 1;
    }
    Inst inst = {0};
    const std::vector<uint32_t> w = StringWords(name);
    inst.insert(inst.end(), w.begin(), w.end());
    inst[0] = kOpExtension;
    insts_.insert(insts_.begin() + ptrdiff_t(at), std::move(inst));
  }
  uint32_t Glsl() {
    const std::vector<uint32_t> w = StringWords("GLSL.std.450");
    size_t at = 0;
    for (size_t i = 0; i < insts_.size(); ++i) {
      const uint32_t op = OpOf(insts_[i]);
      if (op == kOpExtInstImport && insts_[i].size() == w.size() + 2 &&
          std::equal(w.begin(), w.end(), insts_[i].begin() + 2)) {
        return insts_[i][1];
      }
      if (op == kOpCapability || op == kOpExtension || op == kOpExtInstImport) at = i + 1;
    }
    const uint32_t id = NewId();
    Inst inst = {0, id};
    inst.insert(inst.end(), w.begin(), w.end());
    inst[0] = kOpExtInstImport;
    insts_.insert(insts_.begin() + ptrdiff_t(at), std::move(inst));
    return id;
  }

  // The global variable of this storage class at this location (none: 0), and its decorations.
  uint32_t VariableAt(uint32_t storage, uint32_t location, std::vector<uint32_t>* decorations) {
    std::map<uint32_t, uint32_t> storage_of;
    for (const Inst& i : insts_) {
      if (OpOf(i) == kOpVariable && i.size() >= 4) storage_of[i[2]] = i[3];
    }
    uint32_t found = 0;
    for (const Inst& i : insts_) {
      if (OpOf(i) == kOpDecorate && i.size() == 4 && i[2] == kDecorationLocation && i[3] == location &&
          storage_of.count(i[1]) && storage_of[i[1]] == storage) {
        if (found) return 0;  // two variables share it (components): not expected
        found = i[1];
      }
    }
    if (found && decorations) {
      for (const Inst& i : insts_) {
        if (OpOf(i) == kOpDecorate && i.size() >= 3 && i[1] == found) decorations->push_back(i[2]);
      }
    }
    return found;
  }
  // The access chains of `variable` with one constant index `component`.
  std::vector<uint32_t> ComponentPointers(uint32_t variable, uint32_t component) {
    std::map<uint32_t, uint32_t> constants;
    for (const Inst& i : insts_) {
      if (OpOf(i) == kOpConstant && i.size() == 4) constants[i[2]] = i[3];
    }
    std::vector<uint32_t> out;
    for (const Inst& i : insts_) {
      if (OpOf(i) == kOpAccessChain && i.size() == 5 && i[3] == variable && constants.count(i[4]) &&
          constants[i[4]] == component) {
        out.push_back(i[2]);
      }
    }
    return out;
  }
  // The type a global variable holds.
  uint32_t PointeeOf(uint32_t variable) {
    uint32_t pointer = 0;
    for (const Inst& i : insts_) {
      if (OpOf(i) == kOpVariable && i.size() >= 4 && i[2] == variable) pointer = i[1];
    }
    for (const Inst& i : insts_) {
      if (OpOf(i) == kOpTypePointer && i.size() == 4 && i[1] == pointer) return i[3];
    }
    return 0;
  }
 private:
  std::vector<uint32_t> header_;
  uint32_t bound_ = 0;
  std::vector<Inst> insts_;
};

bool PatchVertex(WrapMode mode, const WrapComponent& c, Module& m, std::string* error, std::string* notes) {
  const uint32_t output = m.VariableAt(kStorageOutput, c.location, nullptr);
  if (!output) {
    *error = "vertex shader: no output variable at the interpolator's location";
    return false;
  }
  const std::vector<uint32_t> pointers = m.ComponentPointers(output, c.component);
  const uint32_t f = m.Float();
  const bool scalar = m.PointeeOf(output) == f;
  const uint32_t copy = m.Variable(m.Pointer(kStorageOutput, f), kStorageOutput);
  m.Decorate({copy, kDecorationLocation, c.new_location});
  const uint32_t glsl = mode == WrapMode::kDerivative ? m.Glsl() : 0;
  const uint32_t half = mode == WrapMode::kDerivative ? m.FloatConstant(0.5f) : 0;
  size_t stores = 0;
  std::vector<Inst>& insts = m.insts();
  for (size_t i = m.FunctionsStart(); i < insts.size(); ++i) {
    if (OpOf(insts[i]) != kOpStore || insts[i].size() < 3) continue;
    const bool whole = insts[i][1] == output;
    if (!whole && std::find(pointers.begin(), pointers.end(), insts[i][1]) == pointers.end()) continue;
    uint32_t value = insts[i][2];
    std::vector<Inst> add;
    if (whole && !scalar) {
      if (notes) *notes += "the vertex shader stores the whole vector; ";
      // A store of the whole vector: its component.
      const uint32_t part = m.NewId();
      add.push_back(Make(kOpCompositeExtract, {f, part, value, c.component}));
      value = part;
    }
    if (mode == WrapMode::kDerivative) {
      // The copy fract(v + 0.5): its seam half a unit from the value's.
      const uint32_t shifted = m.NewId(), fraction = m.NewId();
      add.push_back(Make(kOpFAdd, {f, shifted, value, half}));
      add.push_back(Make(kOpExtInst, {f, fraction, glsl, kGlslFract, shifted}));
      add.push_back(Make(kOpStore, {copy, fraction}));
    } else {
      add.push_back(Make(kOpStore, {copy, value}));
    }
    insts.insert(insts.begin() + ptrdiff_t(i + 1), add.begin(), add.end());
    i += add.size();
    ++stores;
  }
  if (!stores) {
    *error = "vertex shader: no store to the wrapped component";
    return false;
  }
  return true;
}

bool PatchPixel(WrapMode mode, const WrapComponent& c, Module& m, std::string* error, std::string* notes) {
  std::vector<uint32_t> decorations;
  const uint32_t input = m.VariableAt(kStorageInput, c.location, &decorations);
  if (!input) return true;  // the shader does not read the interpolator
  auto has = [&](uint32_t d) { return std::find(decorations.begin(), decorations.end(), d) != decorations.end(); };
  if (has(kDecorationFlat)) {
    *error = "pixel shader: the wrapped interpolator is flat";
    return false;
  }
  const std::vector<uint32_t> pointers = m.ComponentPointers(input, c.component);
  // The loads of the component.
  std::vector<size_t> loads;
  std::vector<Inst>& insts = m.insts();
  for (size_t i = m.FunctionsStart(); i < insts.size(); ++i) {
    if (OpOf(insts[i]) == kOpLoad && insts[i].size() >= 4 &&
        (insts[i][3] == input || std::find(pointers.begin(), pointers.end(), insts[i][3]) != pointers.end())) {
      loads.push_back(i);
    }
  }
  if (loads.empty()) return true;  // the shader does not read it
  const uint32_t f = m.Float(), u = m.Uint(), b = m.Type(kOpTypeBool, {});
  const uint32_t zero = m.FloatConstant(0.0f);
  uint32_t per_vertex = 0, bary = 0, v3 = 0, copy = 0, glsl = 0, two = 0, half = 0;
  if (mode == WrapMode::kBarycentric) {
    m.Capability(kCapabilityFragmentBarycentricKHR);
    m.Extension("SPV_KHR_fragment_shader_barycentric");
    glsl = m.Glsl();
    const uint32_t array = m.Type(kOpTypeArray, {f, m.Constant(u, 3)});
    per_vertex = m.Variable(m.Pointer(kStorageInput, array), kStorageInput);
    m.Decorate({per_vertex, kDecorationLocation, c.new_location});
    m.Decorate({per_vertex, kDecorationPerVertexKHR});
    v3 = m.Type(kOpTypeVector, {f, 3});
    bary = m.Variable(m.Pointer(kStorageInput, v3), kStorageInput);
    m.Decorate({bary, kDecorationBuiltIn,
                has(kDecorationNoPerspective) ? kBuiltInBaryCoordNoPerspKHR : kBuiltInBaryCoordKHR});
    if (has(kDecorationCentroid)) m.Decorate({bary, kDecorationCentroid});
    if (has(kDecorationSample)) m.Decorate({bary, kDecorationSample});
  } else {
    copy = m.Variable(m.Pointer(kStorageInput, f), kStorageInput);
    m.Decorate({copy, kDecorationLocation, c.new_location});
    for (const uint32_t d : {kDecorationNoPerspective, kDecorationCentroid, kDecorationSample}) {
      if (has(d)) m.Decorate({copy, d});
    }
    two = m.FloatConstant(2.0f);
    half = m.FloatConstant(0.5f);
  }
  const uint32_t pointer_f = m.Pointer(kStorageInput, f);
  const uint32_t index[3] = {m.Constant(u, 0), m.Constant(u, 1), m.Constant(u, 2)};
  // FunctionsStart moved with the declarations: find the loads again.
  loads.clear();
  for (size_t i = m.FunctionsStart(); i < insts.size(); ++i) {
    if (OpOf(insts[i]) == kOpLoad && insts[i].size() >= 4 &&
        (insts[i][3] == input || std::find(pointers.begin(), pointers.end(), insts[i][3]) != pointers.end())) {
      loads.push_back(i);
    }
  }
  for (size_t n = loads.size(); n-- > 0;) {
    const size_t at = loads[n];
    const uint32_t loaded = insts[at][2];
    const uint32_t loaded_type = insts[at][1];
    const bool vector = insts[at][3] == input && loaded_type != f;  // a load of the whole vector
    const uint32_t whole = m.NewId();
    insts[at][2] = whole;  // the hardware's value; `loaded` becomes the chosen one
    std::vector<Inst> add;
    uint32_t interpolated = whole, result = loaded;
    if (vector) {
      if (notes) *notes += "the pixel shader loads the whole vector; ";
      interpolated = m.NewId();
      result = m.NewId();
      add.push_back(Make(kOpCompositeExtract, {f, interpolated, whole, c.component}));
    }
    if (mode == WrapMode::kBarycentric) {
      // The geometry shader's decision (v - round(v - v0) for the second and third vertex), the
      // same operations.
      uint32_t p[3];
      for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t chain = m.NewId();
        p[k] = m.NewId();
        add.push_back(Make(kOpAccessChain, {pointer_f, chain, per_vertex, index[k]}));
        add.push_back(Make(kOpLoad, {f, p[k], chain}));
      }
      uint32_t moved[3] = {p[0], 0, 0}, rounded[3] = {0, 0, 0};
      for (uint32_t k = 1; k < 3; ++k) {
        const uint32_t difference = m.NewId();
        rounded[k] = m.NewId();
        moved[k] = m.NewId();
        add.push_back(Make(kOpFSub, {f, difference, p[k], p[0]}));
        add.push_back(Make(kOpExtInst, {f, rounded[k], glsl, kGlslRoundEven, difference}));
        add.push_back(Make(kOpFSub, {f, moved[k], p[k], rounded[k]}));
      }
      // Where it moves a vertex: the moved values weighted with the barycentrics.
      const uint32_t weights = m.NewId();
      add.push_back(Make(kOpLoad, {v3, weights, bary}));
      uint32_t term[3];
      for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t weight = m.NewId();
        term[k] = m.NewId();
        add.push_back(Make(kOpCompositeExtract, {f, weight, weights, k}));
        add.push_back(Make(kOpFMul, {f, term[k], weight, moved[k]}));
      }
      const uint32_t sum01 = m.NewId(), sum = m.NewId(), moves1 = m.NewId(), moves2 = m.NewId(),
                     moves = m.NewId();
      add.push_back(Make(kOpFAdd, {f, sum01, term[0], term[1]}));
      add.push_back(Make(kOpFAdd, {f, sum, sum01, term[2]}));
      add.push_back(Make(kOpFUnordNotEqual, {b, moves1, rounded[1], zero}));
      add.push_back(Make(kOpFUnordNotEqual, {b, moves2, rounded[2], zero}));
      add.push_back(Make(kOpLogicalOr, {b, moves, moves1, moves2}));
      add.push_back(Make(kOpSelect, {f, result, moves, sum, interpolated}));
    } else {
      const uint32_t shifted = m.NewId(), width = m.NewId(), shifted_width = m.NewId(), doubled = m.NewId(),
                     pick = m.NewId(), centred = m.NewId();
      add.push_back(Make(kOpLoad, {f, shifted, copy}));
      add.push_back(Make(kOpFwidth, {f, width, interpolated}));
      add.push_back(Make(kOpFwidth, {f, shifted_width, shifted}));
      add.push_back(Make(kOpFMul, {f, doubled, shifted_width, two}));
      add.push_back(Make(kOpFOrdLessThan, {b, pick, doubled, width}));
      add.push_back(Make(kOpFSub, {f, centred, shifted, half}));
      add.push_back(Make(kOpSelect, {f, result, pick, centred, interpolated}));
    }
    if (vector) add.push_back(Make(kOpCompositeInsert, {loaded_type, loaded, result, whole, c.component}));
    insts.insert(insts.begin() + ptrdiff_t(at + 1), add.begin(), add.end());
  }
  return true;
}

}  // namespace

bool PatchWrap(WrapMode mode, const std::vector<WrapComponent>& components, std::vector<uint32_t>* vertex,
               std::vector<uint32_t>* pixel, std::string* error, std::string* notes) {
  Module vs, ps;
  if (!vs.Parse(*vertex) || !ps.Parse(*pixel)) {
    *error = "not SPIR-V";
    return false;
  }
  for (const WrapComponent& c : components) {
    if (!PatchVertex(mode, c, vs, error, notes) || !PatchPixel(mode, c, ps, error, notes)) return false;
  }
  *vertex = vs.Write();
  *pixel = ps.Write();
  return true;
}

}  // namespace renderer::vulkan
