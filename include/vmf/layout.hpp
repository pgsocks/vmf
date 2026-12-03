#ifndef VMF_LAYOUT_HPP_INCLUDED
#define VMF_LAYOUT_HPP_INCLUDED

#include <vmf/layout.h>

/* Procedural C++17 view of the same typed authoring contract. */
namespace vmf
{

using layout_reference = ::vmf_layout_reference;
using layout_condition_term = ::vmf_layout_condition_term;
using layout_condition = ::vmf_layout_condition;
using layout_refinements = ::vmf_layout_refinements;
using layout_kind = ::vmf_layout_kind;
using layout_node = ::vmf_layout_node;
using layout_message = ::vmf_layout_message;
using layout_definition = ::vmf_layout_definition;
using layout_options = ::vmf_layout_options;
using layout_error = ::vmf_layout_error;
using compiled_layout = ::vmf_compiled_layout;

inline layout_options layout_default_options(void)
{
	return ::vmf_layout_default_options();
}

inline vmf_status layout_compile(const layout_definition *definition,
	const layout_options *options, compiled_layout **result,
	layout_error *error)
{
	return ::vmf_layout_compile(definition, options, result, error);
}

inline const vmf_schema_set *layout_schemas(const compiled_layout *layout)
{
	return ::vmf_layout_schemas(layout);
}

inline uintptr_t layout_index_source(
	const compiled_layout *layout, size_t message, size_t index)
{
	return ::vmf_layout_index_source(layout, message, index);
}

inline uintptr_t layout_repeat_source(
	const compiled_layout *layout, size_t message, size_t repeat)
{
	return ::vmf_layout_repeat_source(layout, message, repeat);
}

inline vmf_status layout_find_scope(const compiled_layout *layout,
	const vmf_message_schema *message, vmf_string key,
	vmf_scope_ref *result)
{
	return ::vmf_layout_find_scope(layout, message, key, result);
}

inline void layout_destroy(compiled_layout *layout)
{
	::vmf_layout_destroy(layout);
}

} /* namespace vmf */

#endif
