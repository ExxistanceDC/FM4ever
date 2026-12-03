// gfx::Ref: an owning reference to one of the backend's objects (gfx\types.h: resources, query
// heaps, pipelines...), counted the way the backend counts them (D3D12: the COM reference count,
// so a Ref and a ComPtr of the same object share one count).
//
// One graphics API is in use in a process (chosen at
// start-up): its device sets the counting functions
// once, before any object is made (SetObjectCounting).
#pragma once

#include <utility>

namespace renderer::gfx {

struct ObjectCounting {
  void (*add_ref)(void* object);
  void (*release)(void* object);
};
// Set by the backend's device; the same functions every time.
void SetObjectCounting(const ObjectCounting* counting);
const ObjectCounting& object_counting();

template <typename T>
class Ref {
 public:
  Ref() = default;
  Ref(std::nullptr_t) {}
  // Takes over a reference the caller holds (a new object from the backend).
  static Ref Adopt(T* object) {
    Ref r;
    r.object_ = object;
    return r;
  }
  // Adds a reference of its own.
  explicit Ref(T* object) : object_(object) {
    if (object_) object_counting().add_ref(object_);
  }
  Ref(const Ref& other) : Ref(other.object_) {}
  Ref(Ref&& other) noexcept : object_(std::exchange(other.object_, nullptr)) {}
  Ref& operator=(Ref other) noexcept {
    std::swap(object_, other.object_);
    return *this;
  }
  ~Ref() { Reset(); }

  void Reset() {
    if (T* object = std::exchange(object_, nullptr)) object_counting().release(object);
  }
  T* get() const { return object_; }
  explicit operator bool() const { return object_ != nullptr; }

 private:
  T* object_ = nullptr;
};

}  // namespace renderer::gfx
