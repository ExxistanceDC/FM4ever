#include "gfx/device.h"

namespace renderer::gfx {

namespace {
const ObjectCounting* g_counting = nullptr;
}  // namespace

void SetObjectCounting(const ObjectCounting* counting) { g_counting = counting; }

const ObjectCounting& object_counting() { return *g_counting; }

}  // namespace renderer::gfx
