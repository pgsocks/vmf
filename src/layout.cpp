#include "layout_internal.hpp"

namespace vmf_layout_detail
{

vmf_layout_error layout_error(vmf_status status)
{
	return {{status, 0, SIZE_MAX, SIZE_MAX, SIZE_MAX, VMF_PROPERTY_NONE,
			SIZE_MAX, 0}, 0, 0, vmf_status_string(status)};
}

namespace
{

struct frame {
	const vmf_layout_node *node;
	size_t next;
	uint32_t component;
	vmf_group_id group;
	vmf_repeat_id repeat;
	bool entered;
};

struct lowering {
	memory_state *memory;
	const vmf_limits *limits;
	vmf_message_schema *message;
	message_info *info;
	vmf_layout_error *error;
	frame *frames;
	size_t capacity;
	size_t stack;
	size_t indexes;
	size_t repeats;
	size_t nodes;
	vmf_group_id groups;
	vmf_repeat_id repeat_ids;
	bool emit;
};

static vmf_status fail(lowering *l, vmf_status status, const char *text)
{
	if (l->error->schema.status == VMF_OK) {
		l->error->schema.status = status;
		l->error->message = text;
	}
	return status;
}

static bool invalid(lowering *l, const char *text)
{
	fail(l, VMF_INVALID_SCHEMA, text);
	return false;
}

static void *reserve(lowering *l, size_t count, size_t size)
{
	if (!count)
		return nullptr;
	if (count > SIZE_MAX / size) {
		fail(l, VMF_LIMIT_EXCEEDED, "allocation size overflow");
		return nullptr;
	}
	void *result = memory_allocate(l->memory, count * size);

	if (!result) {
		fail(l, l->memory->failure,
			vmf_status_string(l->memory->failure));
		return nullptr;
	}
	std::memset(result, 0, count * size);
	return result;
}

static void *copy_array(lowering *l, const void *data, size_t count,
	size_t size)
{
	if (!count)
		return nullptr;
	if (!data) {
		invalid(l, "missing layout field data");
		return nullptr;
	}
	void *owned = reserve(l, count, size);

	if (owned)
		std::memcpy(owned, data, count * size);
	return owned;
}

static bool equal(vmf_string a, vmf_string b)
{
	return a.size && a.size == b.size &&
	       !std::memcmp(a.data, b.data, a.size);
}

static bool copy_key(lowering *l, vmf_string key, vmf_string *result)
{
	if (!key.size)
		return true;
	if (key.size == SIZE_MAX) {
		fail(l, VMF_LIMIT_EXCEEDED, "key size overflow");
		return false;
	}
	if (!key.data || std::memchr(key.data, 0, key.size))
		return invalid(l, "invalid layout key");
	char *copy = static_cast<char *>(reserve(l, key.size + 1, 1));

	if (!copy)
		return false;
	std::memcpy(copy, key.data, key.size);
	*result = {copy, key.size};
	return true;
}

static bool save_reference(lowering *l, vmf_layout_reference input,
	vmf_index_number *target)
{
	if (!input.key.size || !input.key.data)
		return invalid(l, "expected a field reference");
	auto *entry = static_cast<reference *>(
		reserve(l, 1, sizeof(reference)));

	if (!entry)
		return false;
	*entry = {l->info->references, target, input,
		l->error->schema.index_position};
	l->info->references = entry;
	return true;
}

static bool copy_condition(lowering *l, const vmf_layout_condition *input,
	const vmf_condition **out)
{
	if (!input)
		return true;
	if (!input->term_count || !input->terms)
		return invalid(l, "empty condition");
	if (input->term_count > l->limits->max_schema_nodes) {
		fail(l, VMF_LIMIT_EXCEEDED, "condition term limit exceeded");
		return false;
	}
	auto *condition = static_cast<vmf_condition *>(
		reserve(l, 1, sizeof(vmf_condition)));
	auto *terms = static_cast<vmf_condition_term *>(
		reserve(l, input->term_count, sizeof(vmf_condition_term)));

	if (!condition || !terms)
		return false;
	*condition = {input->mode, terms, input->term_count, input->negate};
	for (size_t i = 0; i < input->term_count; ++i) {
		const vmf_layout_condition_term *term = &input->terms[i];
		auto *values = static_cast<const vmf_code_range *>(copy_array(
			l, term->values, term->value_count,
			sizeof(vmf_code_range)));

		if (term->value_count && !values)
			return false;
		terms[i] = {{}, term->mask, values, term->value_count,
			term->negate};
		if (!save_reference(l, term->field, &terms[i].field))
			return false;
	}
	*out = condition;
	return true;
}

static bool copy_refinements(lowering *l,
	const vmf_layout_refinements *input, vmf_index_schema *index)
{
	if (!input)
		return true;
	auto *refined = static_cast<vmf_index_refinements *>(
		reserve(l, 1, sizeof(vmf_index_refinements)));

	if (!refined)
		return false;
	index->refinements = refined;
	refined->representation = input->representation;
	refined->bit_order = input->bit_order;
	refined->text_encoding = input->text_encoding;
	refined->length_bias = input->length_bias;
	refined->constant = input->constant;
	if (input->length_from.key.size &&
	    !save_reference(l, input->length_from, &refined->length_from))
		return false;
	if (!copy_condition(l, input->when, &refined->when))
		return false;
	refined->allowed_count = input->allowed_count;
	refined->allowed = static_cast<const vmf_code_range *>(copy_array(
		l, input->allowed, input->allowed_count,
		sizeof(vmf_code_range)));
	if (refined->allowed_count && !refined->allowed)
		return false;
	if (!input->scale)
		return true;
	auto *scale = static_cast<vmf_scale_definition *>(
		reserve(l, 1, sizeof(vmf_scale_definition)));

	if (!scale)
		return false;
	*scale = *input->scale;
	scale->sentinels = static_cast<const uint64_t *>(copy_array(l,
		scale->sentinels, scale->sentinel_count, sizeof(uint64_t)));
	refined->scale = scale;
	return !scale->sentinel_count || scale->sentinels;
}

static bool add_nodes(lowering *l, size_t count)
{
	if (count > l->limits->max_schema_nodes - l->nodes) {
		fail(l, VMF_LIMIT_EXCEEDED, "schema node limit exceeded");
		return false;
	}
	l->nodes += count;
	return true;
}

static bool address(lowering *l, vmf_index_number *result, bool child)
{
	size_t count = l->stack - 1;

	if (child && count == l->limits->max_depth) {
		fail(l, VMF_LIMIT_EXCEEDED, "schema depth limit exceeded");
		return false;
	}
	auto *parts = static_cast<uint32_t *>(
		reserve(l, count + child, sizeof(uint32_t)));

	if (!parts)
		return false;
	for (size_t i = 0; i < count; ++i)
		parts[i] = l->frames[i + 1].component;
	if (child)
		parts[count++] = 1;
	*result = {parts, count};
	return true;
}

static bool key_available(lowering *l, vmf_string key)
{
	if (!key.size)
		return true;
	if (!key.data)
		return invalid(l, "invalid layout key");
	size_t end = l->error->schema.index_position;

	for (size_t i = 0; i < end; ++i)
		if (equal(key, l->message->indexes[i].key)) {
			l->error->related_source = l->info->indexes[i];
			l->error->schema.related_index_position = i;
			return invalid(l, "duplicate field or scope key");
		}
	for (auto *scope = l->info->scopes; scope; scope = scope->next)
		if (equal(key, scope->key)) {
			l->error->related_source = scope->source;
			l->error->schema.related_scope_id = scope->scope.id;
			return invalid(l, "duplicate field or scope key");
		}
	return true;
}

static bool emit_index(lowering *l, vmf_indicator_role indicator)
{
	size_t position = l->indexes++;

	l->error->schema.index_position = position;
	if (l->indexes > l->limits->max_schema_nodes) {
		fail(l, VMF_LIMIT_EXCEEDED, "schema index limit exceeded");
		return false;
	}
	if (!l->emit)
		return true;
	const frame *current = &l->frames[l->stack - 1];
	auto *index = const_cast<vmf_index_schema *>(
		&l->message->indexes[position]);

	l->info->indexes[position] = current->node->source;
	if (!address(l, &index->index_number, false))
		return false;
	index->indicator = indicator;
	size_t groups = 0, repeats = 0;
	for (size_t i = 1; i < l->stack; ++i) {
		groups += l->frames[i].group &&
			!(i + 1 == l->stack && indicator == VMF_INDICATOR_GPI);
		repeats += l->frames[i].repeat != 0;
	}
	auto *group_parts = static_cast<vmf_group_id *>(
		reserve(l, groups, sizeof(vmf_group_id)));
	auto *repeat_parts = static_cast<vmf_repeat_component *>(
		reserve(l, repeats, sizeof(vmf_repeat_component)));

	if ((groups && !group_parts) || (repeats && !repeat_parts))
		return false;
	index->group_code = {group_parts, groups};
	index->repeat_code = {repeat_parts, repeats};
	groups = 0;
	repeats = 0;
	for (size_t i = 1; i < l->stack; ++i) {
		const frame *part = &l->frames[i];

		if (part->group &&
		    !(i + 1 == l->stack && indicator == VMF_INDICATOR_GPI))
			group_parts[groups++] = part->group;
		if (part->repeat) {
			repeat_parts[repeats].id = part->repeat;
			if (i + 1 == l->stack &&
			    current->node->kind == VMF_LAYOUT_RECURRENCE)
				repeat_parts[repeats].maximum = {
					true, current->node->as.repeat.maximum};
			++repeats;
		}
	}
	if (indicator == VMF_INDICATOR_NONE) {
		const vmf_layout_node *node = current->node;

		l->error->schema.property = VMF_PROPERTY_KEY;
		if (!key_available(l, node->key) ||
		    !copy_key(l, node->key, &index->key))
			return false;
		l->error->schema.property = VMF_PROPERTY_ENCODING;
		index->number_of_bits = node->as.field.number_of_bits;
		index->encode_type = node->as.field.encode_type;
		return copy_refinements(l, node->as.field.refinements, index);
	}
	index->number_of_bits = 1;
	if (indicator == VMF_INDICATOR_FPI) {
		index->target.kind = VMF_TARGET_INDEX;
		return address(l, &index->target.as.index, true);
	}
	if (indicator == VMF_INDICATOR_GPI) {
		index->target.kind = VMF_TARGET_GROUP;
		index->target.as.group = current->group;
	}
	return true;
}

static bool record_scope(lowering *l, const frame *current)
{
	const vmf_layout_node *node = current->node;

	if (!node->key.size)
		return true;
	l->error->schema.property = VMF_PROPERTY_KEY;
	l->error->schema.index_position = l->indexes;
	if (!current->group && !current->repeat)
		return invalid(l, "key requires a group or repeat scope");
	if (!l->emit)
		return true;
	if (!key_available(l, node->key))
		return false;
	auto *scope = static_cast<scope_key *>(
		reserve(l, 1, sizeof(scope_key)));

	if (!scope || !copy_key(l, node->key, &scope->key))
		return false;
	scope->source = node->source;
	scope->scope = current->group
		? vmf_scope_ref{VMF_SCOPE_GROUP, current->group}
		: vmf_scope_ref{VMF_SCOPE_REPEAT, current->repeat};
	scope->next = l->info->scopes;
	l->info->scopes = scope;
	return true;
}

static bool enter(lowering *l, frame *current)
{
	const vmf_layout_node *node = current->node;

	l->error->source = node->source;
	l->error->schema.property = VMF_PROPERTY_INDEX;
	current->entered = true;
	if (node->kind == VMF_LAYOUT_FIELD)
		return !node->child_count ?
			add_nodes(l, 1) && emit_index(l, VMF_INDICATOR_NONE)
			: invalid(l, "a field cannot have children");
	if (!node->children || !node->child_count)
		return invalid(l, "empty nested group");
	if (node->kind == VMF_LAYOUT_GROUP)
		return !node->key.size ||
		       invalid(l, "key requires a controlled group or repeat");
	if (!node->body_is_list && node->child_count != 1)
		return invalid(l, "wrapper requires a single body or a list");
	bool leaf = !node->body_is_list &&
		    node->children[0].kind == VMF_LAYOUT_FIELD;
	if (node->kind == VMF_LAYOUT_OPTIONAL) {
		if (!leaf) {
			if (l->groups == UINT32_MAX || !add_nodes(l, 1)) {
				fail(l, VMF_LIMIT_EXCEEDED,
					"group identifier limit exceeded");
				return false;
			}
			current->group = ++l->groups;
		}
		vmf_indicator_role role =
			leaf ? VMF_INDICATOR_FPI : VMF_INDICATOR_GPI;
		return record_scope(l, current) && emit_index(l, role);
	}
	if (node->kind < VMF_LAYOUT_FIXED_REPEAT ||
	    node->kind > VMF_LAYOUT_RECURRENCE)
		return invalid(l, "expected field, group or wrapper");
	if (l->repeat_ids == UINT32_MAX || !add_nodes(l, 2)) {
		fail(l, VMF_LIMIT_EXCEEDED, "repeat identifier limit exceeded");
		return false;
	}
	current->repeat = ++l->repeat_ids;
	if (!record_scope(l, current))
		return false;
	const auto *repeat = &node->as.repeat;
	if (node->kind == VMF_LAYOUT_RECURRENCE) {
		if (!repeat->maximum || repeat->maximum == UINT64_MAX)
			return invalid(
				l, "recurrence maximum must be positive");
		vmf_indicator_role role =
			leaf ? VMF_INDICATOR_FRI : VMF_INDICATOR_GRI;
		return emit_index(l, role);
	}
	if (node->kind == VMF_LAYOUT_FIXED_REPEAT ?
		    repeat->count == UINT64_MAX : repeat->maximum == UINT64_MAX)
		return invalid(l, "repeat count out of range");
	size_t position = l->repeats++;

	if (!l->emit)
		return true;
	auto *result = const_cast<vmf_repeat_definition *>(
		&l->message->repeats[position]);

	result->id = current->repeat;
	l->info->repeats[position] = node->source;
	if (node->kind == VMF_LAYOUT_FIXED_REPEAT) {
		result->count = repeat->count;
		return true;
	}
	result->kind = VMF_REPEAT_FIELD;
	result->bias = repeat->bias;
	result->minimum = repeat->minimum;
	result->maximum = repeat->maximum;
	l->error->schema.index_position = l->indexes;
	return save_reference(l, repeat->count_from, &result->count_from);
}

static bool extend_frames(lowering *l)
{
	size_t count = l->capacity ? l->capacity : 2;

	if (count > SIZE_MAX / sizeof(frame) / 2) {
		fail(l, VMF_LIMIT_EXCEEDED, "schema depth limit exceeded");
		return false;
	}
	count *= 2;
	if (l->limits->max_depth < count)
		count = l->limits->max_depth + 1;
	auto *frames = static_cast<frame *>(
		reserve(l, count, sizeof(frame)));

	if (!frames)
		return false;
	if (l->stack)
		std::memcpy(frames, l->frames, l->stack * sizeof(frame));
	memory_deallocate(l->memory, l->frames);
	l->frames = frames;
	l->capacity = count;
	return true;
}

static bool walk(lowering *l, const vmf_layout_node *root)
{
	l->stack = 0;
	l->nodes = 1;
	if (!l->limits->max_schema_nodes) {
		fail(l, VMF_LIMIT_EXCEEDED, "schema node limit exceeded");
		return false;
	}
	if (!l->capacity && !extend_frames(l))
		return false;
	l->frames[0] = {root, 0, 0, 0, 0, true};
	l->stack = 1;
	while (l->stack) {
		frame *current = &l->frames[l->stack - 1];

		if (!current->entered && !enter(l, current))
			return false;
		if (current->next == current->node->child_count) {
			--l->stack;
			continue;
		}
		const vmf_layout_node *child =
			&current->node->children[current->next];
		l->error->source = child->source;
		if (l->stack > l->limits->max_depth ||
		    current->next == UINT32_MAX) {
			fail(l, VMF_LIMIT_EXCEEDED,
				"schema depth or position limit exceeded");
			return false;
		}
		uint32_t component = static_cast<uint32_t>(++current->next);

		if (l->stack == l->capacity && !extend_frames(l))
			return false;
		l->frames[l->stack++] = {child, 0, component, 0, 0, false};
	}
	l->error->schema.index_position = SIZE_MAX;
	return true;
}

static bool resolve_references(lowering *l)
{
	for (auto *entry = l->info->references; entry; entry = entry->next) {
		const vmf_index_schema *found = vmf_schema_find_key(
			l->message, entry->authored.key);

		if (!found) {
			l->error->source = entry->authored.source;
			l->error->schema.index_position = entry->index_position;
			l->error->schema.property = VMF_PROPERTY_DEPENDENCY;
			return invalid(l, "unknown field reference");
		}
		*entry->target = found->index_number;
		entry->authored.key = {};
	}
	return true;
}

} /* namespace */

vmf_status lower_message(memory_state *memory, const vmf_limits *limits,
	const vmf_layout_message *input, vmf_message_schema *output,
	message_info *info, vmf_layout_error *error)
{
	lowering l = {};
	l.memory = memory;
	l.limits = limits;
	l.message = output;
	l.info = info;
	l.error = error;
	error->source = input->source;
	info->source = input->source;
	if (input->element_count && !input->elements) {
		return fail(&l, VMF_INVALID_ARGUMENT, "missing elements");
	}
	output->message_number = input->message_number;
	output->standard = input->standard;
	output->subtype = input->subtype;
	output->octet_order = input->octet_order;
	vmf_layout_node root{};
	root.kind = VMF_LAYOUT_GROUP;
	root.children = input->elements;
	root.child_count = input->element_count;
	if (walk(&l, &root)) {
		output->index_count = l.indexes;
		output->repeat_count = l.repeats;
		output->indexes = static_cast<vmf_index_schema *>(
			reserve(&l, l.indexes, sizeof(vmf_index_schema)));
		output->repeats = static_cast<vmf_repeat_definition *>(
			reserve(&l, l.repeats, sizeof(vmf_repeat_definition)));
		info->indexes = static_cast<uintptr_t *>(
			reserve(&l, l.indexes, sizeof(uintptr_t)));
		info->repeats = static_cast<uintptr_t *>(
			reserve(&l, l.repeats, sizeof(uintptr_t)));
		if (error->schema.status == VMF_OK) {
			l.indexes = l.repeats = 0;
			l.groups = l.repeat_ids = 0;
			l.emit = true;
			if (walk(&l, &root))
				resolve_references(&l);
		}
	}
	memory_deallocate(l.memory, l.frames);
	return error->schema.status;
}

vmf_status find_scope(const vmf_schema_set *set, const message_info *messages,
	const vmf_message_schema *message, vmf_string key,
	vmf_scope_ref *result)
{
	if (result)
		*result = {};
	if (!result || !set || !message || !key.size || !key.data)
		return VMF_INVALID_ARGUMENT;
	for (size_t i = 0; i < set->message_count; ++i)
		if (message == &set->messages[i]) {
			for (auto *scope = messages[i].scopes; scope;
			     scope = scope->next)
				if (equal(scope->key, key)) {
					*result = scope->scope;
					return VMF_OK;
				}
			break;
		}
	return VMF_INVALID_ARGUMENT;
}

} /* namespace vmf_layout_detail */

