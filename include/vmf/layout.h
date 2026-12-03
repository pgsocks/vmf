#ifndef VMF_LAYOUT_H_INCLUDED
#define VMF_LAYOUT_H_INCLUDED

#include <vmf/wire.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Authored scope and field keys share one case-sensitive namespace per
 * message. A reference names a field in that message. Source values are
 * opaque caller locators copied to diagnostics. Zero means unspecified.
 */
typedef struct vmf_layout_reference {
	vmf_string key;
	uintptr_t source;
} vmf_layout_reference;

typedef struct vmf_layout_condition_term {
	vmf_layout_reference field;
	vmf_optional_u64 mask;
	const vmf_code_range *values;
	size_t value_count;
	bool negate;
} vmf_layout_condition_term;

typedef struct vmf_layout_condition {
	vmf_condition_mode mode;
	const vmf_layout_condition_term *terms;
	size_t term_count;
	bool negate;
} vmf_layout_condition;

typedef struct vmf_layout_refinements {
	vmf_integer_representation representation;
	vmf_bit_order bit_order;
	vmf_text_encoding text_encoding;
	vmf_layout_reference length_from;
	vmf_optional_i64 length_bias;
	const vmf_layout_condition *when;
	const vmf_code_range *allowed;
	size_t allowed_count;
	vmf_optional_u64 constant;
	const vmf_scale_definition *scale;
} vmf_layout_refinements;

typedef enum vmf_layout_kind {
	VMF_LAYOUT_FIELD,
	VMF_LAYOUT_GROUP,
	VMF_LAYOUT_OPTIONAL,
	VMF_LAYOUT_FIXED_REPEAT,
	VMF_LAYOUT_COUNTED_REPEAT,
	VMF_LAYOUT_RECURRENCE
} vmf_layout_kind;

typedef struct vmf_layout_node vmf_layout_node;

/* FIELD accepts a key, width and encoding. GROUP is an ordered list of
 * children. Wrappers require a nonempty body: a single child with
 * body_is_list=false or a list with body_is_list=true. Optional/recurrence
 * wrappers over a direct field use FPI/FRI, while a list uses GPI/GRI
 * even when it holds one field. Optional groups and repeats may have keys.
 * Each nested list contributes a wire index level.
 */
struct vmf_layout_node {
	vmf_layout_kind kind;
	vmf_string key;
	uintptr_t source;
	const vmf_layout_node *children;
	size_t child_count;
	bool body_is_list;
	union {
		struct {
			uint64_t number_of_bits;
			vmf_encode_type encode_type;
			const vmf_layout_refinements *refinements;
		} field;
		struct {
			uint64_t count;
			vmf_layout_reference count_from;
			vmf_optional_i64 bias;
			vmf_optional_u64 minimum;
			uint64_t maximum;
		} repeat;
	} as;
};

typedef struct vmf_layout_message {
	vmf_message_number message_number;
	const vmf_layout_node *elements;
	size_t element_count;
	vmf_standard_selection standard;
	vmf_optional_u8 subtype;
	vmf_bit_order octet_order;
	uintptr_t source;
} vmf_layout_message;

typedef struct vmf_layout_definition {
	vmf_envelope_version envelope;
	const vmf_layout_message *messages;
	size_t message_count;
	vmf_standard_selection standard;
} vmf_layout_definition;

typedef struct vmf_layout_options {
	vmf_limits limits;
	size_t max_memory_bytes;
	const vmf_allocator *allocator;
} vmf_layout_options;

typedef struct vmf_layout_error {
	vmf_error schema;
	uintptr_t source;
	uintptr_t related_source;
	const char *message; /* Static text. */
} vmf_layout_error;

typedef struct vmf_compiled_layout vmf_compiled_layout;

/* Default VMF limits and a 64 MiB live allocation ceiling. No allocation. */
vmf_layout_options vmf_layout_default_options(void);

/* Lower authored definitions and validate the canonical result. Required
 * arguments are definition, options and result. Input data is borrowed
 * only during the call. A zero count permits a NULL array. The explicit
 * memory ceiling includes owner, descriptors and temporary allocations.
 * allocator follows vmf_allocator and its state must outlive the result.
 * On failure result is NULL and all allocations are freed. Optional error
 * is initialized on every call and its locators remain valid after failure.
 */
vmf_status vmf_layout_compile(const vmf_layout_definition *definition,
	const vmf_layout_options *options, vmf_compiled_layout **result,
	vmf_layout_error *error);

/* Borrow the canonical schema, including all pointees, until destruction.
 * NULL owner returns NULL. Source lookups return zero for unknown ordinals.
 */
const vmf_schema_set *vmf_layout_schemas(const vmf_compiled_layout *layout);
uintptr_t vmf_layout_index_source(
	const vmf_compiled_layout *layout, size_t message, size_t index);
uintptr_t vmf_layout_repeat_source(
	const vmf_compiled_layout *layout, size_t message, size_t repeat);

/* Resolve a named scope for a canonical message of this layout. Exact byte
 * match, no allocation. Missing names and invalid arguments return
 * VMF_INVALID_ARGUMENT with a cleared result.
 */
vmf_status vmf_layout_find_scope(const vmf_compiled_layout *layout,
	const vmf_message_schema *message, vmf_string key,
	vmf_scope_ref *result);

/* NULL-safe. Destroy every borrower before destroying the layout. */
void vmf_layout_destroy(vmf_compiled_layout *layout);

#ifdef __cplusplus
}
#endif
#endif
