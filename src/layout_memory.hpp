#ifndef VMF_LAYOUT_MEMORY_HPP_INCLUDED
#define VMF_LAYOUT_MEMORY_HPP_INCLUDED

#include <vmf/wire.h>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>

namespace vmf_layout_detail
{

/* The prefix preserves max_align_t alignment for returned allocations. */
struct alignas(std::max_align_t) allocation {
	allocation *next;
	allocation *previous;
	size_t size;
};

struct memory_state {
	vmf_allocator allocator;
	allocation *head;
	size_t live;
	size_t maximum;
	vmf_status failure;
};

inline void *default_allocate(void *, size_t size)
{
	return std::malloc(size);
}

inline void default_deallocate(void *, void *memory)
{
	std::free(memory);
}

inline void *memory_allocate(void *user, size_t size)
{
	memory_state *state = static_cast<memory_state *>(user);

	if (size > SIZE_MAX - sizeof(allocation) ||
		size + sizeof(allocation) > state->maximum - state->live) {
		state->failure = VMF_LIMIT_EXCEEDED;
		return nullptr;
	}
	size_t total = sizeof(allocation) + size;
	void *storage = state->allocator.allocate(state->allocator.user, total);

	if (!storage) {
		state->failure = VMF_OUT_OF_MEMORY;
		return nullptr;
	}
	if (reinterpret_cast<uintptr_t>(storage) % alignof(std::max_align_t)) {
		state->allocator.deallocate(state->allocator.user, storage);
		state->failure = VMF_INVALID_ARGUMENT;
		return nullptr;
	}
	allocation *block =
		new (storage) allocation{state->head, nullptr, size};

	if (state->head)
		state->head->previous = block;
	state->head = block;
	state->live += total;
	return block + 1;
}

inline void memory_deallocate(void *user, void *memory)
{
	if (!memory)
		return;
	memory_state *state = static_cast<memory_state *>(user);
	allocation *block = static_cast<allocation *>(memory) - 1;

	if (block->previous)
		block->previous->next = block->next;
	else
		state->head = block->next;
	if (block->next)
		block->next->previous = block->previous;
	state->live -= sizeof(allocation) + block->size;
	state->allocator.deallocate(state->allocator.user, block);
}

inline void *memory_reallocate(void *user, void *memory, size_t, size_t size)
{
	if (!memory)
		return memory_allocate(user, size);
	if (!size) {
		memory_deallocate(user, memory);
		return nullptr;
	}
	/* Count the old and replacement blocks until copying has completed. */
	void *replacement = memory_allocate(user, size);

	if (!replacement)
		return nullptr;
	allocation *block = static_cast<allocation *>(memory) - 1;
	size_t copy = block->size < size ? block->size : size;

	std::memcpy(replacement, memory, copy);
	memory_deallocate(user, memory);
	return replacement;
}

inline void release_memory(memory_state *memory)
{
	vmf_allocator allocator = memory->allocator;
	allocation *block = memory->head;

	while (block) {
		allocation *next = block->next;

		allocator.deallocate(allocator.user, block);
		block = next;
	}
}

} /* namespace vmf_layout_detail */

#endif
