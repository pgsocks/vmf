# Native ordered layouts

The core VMF library accepts ordered field and scope descriptors through
`<vmf/layout.h>` or its procedural C++17 view, `<vmf/layout.hpp>`. Use
`vmf_layout_compile` to resolve authored keys and generate wire indexes
and controller definitions. A compiled layout owns the canonical
`vmf_schema_set`. The [JSON adapter](schema-json.md) uses the same
lowering and validation.

A field describes the encoding, bit width, and optional refinements. Groups
contain ordered child nodes. Optional and recurrence wrappers distinguish
a direct child from a list. A single field in a list is still compiled as
a group. Fixed and count-driven repeats also use ordered bodies. Length,
count, and condition references resolve exact field keys in the current
message and use the same dependency rules as canonical schemas.

This synthetic C11 layout declares an optional group with one unsigned
field. Source locators are caller-chosen values. The compiler reports them
with schema diagnostics and supplies lookups for generated indexes and
repeat definitions.

```c
#include <vmf/layout.h>

vmf_layout_node field = {
    .key = {"reading", 7},
    .source = 2,
    .as.field = {.number_of_bits = 8, .encode_type = VMF_ENCODE_UNSIGNED}
};
vmf_layout_node group = {
    .kind = VMF_LAYOUT_OPTIONAL,
    .key = {"sample", 6},
    .source = 1,
    .children = &field,
    .child_count = 1,
    .body_is_list = true
};
vmf_layout_message message = {
    .message_number = {1, 1},
    .elements = &group,
    .element_count = 1
};
vmf_layout_definition definition = {.messages = &message, .message_count = 1};
vmf_layout_options options = vmf_layout_default_options();
vmf_compiled_layout *layout = NULL;
vmf_layout_error error;
vmf_status status = vmf_layout_compile(&definition, &options, &layout, &error);

if (status == VMF_OK) {
    const vmf_schema_set *schemas = vmf_layout_schemas(layout);
    vmf_scope_ref sample;
    status = vmf_layout_find_scope(
        layout, schemas->messages, (vmf_string){"sample", 6}, &sample);
    /* Use schemas and sample for codec or authoring operations. */
}
vmf_layout_destroy(layout);
```

Use stable authored keys to bind application controls. Generated scope IDs
can change after reordering the body. A compiler result copies its input
descriptors and data. Codec handles and authoring operations borrow its
canonical schema, so finish those operations and destroy the handles before
destroying the result. Compilation uses a caller-selected memory ceiling
and optional allocator. It releases all allocations on failure.
