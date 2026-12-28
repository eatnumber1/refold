// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/testonly/work_meter.h"

#include <malloc.h>
#include <sys/mman.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>

// So that the meter does not count itself.
#define NOT_COUNTED __attribute__((no_sanitize("coverage")))

namespace refold {
namespace {

struct Counters {
  uint64_t steps = 0;
  uint64_t copied = 0;
  // Below 0 if more was freed than allocated.
  int64_t memory = 0;
  int64_t most_memory = 0;
};

// What runs before the first StartWork counts here.
constinit Counters early;
constinit Counters *counters = &early;

// How much was asked for, which is what counts, is in the last bytes of what
// the allocator gave. That may be a little more, depending on what was freed
// before.
struct Note {
  size_t size;
  // Of its address and the size. C's library allocates memory without a note.
  uintptr_t mark;
};

NOT_COUNTED Note NoteOf(const void *memory, size_t size) {
  constexpr uintptr_t kMark = 0x9E3779B97F4A7C15;
  return {.size = size,
          .mark = (reinterpret_cast<uintptr_t>(memory) ^ size) * kMark};
}

// What to ask the allocator for. As much as is there if it is too much.
NOT_COUNTED size_t WithNote(size_t size) {
  size_t all = 0;
  return __builtin_add_overflow(size, sizeof(Note), &all) ? SIZE_MAX : all;
}

NOT_COUNTED void *PlaceOfNote(void *memory) {
  auto end = reinterpret_cast<uintptr_t>(memory) + malloc_usable_size(memory);
  return reinterpret_cast<void *>(end - sizeof(Note));
}

NOT_COUNTED void Allocated(void *memory, size_t size) {
  if (memory == nullptr) return;
  Note note = NoteOf(memory, size);
  __builtin_memcpy_inline(PlaceOfNote(memory), &note, sizeof(note));
  counters->memory += static_cast<int64_t>(size);
  if (counters->memory > counters->most_memory) {
    counters->most_memory = counters->memory;
  }
}

// How much was asked for.
NOT_COUNTED size_t SizeOf(void *memory) {
  if (memory == nullptr) return 0;
  size_t usable = malloc_usable_size(memory);
  if (usable < sizeof(Note)) return usable;
  Note note;
  __builtin_memcpy_inline(&note, PlaceOfNote(memory), sizeof(note));
  return note.mark == NoteOf(memory, note.size).mark ? note.size : usable;
}

NOT_COUNTED void Freed(size_t size) {
  counters->memory -= static_cast<int64_t>(size);
}

}  // namespace

NOT_COUNTED void StartWork() {
  if (counters == &early) {
    // Shared with the processes that this one starts.
    void *page = ::mmap(nullptr, sizeof(Counters), PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) std::abort();
    counters = new (page) Counters;
  }
  *counters = {};
}

NOT_COUNTED Work WorkSoFar() {
  return {.steps = counters->steps,
          .copied = counters->copied,
          .most_memory = static_cast<uint64_t>(counters->most_memory)};
}

}  // namespace refold

// The names are those that the compiler calls, and that the linker takes for
// these functions and what they stand for (--wrap, in BUILD.bazel).
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreserved-identifier"
#pragma clang diagnostic ignored "-Wmissing-prototypes"
extern "C" {

NOT_COUNTED void __sanitizer_cov_trace_pc() { ++refold::counters->steps; }

void *__real_memcpy(void *to, const void *from, size_t size);
void *__real_memmove(void *to, const void *from, size_t size);
void *__real_memset(void *to, int byte, size_t size);
int __real_memcmp(const void *a, const void *b, size_t size);
int __real_bcmp(const void *a, const void *b, size_t size);
void *__real_memchr(const void *in, int byte, size_t size);
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *memory, size_t size);
void *__real_aligned_alloc(size_t alignment, size_t size);
int __real_posix_memalign(void **memory, size_t alignment, size_t size);
void __real_free(void *memory);

NOT_COUNTED void *__wrap_memcpy(void *to, const void *from, size_t size) {
  refold::counters->copied += size;
  return __real_memcpy(to, from, size);
}
NOT_COUNTED void *__wrap_memmove(void *to, const void *from, size_t size) {
  refold::counters->copied += size;
  return __real_memmove(to, from, size);
}
NOT_COUNTED void *__wrap_memset(void *to, int byte, size_t size) {
  refold::counters->copied += size;
  return __real_memset(to, byte, size);
}
NOT_COUNTED int __wrap_memcmp(const void *a, const void *b, size_t size) {
  refold::counters->copied += size;
  return __real_memcmp(a, b, size);
}

// What memcmp is where only equality matters.
NOT_COUNTED int __wrap_bcmp(const void *a, const void *b, size_t size) {
  refold::counters->copied += size;
  return __real_bcmp(a, b, size);
}
NOT_COUNTED void *__wrap_memchr(const void *in, int byte, size_t size) {
  refold::counters->copied += size;
  return __real_memchr(in, byte, size);
}

NOT_COUNTED void *__wrap_malloc(size_t size) {
  void *memory = __real_malloc(refold::WithNote(size));
  refold::Allocated(memory, size);
  return memory;
}
NOT_COUNTED void *__wrap_calloc(size_t count, size_t size) {
  size_t all = 0;
  if (__builtin_mul_overflow(count, size, &all)) all = SIZE_MAX;
  void *memory = __real_calloc(1, refold::WithNote(all));
  refold::Allocated(memory, all);
  return memory;
}
NOT_COUNTED void *__wrap_realloc(void *memory, size_t size) {
  size_t before = refold::SizeOf(memory);
  void *moved = __real_realloc(memory, refold::WithNote(size));
  // Where there was no room, the old memory is still there.
  if (moved == nullptr) return nullptr;
  refold::Freed(before);
  refold::Allocated(moved, size);
  return moved;
}
NOT_COUNTED void *__wrap_aligned_alloc(size_t alignment, size_t size) {
  void *memory = __real_aligned_alloc(alignment, refold::WithNote(size));
  refold::Allocated(memory, size);
  return memory;
}
NOT_COUNTED int __wrap_posix_memalign(void **memory, size_t alignment,
                                      size_t size) {
  int error = __real_posix_memalign(memory, alignment, refold::WithNote(size));
  if (error == 0) refold::Allocated(*memory, size);
  return error;
}
NOT_COUNTED void __wrap_free(void *memory) {
  refold::Freed(refold::SizeOf(memory));
  __real_free(memory);
}

}  // extern "C"
#pragma clang diagnostic pop
