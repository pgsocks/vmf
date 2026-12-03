#include <vmf/schema_json.h>
#include "layout_internal.hpp"
#include <yyjson.h>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

using namespace vmf_layout_detail;

struct vmf_schema_json_document {
	memory_state memory;
	vmf_schema_set schemas;
	message_info *messages;
};

namespace
{

struct source {
	yyjson_val *value;
	yyjson_val *key;
	size_t parent;
	size_t position;
	size_t depth;
};

struct conversion {
	vmf_schema_json_document *document;
	const vmf_limits *limits;
	vmf_schema_json_error *error;
	vmf_status status;
	size_t schema_index;
	size_t index_position;
	vmf_schema_property property;
	yyjson_val *current;
	yyjson_val *related;
	source *sources;
	size_t source_count;
	memory_state scratch;
};

static vmf_schema_json_error diagnostic(vmf_status status)
{
	vmf_schema_json_error result = {};

	result.status = status;
	result.message = vmf_status_string(status);
	result.byte_offset = SIZE_MAX;
	result.schema_index = SIZE_MAX;
	result.index_position = SIZE_MAX;
	result.related_index_position = SIZE_MAX;
	return result;
}

static void append_path(char *path, bool *truncated, const char *text,
	size_t size)
{
	if (*truncated)
		return;
	size_t used = std::strlen(path);

	if (used + 1 >= 512) {
		*truncated = true;
		return;
	}
	path[used++] = '/';
	for (size_t i = 0; i < size;) {
		const char *piece = text + i;
		size_t consumed = 1, length = 1;
		unsigned char code = static_cast<unsigned char>(text[i]);

		if (!code) {
			*truncated = true;
			break;
		}
		if (code >= 0x80) {
			consumed = code < 0xe0 ? 2 : (code < 0xf0 ? 3 : 4);
			length = consumed;
		} else if (code == '~' || code == '/') {
			piece = code == '~' ? "~0" : "~1";
			length = 2;
		}
		if (length >= 512 - used || consumed > size - i) {
			*truncated = true;
			break;
		}
		std::memcpy(path + used, piece, length);
		used += length;
		i += consumed;
	}
	path[used] = 0;
}

/* Source parents form an explicit tree. Diagnostics need only the first
 * 512 edges: every later edge would exceed the fixed pointer buffer.
 */
static void source_path(conversion *c, yyjson_val *value, char *path,
	bool *truncated)
{
	if (!value)
		return;
	size_t found = SIZE_MAX;

	for (size_t i = 0; i < c->source_count; ++i)
		if (c->sources[i].value == value || c->sources[i].key == value) {
			found = i;
			break;
		}
	if (found == SIZE_MAX)
		return;
	size_t depth = c->sources[found].depth;
	bool longer = depth > 512;
	size_t edges[512];

	while (depth > 512) {
		found = c->sources[found].parent;
		--depth;
	}
	size_t count = depth;

	while (depth) {
		edges[--depth] = found;
		found = c->sources[found].parent;
	}
	for (size_t i = 0; i < count && !*truncated; ++i) {
		const source *entry = &c->sources[edges[i]];

		if (entry->key) {
			append_path(path, truncated, yyjson_get_str(entry->key),
				yyjson_get_len(entry->key));
		} else {
			char index[32];

			std::snprintf(index, sizeof(index), "%zu", entry->position);
			append_path(path, truncated, index, std::strlen(index));
		}
	}
	*truncated = *truncated || longer;
}

static bool fail(conversion *c, vmf_status status, const char *message)
{
	if (c->status == VMF_OK) {
		c->status = status;
		if (c->error) {
			*c->error = diagnostic(status);
			c->error->message = message;
			c->error->schema_index = c->schema_index;
			c->error->index_position = c->index_position;
			c->error->property = c->property;
			source_path(c, c->current, c->error->path,
				&c->error->path_truncated);
			source_path(c, c->related, c->error->related_path,
				&c->error->related_path_truncated);
		}
	}
	return false;
}

static bool invalid(conversion *c, const char *message)
{
	return fail(c, VMF_INVALID_SCHEMA, message);
}

static void *reserve(conversion *c, size_t count, size_t size)
{
	if (!count)
		return nullptr;
	if (count > SIZE_MAX / size) {
		fail(c, VMF_LIMIT_EXCEEDED, "allocation size overflow");
		return nullptr;
	}
	void *memory = memory_allocate(&c->scratch, count * size);

	if (!memory) {
		vmf_status status = c->document->memory.failure;

		if (status == VMF_OK)
			status = c->scratch.failure;

		fail(c, status, vmf_status_string(status));
		return nullptr;
	}
	std::memset(memory, 0, count * size);
	return memory;
}

/* Breadth-first indexing visits every parser value without recursion and
 * retains only borrowed parser pointers until native validation finishes.
 */
static bool source_tree(conversion *c, yyjson_doc *document)
{
	size_t capacity = yyjson_doc_get_val_count(document);

	c->sources = static_cast<source *>(reserve(c, capacity, sizeof(source)));
	if (!c->sources)
		return false;
	c->source_count = 1;
	c->sources[0] = {yyjson_doc_get_root(document), nullptr, SIZE_MAX, 0, 0};
	for (size_t i = 0; i < c->source_count; ++i) {
		yyjson_val *value = c->sources[i].value;
		size_t depth = c->sources[i].depth + 1;

		if (yyjson_is_obj(value)) {
			yyjson_obj_iter iter = yyjson_obj_iter_with(value);
			yyjson_val *key;

			while ((key = yyjson_obj_iter_next(&iter))) {
				c->sources[c->source_count++] = {
					yyjson_obj_iter_get_val(key), key, i, 0, depth};
			}
		} else if (yyjson_is_arr(value)) {
			yyjson_arr_iter iter = yyjson_arr_iter_with(value);
			yyjson_val *child;
			size_t position = 0;

			while ((child = yyjson_arr_iter_next(&iter)))
				c->sources[c->source_count++] = {
					child, nullptr, i, position++, depth};
		}
	}
	return true;
}

static bool string_equal(yyjson_val *value, const char *text)
{
	return yyjson_is_str(value) &&
	       yyjson_get_len(value) == std::strlen(text) &&
	       !std::memcmp(yyjson_get_str(value), text, std::strlen(text));
}

/* Each object has a fixed vocabulary. A bitset detects decoded-key duplicates
 * without allocating a hash table or accepting escaped aliases.
 */
static bool object(conversion *c, yyjson_val *value,
	const char *const *keys, size_t count, uint64_t required,
	yyjson_val **members)
{
	c->current = value;
	if (!yyjson_is_obj(value))
		return invalid(c, "expected object");
	std::memset(members, 0, count * sizeof(*members));
	uint64_t seen = 0;
	yyjson_obj_iter iter = yyjson_obj_iter_with(value);
	yyjson_val *key;

	while ((key = yyjson_obj_iter_next(&iter))) {
		size_t i;

		for (i = 0; i < count; ++i)
			if (string_equal(key, keys[i]))
				break;
		if (i == count) {
			c->current = key;
			return invalid(c, "unknown or inactive property");
		}
		uint64_t bit = UINT64_C(1) << i;

		if (seen & bit) {
			c->current = key;
			return invalid(c, "duplicate property");
		}
		seen |= bit;
		members[i] = yyjson_obj_iter_get_val(key);
	}
	for (size_t i = 0; i < count; ++i) {
		if (!(required & (UINT64_C(1) << i)) || members[i])
			continue;
		invalid(c, "missing required property");
		if (c->error)
			append_path(c->error->path, &c->error->path_truncated,
				keys[i], std::strlen(keys[i]));
		return false;
	}
	return true;
}

static bool array(conversion *c, yyjson_val *value, size_t *count)
{
	c->current = value;
	if (!yyjson_is_arr(value))
		return invalid(c, "expected array");
	*count = yyjson_arr_size(value);
	return true;
}

static bool unsigned_integer(conversion *c, yyjson_val *value,
	uint64_t maximum, uint64_t *result)
{
	c->current = value;
	uint64_t number;

	if (yyjson_is_uint(value))
		number = yyjson_get_uint(value);
	else if (yyjson_is_sint(value) && yyjson_get_sint(value) >= 0)
		number = (uint64_t)yyjson_get_sint(value);
	else
		return invalid(c, "expected unsigned integer");
	if (number > maximum)
		return invalid(c, "integer out of range");
	*result = number;
	return true;
}

static bool signed_integer(conversion *c, yyjson_val *value, int64_t *result)
{
	c->current = value;
	if (yyjson_is_sint(value)) {
		*result = yyjson_get_sint(value);
		return true;
	}
	if (yyjson_is_uint(value) && yyjson_get_uint(value) <= INT64_MAX) {
		*result = (int64_t)yyjson_get_uint(value);
		return true;
	}
	return invalid(c, "expected signed 64-bit integer");
}

static bool boolean(conversion *c, yyjson_val *value, bool *result)
{
	c->current = value;
	if (!yyjson_is_bool(value))
		return invalid(c, "expected boolean");
	*result = yyjson_get_bool(value);
	return true;
}

static bool enumeration(conversion *c, yyjson_val *value,
	const char *const *names, size_t count, int *result)
{
	c->current = value;
	for (size_t i = 0; i < count; ++i)
		if (string_equal(value, names[i])) {
			*result = (int)i;
			return true;
		}
	return invalid(c, "unknown enumeration value");
}

/* Only notation is interpreted here; ownership and defaults belong to core. */
static bool decimal(conversion *c, const char *text, size_t size,
	size_t *position, uint64_t maximum, uint64_t *result)
{
	size_t start = *position;
	uint64_t value = 0;

	while (*position < size && text[*position] >= '0' &&
		text[*position] <= '9') {
		unsigned digit = text[(*position)++] - '0';

		if (value > (maximum - digit) / 10)
			return invalid(c, "notation integer out of range");
		value = value * 10 + digit;
	}
	if (*position == start)
		return invalid(c, "expected notation integer");
	*result = value;
	return true;
}

static bool notation(conversion *c, yyjson_val *value,
	const char **text, size_t *size)
{
	c->current = value;
	if (!yyjson_is_str(value))
		return invalid(c, "expected notation string");
	*text = yyjson_get_str(value);
	*size = yyjson_get_len(value);
	return (*size && !std::memchr(*text, 0, *size)) ||
	       invalid(c, "empty or NUL-containing notation");
}

static bool ranges(conversion *c, yyjson_val *value,
	const vmf_code_range **result, size_t *count)
{
	if (!array(c, value, count))
		return false;
	vmf_code_range *items = static_cast<vmf_code_range *>(
		reserve(c, *count, sizeof(*items)));

	if (*count && !items)
		return false;
	yyjson_arr_iter iter = yyjson_arr_iter_with(value);
	yyjson_val *item;
	size_t index = 0;
	static const char *const keys[] = {"first", "last"};

	while ((item = yyjson_arr_iter_next(&iter))) {
		yyjson_val *m[2];

		if (!object(c, item, keys, 2, 3, m) ||
			!unsigned_integer(c, m[0], UINT64_MAX,
				&items[index].first) ||
			!unsigned_integer(c, m[1], UINT64_MAX,
				&items[index].last))
			return false;
		++index;
	}
	*result = items;
	return true;
}

static bool rational(conversion *c, yyjson_val *value, vmf_rational *result)
{
	static const char *const keys[] = {"numerator", "denominator"};
	yyjson_val *m[2];

	return object(c, value, keys, 2, 3, m) &&
	       signed_integer(c, m[0], &result->numerator) &&
	       unsigned_integer(c, m[1], UINT64_MAX, &result->denominator);
}

static bool scale(conversion *c, yyjson_val *value,
	vmf_scale_definition *result)
{
	static const char *const keys[] = {"factor", "bias", "sentinels"};
	yyjson_val *m[3];

	if (!object(c, value, keys, 3, 3, m) ||
		!rational(c, m[0], &result->factor) ||
		!rational(c, m[1], &result->bias))
		return false;
	if (!m[2])
		return true;
	if (!array(c, m[2], &result->sentinel_count))
		return false;
	uint64_t *codes = static_cast<uint64_t *>(
		reserve(c, result->sentinel_count, sizeof(*codes)));

	if (result->sentinel_count && !codes)
		return false;
	result->sentinels = codes;
	yyjson_arr_iter iter = yyjson_arr_iter_with(m[2]);
	yyjson_val *item;
	size_t i = 0;

	while ((item = yyjson_arr_iter_next(&iter)))
		if (!unsigned_integer(c, item, UINT64_MAX, &codes[i++]))
			return false;
	return true;
}

static bool field_reference(conversion *c, yyjson_val *value,
	vmf_layout_reference *result)
{
	c->property = VMF_PROPERTY_DEPENDENCY;
	result->source = reinterpret_cast<uintptr_t>(value);
	return notation(c, value, &result->key.data, &result->key.size);
}

static bool condition(conversion *c, yyjson_val *value,
	vmf_layout_condition *result)
{
	static const char *const keys[] = {"all", "any", "negate"};
	yyjson_val *m[3];

	if (!object(c, value, keys, 3, 0, m))
		return false;
	if (!!m[0] == !!m[1])
		return invalid(c, "condition requires either all or any");
	result->mode = m[0] ? VMF_CONDITION_ALL : VMF_CONDITION_ANY;
	if (!array(c, m[0] ? m[0] : m[1], &result->term_count) ||
		(m[2] && !boolean(c, m[2], &result->negate)))
		return false;
	if (!result->term_count)
		return invalid(c, "empty condition");
	if (result->term_count > c->limits->max_schema_nodes)
		return fail(c, VMF_LIMIT_EXCEEDED, "condition term limit exceeded");
	auto *terms = static_cast<vmf_layout_condition_term *>(
		reserve(c, result->term_count,
			sizeof(vmf_layout_condition_term)));

	if (!terms)
		return false;
	result->terms = terms;
	yyjson_arr_iter iter = yyjson_arr_iter_with(m[0] ? m[0] : m[1]);
	yyjson_val *item;
	size_t index = 0;
	static const char *const term_keys[] = {
		"field", "mask", "values", "negate"};

	while ((item = yyjson_arr_iter_next(&iter))) {
		yyjson_val *t[4];
		vmf_layout_condition_term *term = &terms[index++];

		if (!object(c, item, term_keys, 4, 5, t) ||
			!field_reference(c, t[0], &term->field) ||
			!ranges(c, t[2], &term->values, &term->value_count) ||
			(t[3] && !boolean(c, t[3], &term->negate)))
			return false;
		if (t[1]) {
			term->mask.present = true;
			if (!unsigned_integer(c, t[1], UINT64_MAX,
				&term->mask.value))
				return false;
		}
	}
	return true;
}

static bool field(conversion *c, yyjson_val *value,
	vmf_layout_node *result)
{
	static const char *const keys[] = {"key", "number_of_bits", "type",
		"bit_order", "text_encoding", "length_from", "length_bias",
		"when", "allowed", "constant", "scale"};
	static const char *const types[] = {"unsigned", "bool", "enum",
		"twos_complement", "ones_complement", "sign_magnitude", "bits",
		"octets", "text", "literal"};
	yyjson_val *m[11];
	int type = 0;

	c->property = VMF_PROPERTY_KEY;
	if (!object(c, value, keys, 11, 1, m) ||
		!notation(c, m[0], &result->key.data, &result->key.size))
		return false;
	c->property = VMF_PROPERTY_ENCODING;
	if (m[2] && !enumeration(c, m[2], types, 10, &type))
		return false;
	if (m[1]) {
		if (!unsigned_integer(c, m[1], UINT64_MAX,
			&result->as.field.number_of_bits))
			return false;
	} else if (type == 1) {
		result->as.field.number_of_bits = 1;
	} else {
		c->current = value;
		invalid(c, "missing required property");
		if (c->error)
			append_path(c->error->path, &c->error->path_truncated,
				"number_of_bits", 14);
		return false;
	}
	static const vmf_encode_type encodings[] = {VMF_ENCODE_UNSIGNED,
		VMF_ENCODE_BOOL, VMF_ENCODE_ENUM, VMF_ENCODE_SIGNED,
		VMF_ENCODE_SIGNED, VMF_ENCODE_SIGNED, VMF_ENCODE_BITS,
		VMF_ENCODE_OCTETS, VMF_ENCODE_TEXT, VMF_ENCODE_LITERAL};

	result->as.field.encode_type = encodings[type];
	bool refined = type >= 3 && type <= 5;

	for (size_t i = 3; i < 11; ++i)
		refined = refined || m[i];
	if (!refined)
		return true;
	auto *r = static_cast<vmf_layout_refinements *>(
		reserve(c, 1, sizeof(vmf_layout_refinements)));

	if (!r)
		return false;
	result->as.field.refinements = r;
	if (type >= 3 && type <= 5)
		r->representation = static_cast<vmf_integer_representation>(
			VMF_INTEGER_TWOS_COMPLEMENT + type - 3);
	int code;
	static const char *const orders[] = {"default", "msb_first", "lsb_first"};
	static const char *const text_encodings[] = {"default", "ascii_7",
		"ascii_8", "latin_1", "utf_8"};

	if (m[3]) {
		if (!enumeration(c, m[3], orders, 3, &code))
			return false;
		r->bit_order = static_cast<vmf_bit_order>(code);
	}
	if (m[4]) {
		if (!enumeration(c, m[4], text_encodings, 5, &code))
			return false;
		r->text_encoding = static_cast<vmf_text_encoding>(code);
	}
	if (m[5] && !field_reference(c, m[5], &r->length_from))
		return false;
	if (m[6]) {
		r->length_bias.present = true;
		if (!signed_integer(c, m[6], &r->length_bias.value))
			return false;
	}
	if (m[7]) {
		auto *when = static_cast<vmf_layout_condition *>(
			reserve(c, 1, sizeof(vmf_layout_condition)));

		if (!when || !condition(c, m[7], when))
			return false;
		r->when = when;
	}
	if (m[8] && !ranges(c, m[8], &r->allowed, &r->allowed_count))
		return false;
	if (m[9]) {
		r->constant.present = true;
		if (!unsigned_integer(c, m[9], UINT64_MAX, &r->constant.value))
			return false;
	}
	if (m[10]) {
		c->current = m[10];
		if (type != 0 && (type < 3 || type > 5))
			return invalid(c, "scale requires an integer representation");
		vmf_scale_definition *value =
			static_cast<vmf_scale_definition *>(
				reserve(c, 1, sizeof(*value)));

		if (!value || !scale(c, m[10], value))
			return false;
		r->scale = value;
		result->as.field.encode_type = VMF_ENCODE_SCALED;
	}
	return true;
}

static bool standard(conversion *c, yyjson_val *edition,
	yyjson_val *raw, vmf_standard_selection *result)
{
	if (edition && raw)
		return invalid(c, "conflicting message standard selections");
	if (edition) {
		static const char *const names[] = {"MIL-STD-6017",
			"MIL-STD-6017A", "MIL-STD-6017B", "MIL-STD-6017C",
			"MIL-STD-6017D", "MIL-STD-6017E", "TIDP-TE-R2",
			"TIDP-TE-R3", "TIDP-TE-R4", "TIDP-TE-R5", "TIDP-TE-R6",
			"TIDP-TE-R7", "TIDP-FTE-R6"};
		int code;

		if (!enumeration(c, edition, names, 13, &code))
			return false;
		result->kind = VMF_STANDARD_EDITION;
		result->as.edition = (vmf_message_standard)code;
	} else if (raw) {
		if (string_equal(raw, "absent")) {
			result->kind = VMF_STANDARD_ABSENT;
			return true;
		}
		uint64_t code;

		if (!unsigned_integer(c, raw, UINT8_MAX, &code))
			return false;
		result->kind = VMF_STANDARD_RAW_CODE;
		result->as.raw_code = (uint8_t)code;
	}
	return true;
}

struct json_frame {
	yyjson_val *value;
	vmf_layout_node *node;
	yyjson_arr_iter children;
	yyjson_val *single;
	size_t next;
	bool entered;
};

static bool repeat(conversion *c, yyjson_val *body, vmf_layout_node *node,
	yyjson_val **children)
{
	static const char *const keys[] = {"body", "count", "count_from",
		"maximum", "minimum", "bias"};
	yyjson_val *m[6];

	if (!object(c, body, keys, 6, 1, m))
		return false;
	if (!!m[1] == !!m[2])
		return invalid(c, "repeat requires one count mechanism");
	*children = m[0];
	auto *data = &node->as.repeat;

	if (m[1]) {
		node->kind = VMF_LAYOUT_FIXED_REPEAT;
		if (m[3] || m[4] || m[5]) {
			c->current = m[3] ? m[3] : (m[4] ? m[4] : m[5]);
			return invalid(c, "inactive fixed repeat property");
		}
		return unsigned_integer(c, m[1], UINT64_MAX - 1, &data->count);
	}
	node->kind = VMF_LAYOUT_COUNTED_REPEAT;
	if (!m[3]) {
		c->current = body;
		invalid(c, "missing required property");
		if (c->error)
			append_path(c->error->path,
				&c->error->path_truncated, "maximum", 7);
		return false;
	}
	if (!field_reference(c, m[2], &data->count_from) ||
	    !unsigned_integer(c, m[3], UINT64_MAX - 1, &data->maximum))
		return false;
	if (m[4]) {
		data->minimum.present = true;
		if (!unsigned_integer(c, m[4], UINT64_MAX,
				&data->minimum.value))
			return false;
	}
	if (m[5]) {
		data->bias.present = true;
		if (!signed_integer(c, m[5], &data->bias.value))
			return false;
	}
	return true;
}

static bool frame_children(conversion *c, json_frame *frame,
	yyjson_val *children, bool root)
{
	vmf_layout_node *node = frame->node;

	node->body_is_list = yyjson_is_arr(children);
	if (node->body_is_list) {
		node->child_count = yyjson_arr_size(children);
		if (!node->child_count && !root) {
			c->current = children;
			return invalid(c, "empty nested group");
		}
		frame->children = yyjson_arr_iter_with(children);
	} else {
		node->child_count = 1;
		frame->single = children;
	}
	node->children = static_cast<vmf_layout_node *>(
		reserve(c, node->child_count, sizeof(vmf_layout_node)));
	return !node->child_count || node->children;
}

static bool enter(conversion *c, json_frame *frame)
{
	yyjson_val *value = frame->value;
	vmf_layout_node *node = frame->node;

	c->current = value;
	c->property = VMF_PROPERTY_INDEX;
	node->source = reinterpret_cast<uintptr_t>(value);
	frame->entered = true;
	if (yyjson_is_arr(value)) {
		node->kind = VMF_LAYOUT_GROUP;
		return frame_children(c, frame, value, false);
	}
	if (!yyjson_is_obj(value))
		return invalid(c, "expected field, group or wrapper");
	yyjson_val *optional = yyjson_obj_get(value, "optional");
	yyjson_val *recurrence = yyjson_obj_get(value, "recurrence");
	yyjson_val *repeated = yyjson_obj_get(value, "repeat");

	if (!optional && !recurrence && !repeated)
		return field(c, value, node);
	const char *name = optional ? "optional" :
		(recurrence ? "recurrence" : "repeat");
	const char *keys[] = {name, "key"};
	yyjson_val *m[2];

	if (!object(c, value, keys, 2, 1, m))
		return false;
	if (m[1] && !notation(c, m[1], &node->key.data, &node->key.size))
		return false;
	yyjson_val *children;

	if (optional) {
		node->kind = VMF_LAYOUT_OPTIONAL;
		children = optional;
	} else if (recurrence) {
		static const char *const names[] = {"maximum", "body"};
		yyjson_val *parts[2];

		node->kind = VMF_LAYOUT_RECURRENCE;
		if (!object(c, recurrence, names, 2, 3, parts) ||
		    !unsigned_integer(c, parts[0], UINT64_MAX - 1,
			    &node->as.repeat.maximum))
			return false;
		if (!node->as.repeat.maximum)
			return invalid(c,
				"recurrence maximum must be positive");
		children = parts[1];
	} else if (!repeat(c, repeated, node, &children)) {
		return false;
	}
	return frame_children(c, frame, children, false);
}

static bool parse_elements(conversion *c, yyjson_val *elements,
	vmf_layout_message *result)
{
	size_t capacity = c->source_count;

	if (c->limits->max_depth < capacity)
		capacity = c->limits->max_depth + 1;
	auto *frames = static_cast<json_frame *>(
		reserve(c, capacity, sizeof(json_frame)));

	if (!frames)
		return false;
	vmf_layout_node root{};
	frames[0].node = &root;
	frames[0].entered = true;
	if (!frame_children(c, &frames[0], elements, true))
		return false;
	size_t stack = 1;

	while (stack) {
		json_frame *frame = &frames[stack - 1];

		if (!frame->entered && !enter(c, frame))
			return false;
		if (frame->next == frame->node->child_count) {
			--stack;
			continue;
		}
		yyjson_val *child = frame->node->body_is_list ?
			yyjson_arr_iter_next(&frame->children) : frame->single;

		c->current = child;
		if (stack == capacity || stack > c->limits->max_depth)
			return fail(c, VMF_LIMIT_EXCEEDED,
				"schema depth limit exceeded");
		auto *position = const_cast<vmf_layout_node *>(
			&frame->node->children[frame->next++]);

		frames[stack++] = {child, position, {}, nullptr, 0, false};
	}
	result->elements = root.children;
	result->element_count = root.child_count;
	memory_deallocate(&c->scratch, frames);
	return true;
}

static yyjson_val *source_value(uintptr_t source)
{
	return reinterpret_cast<yyjson_val *>(source);
}

static yyjson_val *key_source(uintptr_t source)
{
	yyjson_val *value = source_value(source);
	yyjson_val *key = yyjson_obj_get(value, "key");

	return key ? key : value;
}

static bool message(conversion *c, yyjson_val *value,
	vmf_message_schema *result)
{
	static const char *const keys[] = {"message_number", "elements",
		"message_standard", "standard_version", "subtype", "octet_order"};
	yyjson_val *m[6];
	vmf_layout_message authored{};
	const char *text;
	size_t size, position = 1;
	uint64_t area, number;

	c->property = VMF_PROPERTY_IDENTITY;
	if (!object(c, value, keys, 6, 3, m) ||
		!notation(c, m[0], &text, &size))
		return false;
	if (text[0] != 'K' ||
		!decimal(c, text, size, &position, UINT8_MAX, &area) ||
		position == size || text[position++] != '.' ||
		!decimal(c, text, size, &position, UINT8_MAX, &number) ||
		position != size)
		return invalid(c, "invalid K-series message number");
	authored.message_number = {(uint8_t)area, (uint8_t)number};
	size_t count;

	if (!standard(c, m[2], m[3], &authored.standard) ||
		!array(c, m[1], &count))
		return false;
	if (m[4]) {
		uint64_t subtype;

		if (!unsigned_integer(c, m[4], UINT8_MAX, &subtype))
			return false;
		authored.subtype = {true, (uint8_t)subtype};
	}
	if (m[5]) {
		static const char *const names[] = {"default", "msb_first", "lsb_first"};
		int code;

		if (!enumeration(c, m[5], names, 3, &code))
			return false;
		authored.octet_order = static_cast<vmf_bit_order>(code);
	}

	authored.source = reinterpret_cast<uintptr_t>(value);
	if (!parse_elements(c, m[1], &authored))
		return false;
	vmf_layout_error error = layout_error(VMF_OK);
	error.schema.schema_index = c->schema_index;
	vmf_status status = lower_message(&c->document->memory,
		c->limits, &authored, result,
		&c->document->messages[c->schema_index], &error);

	if (status == VMF_OK)
		return true;
	c->index_position = error.schema.index_position;
	c->property = error.schema.property;
	bool key = error.schema.property == VMF_PROPERTY_KEY;
	c->current = key ? key_source(error.source) :
			   source_value(error.source);
	c->related = key ? key_source(error.related_source) :
			   source_value(error.related_source);
	fail(c, status, error.message);
	if (c->error) {
		c->error->related_index_position =
			error.schema.related_index_position;
		c->error->related_scope_id = error.schema.related_scope_id;
	}
	return false;
}

static bool allocate_messages(conversion *c, size_t count,
	vmf_message_schema **items)
{
	if (count > c->limits->max_schemas)
		return fail(c, VMF_LIMIT_EXCEEDED,
			"schema count limit exceeded");
	if (count > SIZE_MAX / sizeof(vmf_message_schema) ||
	    count > SIZE_MAX / sizeof(message_info))
		return fail(c, VMF_LIMIT_EXCEEDED, "allocation size overflow");
	*items = nullptr;
	if (count) {
		auto *memory = &c->document->memory;
		*items = static_cast<vmf_message_schema *>(memory_allocate(
			memory, count * sizeof(vmf_message_schema)));
		c->document->messages = static_cast<message_info *>(
			memory_allocate(memory, count * sizeof(message_info)));
		if (!*items || !c->document->messages)
			return fail(c, memory->failure,
				vmf_status_string(memory->failure));
		std::memset(*items, 0, count * sizeof(vmf_message_schema));
		std::memset(c->document->messages, 0,
			count * sizeof(message_info));
	}
	c->document->schemas.messages = *items;
	c->document->schemas.message_count = count;
	return true;
}

static bool convert_message(conversion *c, yyjson_val *value)
{
	vmf_message_schema *item;

	if (!allocate_messages(c, 1, &item))
		return false;
	c->schema_index = 0;
	if (!message(c, value, item))
		return false;
	c->schema_index = SIZE_MAX;
	return true;
}

static bool convert(conversion *c, yyjson_val *value)
{
	c->current = value;
	if (!yyjson_is_obj(value))
		return invalid(c, "expected object");
	yyjson_val *format = nullptr;
	yyjson_obj_iter properties = yyjson_obj_iter_with(value);
	yyjson_val *key;

	while ((key = yyjson_obj_iter_next(&properties)))
		if (string_equal(key, "format")) {
			if (format) {
				c->current = key;
				return invalid(c, "duplicate property");
			}
			format = yyjson_obj_iter_get_val(key);
		}

	if ((!format && yyjson_obj_get(value, "schemas")) ||
		(format && yyjson_is_str(format) &&
		 !string_equal(format, "vmf-schema/1")))
		return fail(c, VMF_UNSUPPORTED_SCHEMA_FEATURE,
			"unsupported schema format");
	static const char *const keys[] = {"format", "envelope", "messages",
		"message_standard", "standard_version"};
	static const char *const profiles[] = {"B", "C", "D", "D1"};
	yyjson_val *m[5];
	int profile = -1;
	size_t count;

	if (!object(c, value, keys, 5, 5, m) ||
		!string_equal(m[0], "vmf-schema/1") ||
		(m[1] && !enumeration(c, m[1], profiles, 4, &profile)) ||
		!array(c, m[2], &count) ||
		!standard(c, m[3], m[4], &c->document->schemas.standard))
		return invalid(c, "invalid schema document");
	vmf_message_schema *items;

	if (!allocate_messages(c, count, &items))
		return false;
	c->document->schemas.envelope = (vmf_envelope_version)(profile + 1);
	yyjson_arr_iter iter = yyjson_arr_iter_with(m[2]);
	yyjson_val *item;
	size_t i = 0;

	while ((item = yyjson_arr_iter_next(&iter))) {
		c->schema_index = i;
		if (!message(c, item, &items[i++]))
			return false;
	}
	c->schema_index = SIZE_MAX;
	return true;
}

static size_t source_position(conversion *c, yyjson_val *value)
{
	for (size_t i = 0; i < c->source_count; ++i)
		if (c->sources[i].value == value)
			return i;
	return SIZE_MAX;
}

static yyjson_val *common_source(conversion *c, yyjson_val *a,
	yyjson_val *b)
{
	size_t first = source_position(c, a);
	size_t second = source_position(c, b);

	if (first == SIZE_MAX || second == SIZE_MAX)
		return nullptr;
	while (c->sources[first].depth > c->sources[second].depth)
		first = c->sources[first].parent;
	while (c->sources[second].depth > c->sources[first].depth)
		second = c->sources[second].parent;
	while (first != second) {
		first = c->sources[first].parent;
		second = c->sources[second].parent;
	}
	return c->sources[first].value;
}

/* Width is a precise source location only when the width itself violates an
 * intrinsic bound. Otherwise retain the whole field: native diagnostics do
 * not identify which of several encoding refinements caused the failure.
 */
static bool invalid_width(conversion *c, const vmf_index_schema *index)
{
	uint64_t width = index->number_of_bits;

	if (width == VMF_UNITS_UNKNOWN || width > c->limits->max_field_bits)
		return true;
	if (index->indicator)
		return width > 1;
	if (index->encode_type <= VMF_ENCODE_SCALED) {
		if (!width || width > 64)
			return true;
		if (index->encode_type == VMF_ENCODE_BOOL && width != 1)
			return true;
		return index->refinements &&
			index->refinements->representation > VMF_INTEGER_UNSIGNED &&
			width < 2;
	}
	bool literal = index->encode_type == VMF_ENCODE_LITERAL;
	bool variable = literal || (index->refinements &&
		index->refinements->length_from.count);
	unsigned unit = index->encode_type == VMF_ENCODE_BITS ? 1 : 8;

	if (index->encode_type == VMF_ENCODE_TEXT || literal) {
		vmf_text_encoding encoding = index->refinements ?
			index->refinements->text_encoding : VMF_TEXT_DEFAULT;

		if (encoding == VMF_TEXT_DEFAULT || encoding == VMF_TEXT_ASCII_7)
			unit = 7;
	}
	return (!variable && !width) || width % unit;
}

static yyjson_val *native_source(conversion *c,
	const vmf_error *error, size_t position, bool related)
{
	if (error->schema_index >= c->document->schemas.message_count)
		return c->current;
	const vmf_message_schema *message =
		&c->document->schemas.messages[error->schema_index];
	const message_info *sources =
		&c->document->messages[error->schema_index];

	if (!related && error->property == VMF_PROPERTY_REPEAT &&
		error->related_scope_id) {
		for (size_t i = 0; i < message->repeat_count; ++i)
			if (message->repeats[i].id == error->related_scope_id) {
				auto *value = source_value(sources->repeats[i]);
				return yyjson_obj_get(value, "repeat");
			}
	}
	if (!related && error->property == VMF_PROPERTY_DEPENDENCY) {
		yyjson_val *reference_source = nullptr;

		/* Core identifies the consuming native row, not a condition term.
		 * One candidate identifies the exact key. Several candidates keep
		 * their common source container rather than guessing a culprit.
		 */
		for (reference *entry = sources->references; entry;
			entry = entry->next) {
			if (entry->index_position != position)
				continue;
			reference_source = reference_source ?
				common_source(c, reference_source,
					source_value(entry->authored.source)) :
				source_value(entry->authored.source);
		}
		if (reference_source)
			return reference_source;
	}
	if (position < message->index_count) {
		yyjson_val *value = source_value(sources->indexes[position]);
		const char *property = nullptr;

		if (related || error->property == VMF_PROPERTY_KEY)
			property = "key";
		else if (error->property == VMF_PROPERTY_ENCODING &&
			invalid_width(c, &message->indexes[position]))
			property = "number_of_bits";
		yyjson_val *member = property ? yyjson_obj_get(value, property) :
			nullptr;

		return member ? member : value;
	}
	return source_value(sources->source);
}

static bool validate(conversion *c)
{
	vmf_allocator allocator = {
		memory_allocate, memory_deallocate, &c->document->memory};
	vmf_error error;
	vmf_status status = vmf_schema_set_validate(&c->document->schemas,
		c->limits, &allocator, &error);

	if (status == VMF_OK)
		return true;
	if (c->document->memory.failure != VMF_OK)
		status = c->document->memory.failure;
	c->schema_index = error.schema_index;
	c->index_position = error.index_position;
	c->property = error.property;
	c->current = native_source(c, &error, error.index_position, false);
	c->related = error.related_index_position == SIZE_MAX ? nullptr :
		native_source(c, &error, error.related_index_position, true);
	fail(c, status, vmf_status_string(status));
	if (c->error) {
		c->error->related_index_position = error.related_index_position;
		c->error->related_scope_id = error.related_scope_id;
	}
	return false;
}

static void release_sources(conversion *c)
{
	auto *memory = &c->document->memory;

	for (size_t i = 0; i < c->document->schemas.message_count; ++i) {
		auto *info = &c->document->messages[i];

		memory_deallocate(memory, info->indexes);
		memory_deallocate(memory, info->repeats);
		reference *entry = info->references;

		while (entry) {
			reference *next = entry->next;

			memory_deallocate(memory, entry);
			entry = next;
		}
		info->indexes = info->repeats = nullptr;
		info->references = nullptr;
	}
}

static vmf_status load(const char *data, size_t size,
	const vmf_schema_json_options *options,
	vmf_schema_json_document **result, vmf_schema_json_error *error,
	bool (*convert_root)(conversion *, yyjson_val *))
{
	if (result)
		*result = nullptr;
	if (error)
		*error = diagnostic(VMF_OK);
	vmf_status status = VMF_OK;
	vmf_allocator allocator = {
		default_allocate, default_deallocate, nullptr};

	if (!data || !options || !result)
		status = VMF_INVALID_ARGUMENT;
	else if (options->allocator) {
		if (!!options->allocator->allocate !=
			!!options->allocator->deallocate)
			status = VMF_INVALID_ARGUMENT;
		else if (options->allocator->allocate)
			allocator = *options->allocator;
	}
	if (status == VMF_OK && size > options->max_json_bytes)
		status = VMF_LIMIT_EXCEEDED;
	if (status == VMF_OK && !size)
		status = VMF_TRUNCATED;
	if (status != VMF_OK) {
		if (error) {
			*error = diagnostic(status);
			if (status == VMF_TRUNCATED)
				error->byte_offset = 0;
		}
		return status;
	}
	memory_state memory = {allocator, nullptr, 0,
		options->max_memory_bytes, VMF_OK};
	void *storage =
		memory_allocate(&memory, sizeof(vmf_schema_json_document));

	if (!storage) {
		if (error)
			*error = diagnostic(memory.failure);
		return memory.failure;
	}
	vmf_schema_json_document *document =
		new (storage) vmf_schema_json_document{memory, {}, nullptr};
	yyjson_alc json_allocator = {memory_allocate, memory_reallocate,
		memory_deallocate, &document->memory};
	yyjson_read_err read_error;
	yyjson_doc *json = yyjson_read_opts(const_cast<char *>(data), size,
		YYJSON_READ_BIGNUM_AS_RAW, &json_allocator, &read_error);

	if (!json) {
		status = document->memory.failure;
		if (status == VMF_OK) {
			yyjson_read_code code = read_error.code;

			status = code == YYJSON_READ_ERROR_UNEXPECTED_END ||
				 code == YYJSON_READ_ERROR_EMPTY_CONTENT
				? VMF_TRUNCATED : VMF_MALFORMED;
		}
		if (error) {
			*error = diagnostic(status);
			if (document->memory.failure == VMF_OK)
				error->byte_offset = read_error.pos;
		}
	} else {
		conversion c = {};

		c.document = document;
		c.limits = &options->limits;
		c.error = error;
		c.schema_index = SIZE_MAX;
		c.index_position = SIZE_MAX;
		c.current = yyjson_doc_get_root(json);
		c.scratch = {{memory_allocate, memory_deallocate,
			      &document->memory}, nullptr, 0, SIZE_MAX, VMF_OK};
		bool converted = source_tree(&c, json) &&
			convert_root(&c, c.current);

		if (converted)
			validate(&c);
		status = c.status;
		if (status == VMF_OK)
			release_sources(&c);
		release_memory(&c.scratch);
		yyjson_doc_free(json);
	}
	if (status != VMF_OK) {
		vmf_schema_json_destroy(document);
		return status;
	}
	*result = document;
	return VMF_OK;
}

} /* namespace */

vmf_schema_json_options vmf_schema_json_default_options(void)
{
	return {vmf_default_limits(), 16u * 1024 * 1024, 64u * 1024 * 1024,
		nullptr};
}

vmf_status vmf_schema_json_load(const char *data, size_t size,
	const vmf_schema_json_options *options,
	vmf_schema_json_document **result, vmf_schema_json_error *error)
{
	return load(data, size, options, result, error, convert);
}

vmf_status vmf_schema_json_load_message(const char *data, size_t size,
	const vmf_schema_json_options *options,
	vmf_schema_json_document **result, vmf_schema_json_error *error)
{
	return load(data, size, options, result, error, convert_message);
}

const vmf_schema_set *vmf_schema_json_schemas(
	const vmf_schema_json_document *document)
{
	return document ? &document->schemas : nullptr;
}

vmf_status vmf_schema_json_find_scope(const vmf_schema_json_document *document,
	const vmf_message_schema *message, vmf_string key,
	vmf_scope_ref *result)
{
	return find_scope(vmf_schema_json_schemas(document),
		document ? document->messages : nullptr, message, key, result);
}

void vmf_schema_json_destroy(vmf_schema_json_document *document)
{
	if (document)
		release_memory(&document->memory);
}
