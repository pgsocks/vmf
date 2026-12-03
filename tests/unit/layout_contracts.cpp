#include <gtest/gtest.h>
#include <vmf/layout.hpp>
#include <cstring>

extern "C" int vmf_layout_c_consumer(void);

namespace
{

TEST(Layout, C11AndCppConsumersCanCompileAndFindSourceLocations)
{
	EXPECT_EQ(1, vmf_layout_c_consumer());
	EXPECT_EQ(nullptr, vmf::layout_schemas(nullptr));
	EXPECT_EQ(0u, vmf::layout_index_source(nullptr, 0, 0));
	EXPECT_EQ(0u, vmf::layout_repeat_source(nullptr, 0, 0));
	vmf::layout_destroy(nullptr);
}

TEST(Layout, CopiesNestedAuthoringAndResolvesCountAndLengthKeys)
{
	char key[] = "count";
	char field_key[] = "sample";
	char scope_key[] = "samples";
	vmf_code_range range[] = {{1, 3}};
	vmf::layout_refinements refinement = {};
	refinement.allowed = range;
	refinement.allowed_count = 1;
	vmf::layout_refinements variable_size = {};
	variable_size.length_from = {{key, 5}, 3};
	vmf::layout_node samples[2] = {};
	samples[0].key = {"marker", 6};
	samples[0].as.field.number_of_bits = 1;
	samples[1].key = {field_key, 6};
	samples[1].source = 4;
	samples[1].as.field = {8, VMF_ENCODE_BITS, &variable_size};
	vmf::layout_node nodes[2] = {};
	nodes[0].key = {key, 5};
	nodes[0].as.field = {3, VMF_ENCODE_UNSIGNED, &refinement};
	nodes[1].kind = VMF_LAYOUT_COUNTED_REPEAT;
	nodes[1].key = {scope_key, 7};
	nodes[1].source = 2;
	nodes[1].children = samples;
	nodes[1].child_count = 2;
	nodes[1].body_is_list = true;
	nodes[1].as.repeat.count_from = {{key, 5}, 2};
	nodes[1].as.repeat.maximum = 3;
	vmf::layout_message message = {{1, 1}, nodes, 2, {}, {},
		VMF_BIT_DEFAULT, 1};
	vmf::layout_definition specification = {
		VMF_ENVELOPE_UNSPECIFIED, &message, 1, {}};
	auto options = vmf::layout_default_options();
	vmf::compiled_layout *compiled = nullptr;
	vmf::layout_error error = {};

	ASSERT_EQ(VMF_OK, vmf::layout_compile(
		&specification, &options, &compiled, &error));
	std::memset(key, 0, sizeof(key));
	std::memset(field_key, 0, sizeof(field_key));
	std::memset(scope_key, 0, sizeof(scope_key));
	range[0].first = 20;
	const vmf_schema_set *set = vmf::layout_schemas(compiled);
	const vmf_message_schema *schema = set->messages;

	ASSERT_EQ(3u, schema->index_count);
	ASSERT_EQ(1u, schema->repeat_count);
	EXPECT_STREQ("count", schema->indexes[0].key.data);
	EXPECT_STREQ("sample", schema->indexes[2].key.data);
	EXPECT_EQ(1u, schema->indexes[0].refinements->allowed[0].first);
	EXPECT_EQ(schema->indexes[0].index_number.parts,
		schema->indexes[2].refinements->length_from.parts);
	EXPECT_EQ(schema->indexes[0].index_number.parts,
		schema->repeats[0].count_from.parts);
	EXPECT_EQ(2u, vmf::layout_repeat_source(compiled, 0, 0));
	EXPECT_EQ(4u, vmf::layout_index_source(compiled, 0, 2));
	vmf_scope_ref scope = {};

	EXPECT_EQ(VMF_OK, vmf::layout_find_scope(
		compiled, schema, {"samples", 7}, &scope));
	EXPECT_EQ(VMF_SCOPE_REPEAT, scope.kind);
	EXPECT_EQ(schema->repeats[0].id, scope.id);
	EXPECT_EQ(VMF_INVALID_ARGUMENT, vmf::layout_find_scope(
		compiled, schema, {"sample", 6}, &scope));
	EXPECT_EQ(VMF_SCOPE_NONE, scope.kind);
	vmf::layout_destroy(compiled);
}

TEST(Layout, UnknownReferenceReportsCallerSourceAndRollsBack)
{
	vmf::layout_refinements refinement{};
	refinement.length_from = {{"unknown", 7}, 83};
	vmf::layout_node field{};
	field.key = {"bits", 4};
	field.source = 32;
	field.as.field = {8, VMF_ENCODE_BITS, &refinement};
	vmf::layout_message message = {{1, 1}, &field, 1, {}, {},
		VMF_BIT_DEFAULT, 1};
	vmf::layout_definition specification = {
		VMF_ENVELOPE_UNSPECIFIED, &message, 1, {}};
	auto options = vmf::layout_default_options();
	vmf::compiled_layout *compiled = nullptr;
	vmf::layout_error error{};

	EXPECT_EQ(VMF_INVALID_SCHEMA, vmf::layout_compile(
		&specification, &options, &compiled, &error));
	EXPECT_EQ(nullptr, compiled);
	EXPECT_EQ(83u, error.source);
	EXPECT_EQ(VMF_PROPERTY_DEPENDENCY, error.schema.property);
	options.max_memory_bytes = 1;
	EXPECT_EQ(VMF_LIMIT_EXCEEDED, vmf::layout_compile(
		&specification, &options, &compiled, &error));
	EXPECT_EQ(nullptr, compiled);
}

} /* namespace */