using namespace vmf_layout_detail;

struct vmf_compiled_layout {
	memory_state memory;
	vmf_schema_set schemas;
	message_info *messages;
};

vmf_layout_options vmf_layout_default_options(void)
{
	return {vmf_default_limits(), 64u * 1024 * 1024, nullptr};
}

static void set_validation_source(const vmf_compiled_layout *layout,
	vmf_layout_error *error)
{
	const vmf_error *schema = &error->schema;

	if (schema->schema_index >= layout->schemas.message_count)
		return;
	const vmf_message_schema *message =
		&layout->schemas.messages[schema->schema_index];
	const message_info *info = &layout->messages[schema->schema_index];

	error->source = schema->index_position < message->index_count ?
		info->indexes[schema->index_position] : info->source;
	if (schema->related_index_position < message->index_count)
		error->related_source =
			info->indexes[schema->related_index_position];
	if (schema->property == VMF_PROPERTY_DEPENDENCY) {
		uintptr_t source = 0;

		for (auto *ref = info->references; ref; ref = ref->next)
			if (ref->index_position == schema->index_position &&
			    ref->authored.source) {
				if (source)
					return;
				source = ref->authored.source;
			}
		if (source)
			error->source = source;
	}
}

vmf_status vmf_layout_compile(const vmf_layout_definition *definition,
	const vmf_layout_options *options, vmf_compiled_layout **result,
	vmf_layout_error *error)
{
	if (result)
		*result = nullptr;
	vmf_layout_error local = layout_error(VMF_OK);

	if (!error)
		error = &local;
	*error = local;
	vmf_allocator allocator = {
		default_allocate, default_deallocate, nullptr};
	if (!definition || !options || !result ||
	    (definition->message_count && !definition->messages) ||
	    (options->allocator && (!!options->allocator->allocate !=
				    !!options->allocator->deallocate))) {
		*error = layout_error(VMF_INVALID_ARGUMENT);
		return VMF_INVALID_ARGUMENT;
	}
	if (definition->message_count > options->limits.max_schemas) {
		*error = layout_error(VMF_LIMIT_EXCEEDED);
		return VMF_LIMIT_EXCEEDED;
	}
	if (options->allocator && options->allocator->allocate)
		allocator = *options->allocator;
	memory_state memory = {allocator, nullptr, 0, options->max_memory_bytes,
		VMF_OK};
	void *storage = memory_allocate(&memory, sizeof(vmf_compiled_layout));

	if (!storage) {
		*error = layout_error(memory.failure);
		return memory.failure;
	}
	auto *layout = new (storage) vmf_compiled_layout{memory, {}, nullptr};
	lowering context = {};
	context.memory = &layout->memory;
	context.error = error;
	size_t count = definition->message_count;
	auto *messages = static_cast<vmf_message_schema *>(
		reserve(&context, count, sizeof(vmf_message_schema)));
	layout->messages = static_cast<message_info *>(
		reserve(&context, count, sizeof(message_info)));
	layout->schemas = {definition->envelope, messages, count,
		definition->standard};
	if (error->schema.status == VMF_OK)
		for (size_t i = 0; i < count; ++i) {
			*error = layout_error(VMF_OK);
			error->schema.schema_index = i;
			if (lower_message(&layout->memory, &options->limits,
				    &definition->messages[i], &messages[i],
				    &layout->messages[i], error) != VMF_OK)
				break;
		}
	if (error->schema.status == VMF_OK) {
		*error = layout_error(VMF_OK);
		vmf_allocator bounded = {
			memory_allocate, memory_deallocate, &layout->memory};
		vmf_status status = vmf_schema_set_validate(&layout->schemas,
			&options->limits, &bounded, &error->schema);

		if (layout->memory.failure != VMF_OK)
			status = layout->memory.failure;
		error->schema.status = status;
		error->message = vmf_status_string(status);
		if (status != VMF_OK)
			set_validation_source(layout, error);
	}
	if (error->schema.status != VMF_OK) {
		vmf_layout_destroy(layout);
		return error->schema.status;
	}
	*result = layout;
	return VMF_OK;
}

const vmf_schema_set *vmf_layout_schemas(const vmf_compiled_layout *layout)
{
	return layout ? &layout->schemas : nullptr;
}

uintptr_t vmf_layout_index_source(
	const vmf_compiled_layout *layout, size_t message, size_t index)
{
	return layout && message < layout->schemas.message_count &&
		       index < layout->schemas.messages[message].index_count
		? layout->messages[message].indexes[index] : 0;
}

uintptr_t vmf_layout_repeat_source(
	const vmf_compiled_layout *layout, size_t message, size_t repeat)
{
	return layout && message < layout->schemas.message_count &&
		       repeat < layout->schemas.messages[message].repeat_count
		? layout->messages[message].repeats[repeat] : 0;
}

vmf_status vmf_layout_find_scope(const vmf_compiled_layout *layout,
	const vmf_message_schema *message, vmf_string key,
	vmf_scope_ref *result)
{
	return find_scope(vmf_layout_schemas(layout),
		layout ? layout->messages : nullptr, message, key, result);
}

void vmf_layout_destroy(vmf_compiled_layout *layout)
{
	if (layout)
		release_memory(&layout->memory);
}
