#ifndef VMF_LAYOUT_INTERNAL_HPP_INCLUDED
#define VMF_LAYOUT_INTERNAL_HPP_INCLUDED

#include <vmf/layout.h>
#include "layout_memory.hpp"

namespace vmf_layout_detail
{

struct reference {
	reference *next;
	vmf_index_number *target;
	vmf_layout_reference authored;
	size_t index_position;
};

struct scope_key {
	scope_key *next;
	vmf_string key;
	vmf_scope_ref scope;
	uintptr_t source;
};

struct message_info {
	uintptr_t source;
	uintptr_t *indexes;
	uintptr_t *repeats;
	reference *references;
	scope_key *scopes;
};

vmf_layout_error layout_error(vmf_status status);
vmf_status lower_message(memory_state *memory, const vmf_limits *limits,
	const vmf_layout_message *input, vmf_message_schema *output,
	message_info *info, vmf_layout_error *error);
vmf_status find_scope(const vmf_schema_set *set, const message_info *messages,
	const vmf_message_schema *message, vmf_string key,
	vmf_scope_ref *result);

} /* namespace vmf_layout_detail */

#endif
