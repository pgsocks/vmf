#include <vmf/layout.h>

int vmf_layout_c_consumer(void)
{
	vmf_layout_node child = {.key = {"value", 5}, .source = 12,
		.as.field = {.number_of_bits = 8}};
	vmf_layout_node group = {.kind = VMF_LAYOUT_OPTIONAL,
		.key = {"group", 5}, .source = 11, .children = &child,
		.child_count = 1, .body_is_list = true};
	vmf_layout_message message = {.message_number = {1, 1},
		.elements = &group, .element_count = 1};
	vmf_layout_definition definition = {.messages = &message,
		.message_count = 1};
	vmf_layout_options options = vmf_layout_default_options();
	vmf_compiled_layout *layout = 0;
	vmf_layout_error error = {0};
	vmf_status status = vmf_layout_compile(
		&definition, &options, &layout, &error);
	const vmf_schema_set *set = vmf_layout_schemas(layout);
	vmf_scope_ref scope = {0};
	int ok = status == VMF_OK && set && set->message_count == 1 &&
		set->messages[0].index_count == 2 &&
		set->messages[0].indexes[0].indicator == VMF_INDICATOR_GPI &&
		vmf_layout_index_source(layout, 0, 0) == 11 &&
		vmf_layout_index_source(layout, 0, 1) == 12 &&
		vmf_layout_find_scope(layout, set->messages,
			(vmf_string){"group", 5}, &scope) == VMF_OK &&
		scope.kind == VMF_SCOPE_GROUP;

	vmf_layout_destroy(layout);
	return ok;
}
