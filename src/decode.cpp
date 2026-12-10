#include <vmf/decode.h>
#include "codec.hpp"

#include <cstddef>
#include <cstring>

struct alignas(std::max_align_t) decode_block {
	decode_block *next;
	decode_block **link;
	size_t size;
};

struct vmf_decoded_pdu {
	vmf_allocator allocator;
	decode_block *blocks;
	size_t allocated;
	size_t budget;
	vmf_status status;
	vmf_envelope_version profile;
	vmf_envelope_event envelope;
	vmf_decoded_event *events;
	size_t count;
	size_t capacity;
	size_t event_limit;
};

namespace
{

using vmf_internal::make_error;

static void release(vmf_decoded_pdu *out, void *data)
{
	if (!data || !out->allocator.allocate)
		return;
	auto *block = static_cast<decode_block *>(data) - 1;

	*block->link = block->next;
	if (block->next)
		block->next->link = block->link;
	out->allocated -= block->size;
	out->allocator.deallocate(out->allocator.user, block);
}

/* Caller storage grows from both ends. Copied data stays at stable
 * addresses below the events, which are appended in reverse order.
 */
static size_t packed_available(const vmf_decoded_pdu *out)
{
	auto *begin = reinterpret_cast<const uint8_t *>(out);
	auto *end = reinterpret_cast<const uint8_t *>(out->events);

	return static_cast<size_t>(end - begin) - out->allocated;
}

static void packed_full(vmf_decoded_pdu *out)
{
	out->status = out->capacity < out->budget ? VMF_BUFFER_TOO_SMALL :
		VMF_LIMIT_EXCEEDED;
}

static void *pack(vmf_decoded_pdu *out, size_t count, size_t width)
{
	size_t available = packed_available(out);
	/* An element's alignment divides its size. */
	size_t alignment = width & (0 - width);
	if (alignment > alignof(std::max_align_t))
		alignment = alignof(std::max_align_t);
	size_t padding = (0 - out->allocated) % alignment;

	if (padding > available || count > (available - padding) / width) {
		packed_full(out);
		return nullptr;
	}
	out->allocated += padding;
	auto *result = reinterpret_cast<uint8_t *>(out) + out->allocated;
	out->allocated += count * width;
	return result;
}

static void *allocate(vmf_decoded_pdu *out, size_t count, size_t width)
{
	if (!count || out->status != VMF_OK)
		return nullptr;
	if (!out->allocator.allocate)
		return pack(out, count, width);
	size_t available = out->budget - out->allocated;

	if (available < sizeof(decode_block) ||
		count > (available - sizeof(decode_block)) / width) {
		out->status = VMF_LIMIT_EXCEEDED;
		return nullptr;
	}
	size_t size = sizeof(decode_block) + count * width;
	auto *block = static_cast<decode_block *>(
		out->allocator.allocate(out->allocator.user, size));

	if (!block) {
		out->status = VMF_OUT_OF_MEMORY;
		return nullptr;
	}
	*block = {out->blocks, &out->blocks, size};
	if (out->blocks)
		out->blocks->link = &block->next;
	out->blocks = block;
	out->allocated += size;
	return block + 1;
}

static void *copy(vmf_decoded_pdu *out, const void *source, size_t count,
	size_t width)
{
	void *data = allocate(out, count, width);

	if (data)
		std::memcpy(data, source, count * width);
	return data;
}

static void *grow(vmf_decoded_pdu *out, void *data, size_t used,
	size_t *capacity, size_t needed, size_t maximum, size_t width)
{
	if (needed <= *capacity)
		return data;
	if (needed > maximum) {
		out->status = VMF_LIMIT_EXCEEDED;
		return nullptr;
	}
	size_t next = *capacity < 4 ? 4 :
		*capacity > maximum / 2 ? maximum : *capacity * 2;

	if (next < needed)
		next = needed;
	if (next > maximum)
		next = maximum;
	size_t available = out->budget - out->allocated;

	if (available < sizeof(decode_block) ||
		next > (available - sizeof(decode_block)) / width)
		next = needed;
	void *result = allocate(out, next, width);

	if (!result)
		return nullptr;
	if (used)
		std::memcpy(result, data, used * width);
	release(out, data);
	*capacity = next;
	return result;
}

static void copy_text(vmf_decoded_pdu *out, vmf_header_text *text)
{
	text->value.data = static_cast<const char *>(
		copy(out, text->value.data, text->value.size, 1));
}

static void copy_bytes(vmf_decoded_pdu *out, vmf_header_bytes *bytes)
{
	bytes->data = static_cast<const uint8_t *>(
		copy(out, bytes->data, bytes->size, 1));
}

static const vmf_address *copy_addresses(vmf_decoded_pdu *out,
	const vmf_address *input, size_t count)
{
	auto *addresses = static_cast<vmf_address *>(
		copy(out, input, count, sizeof(*input)));

	for (size_t i = 0; i < count && out->status == VMF_OK; ++i)
		copy_text(out, &addresses[i].name);
	return addresses;
}

static void copy_security(vmf_decoded_pdu *out, vmf_security *security)
{
	copy_bytes(out, &security->keying_material);
	copy_bytes(out, &security->initialization);
	copy_bytes(out, &security->authentication_a);
	copy_bytes(out, &security->authentication_b);
	copy_bytes(out, &security->padding);
	auto *tokens = static_cast<vmf_header_bytes *>(
		copy(out, security->tokens, security->token_count,
			sizeof(vmf_header_bytes)));

	security->tokens = tokens;
	for (size_t i = 0; i < security->token_count && out->status == VMF_OK;
	     ++i)
		copy_bytes(out, &tokens[i]);
}

static void copy_descriptor(vmf_decoded_pdu *out, vmf_message_header *message)
{
	copy_text(out, &message->file_name);
	copy_text(out, &message->marking_c);
	copy_text(out, &message->response.amplification);
	message->markings = static_cast<const uint16_t *>(
		copy(out, message->markings, message->marking_count,
			sizeof(uint16_t)));
	auto *references = static_cast<vmf_reference *>(
		copy(out, message->references, message->reference_count,
			sizeof(vmf_reference)));

	message->references = references;
	for (size_t i = 0;
		i < message->reference_count && out->status == VMF_OK; ++i)
		copy_text(out, &references[i].originator.name);
	copy_security(out, &message->security);
}

static void copy_envelope(vmf_decoded_pdu *out,
	const vmf_envelope_event *input)
{
	auto *header = static_cast<vmf_header_fields *>(
		copy(out, input->header, 1, input->object_size));

	if (!header)
		return;
	out->envelope = *input;
	out->envelope.header = header;
	copy_text(out, &header->originator.name);
	header->recipients = copy_addresses(
		out, header->recipients, header->recipient_count);
	header->information_addressees = copy_addresses(
		out, header->information_addressees,
		header->information_addressee_count);
	auto *messages = static_cast<vmf_message_header *>(
		copy(out, header->messages, header->message_count,
			sizeof(vmf_message_header)));

	header->messages = messages;
	for (size_t i = 0; i < header->message_count && out->status == VMF_OK;
	     ++i)
		copy_descriptor(out, &messages[i]);
}

struct collector {
	vmf_decoded_pdu *out;
	const vmf_schema_set *schemas;
	vmf_string **keys;
	size_t descriptor;
	vmf_repeat_occurrence *path;
	size_t path_count;
	size_t path_capacity;
	const vmf_repeat_occurrence *path_copy;
	uint8_t *chunk;
	size_t chunk_size;
	size_t chunk_capacity;
	size_t units;
};

static vmf_string field_key(collector *c, size_t schema, size_t index)
{
	const vmf_message_schema *message = c->schemas->messages + schema;
	vmf_string key = message->indexes[index].key;

	if (!key.size)
		return {};
	vmf_decoded_pdu *out = c->out;

	if (!c->keys) {
		c->keys = static_cast<vmf_string **>(allocate(
			out, c->schemas->message_count, sizeof(*c->keys)));
		if (!c->keys)
			return {};
		std::memset(c->keys, 0,
			c->schemas->message_count * sizeof(*c->keys));
	}
	if (!c->keys[schema]) {
		c->keys[schema] = static_cast<vmf_string *>(allocate(out,
			message->index_count, sizeof(vmf_string)));
		if (!c->keys[schema])
			return {};
		std::memset(c->keys[schema], 0,
			message->index_count * sizeof(vmf_string));
	}
	vmf_string *cached = c->keys[schema] + index;

	if (!cached->data)
		*cached = {static_cast<const char *>(
			copy(out, key.data, key.size, 1)), key.size};
	return *cached;
}

static bool append(collector *c, const vmf_event *event)
{
	vmf_decoded_pdu *out = c->out;
	vmf_decoded_event *record;

	if (out->allocator.allocate) {
		auto *events = static_cast<vmf_decoded_event *>(grow(out,
			out->events, out->count, &out->capacity, out->count + 1,
			out->event_limit, sizeof(vmf_decoded_event)));
		if (!events)
			return false;
		out->events = events;
		record = events + out->count;
	} else {
		if (out->count == out->event_limit) {
			out->status = VMF_LIMIT_EXCEEDED;
			return false;
		}
		if (sizeof(*record) > packed_available(out)) {
			packed_full(out);
			return false;
		}
		auto *end = reinterpret_cast<uint8_t *>(out->events);
		record = reinterpret_cast<vmf_decoded_event *>(
			end - sizeof(*record));
		out->events = record;
	}
	++out->count;

	*record = {};
	record->event = *event;
	record->event.schema = nullptr;
	record->event.index = nullptr;
	record->descriptor_index = c->descriptor;
	record->schema_index = SIZE_MAX;
	record->index_position = SIZE_MAX;
	if (event->schema)
		record->schema_index = event->schema - c->schemas->messages;
	if (event->index) {
		record->index_position = event->index - event->schema->indexes;
		record->key = field_key(c, record->schema_index,
			record->index_position);
	}
	if (c->path_count && !c->path_copy)
		c->path_copy = static_cast<const vmf_repeat_occurrence *>(
			copy(out, c->path, c->path_count, sizeof(*c->path)));
	record->path = c->path_copy;
	record->path_count = c->path_count;
	return out->status == VMF_OK;
}

static bool collect_field(collector *c, vmf_event *event)
{
	const void *bytes;
	size_t size;
	bool last;
	size_t bit_count = 0;
	vmf_field *field = &event->as.field.value;

	switch (event->field_kind) {
	case VMF_FIELD_TEXT:
		bytes = field->text.data;
		size = field->text.size;
		last = field->text.last;
		break;
	case VMF_FIELD_OCTETS:
		bytes = field->octets.data;
		size = field->octets.size;
		last = field->octets.last;
		break;
	case VMF_FIELD_BITS:
		bytes = field->bits.data;
		size = field->bits.bit_count / 8 +
			(field->bits.bit_count % 8 != 0);
		last = field->bits.last;
		bit_count = field->bits.bit_count;
		break;
	default:
		return append(c, event);
	}
	vmf_decoded_pdu *out = c->out;

	if (size > SIZE_MAX - c->chunk_size ||
		bit_count > SIZE_MAX - c->units) {
		out->status = VMF_LIMIT_EXCEEDED;
		return false;
	}
	if (size && !out->allocator.allocate) {
		auto *part = static_cast<uint8_t *>(copy(out, bytes, size, 1));
		if (!part)
			return false;
		if (!c->chunk_size)
			c->chunk = part;
		c->chunk_size += size;
	} else if (size) {
		auto *chunk = static_cast<uint8_t *>(grow(out, c->chunk,
			c->chunk_size, &c->chunk_capacity, c->chunk_size + size,
			out->budget, 1));

		if (!chunk)
			return false;
		c->chunk = chunk;
		std::memcpy(chunk + c->chunk_size, bytes, size);
		c->chunk_size += size;
	}
	if (event->field_kind == VMF_FIELD_BITS)
		c->units += bit_count;
	if (!last)
		return true;
	event->as.field.offset_units = 0;
	if (event->field_kind == VMF_FIELD_TEXT)
		field->text = {reinterpret_cast<const char *>(c->chunk),
			c->chunk_size, true};
	else if (event->field_kind == VMF_FIELD_OCTETS)
		field->octets = {c->chunk, c->chunk_size, true};
	else
		field->bits = {c->chunk, c->units, true};
	c->chunk = nullptr;
	c->chunk_size = c->chunk_capacity = 0;
	c->units = 0;
	return append(c, event);
}

static bool collect(collector *c, vmf_event *event)
{
	vmf_decoded_pdu *out = c->out;

	if (event->kind == VMF_EVENT_ENVELOPE) {
		copy_envelope(out, &event->as.envelope);
		if (out->status != VMF_OK)
			return false;
		event->as.envelope = out->envelope;
	} else if (event->kind == VMF_EVENT_MESSAGE_BEGIN) {
		c->descriptor = event->as.message.index;
	}
	if (event->scope.kind == VMF_SCOPE_REPEAT_BODY &&
		event->kind == VMF_EVENT_GROUP_BEGIN) {
		void *path;
		if (out->allocator.allocate)
			path = grow(out, c->path, c->path_count,
				&c->path_capacity, c->path_count + 1,
				SIZE_MAX, sizeof(*c->path));
		else {
			path = allocate(out, c->path_count + 1,
				sizeof(*c->path));
			if (path && c->path_count)
				std::memcpy(path, c->path,
					c->path_count * sizeof(*c->path));
		}
		if (!path)
			return false;
		c->path = static_cast<vmf_repeat_occurrence *>(path);
		c->path[c->path_count++] = {event->scope.id, event->occurrence};
		c->path_copy = out->allocator.allocate ? nullptr : c->path;
	}
	if (event->kind == VMF_EVENT_FIELD)
		return collect_field(c, event);
	if (!append(c, event))
		return false;
	if (event->scope.kind == VMF_SCOPE_REPEAT_BODY &&
		event->kind == VMF_EVENT_GROUP_END) {
		--c->path_count;
		c->path_copy = c->path_count && !out->allocator.allocate ?
			c->path : nullptr;
	}
	if (event->kind == VMF_EVENT_MESSAGE_END)
		c->descriptor = SIZE_MAX;
	return true;
}

static vmf_status fail(vmf_decode_error *error, vmf_status status)
{
	error->codec.status = status;
	return status;
}

static vmf_status decode(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, vmf_decoded_pdu **result,
	vmf_decode_error *error, bool envelope_only, void *storage = nullptr,
	size_t capacity = 0)
{
	vmf_decode_error local = {};

	if (!error)
		error = &local;
	*error = {make_error(VMF_OK), 0, false, false, {}};
	if (result)
		*result = nullptr;
	if (!decoder || (!data && size) || !limits || !result ||
		!limits->max_events || !limits->max_working_bytes ||
		reinterpret_cast<uintptr_t>(storage) %
			alignof(std::max_align_t))
		return fail(error, VMF_INVALID_ARGUMENT);
	vmf_decoder_reset(decoder);
	if (limits->max_working_bytes < sizeof(vmf_decoded_pdu))
		return fail(error, VMF_LIMIT_EXCEEDED);
	auto *out = static_cast<vmf_decoded_pdu *>(storage);
	if (out) {
		if (capacity > limits->max_working_bytes)
			capacity = limits->max_working_bytes;
		size_t end = capacity - capacity % alignof(vmf_decoded_event);
		if (end < sizeof(*out)) {
			bool short_block = capacity < limits->max_working_bytes;
			return fail(error, short_block ? VMF_BUFFER_TOO_SMALL :
				VMF_LIMIT_EXCEEDED);
		}
		*out = {};
		out->capacity = capacity;
		out->events = reinterpret_cast<vmf_decoded_event *>(
			static_cast<uint8_t *>(storage) + end);
	} else {
		vmf_allocator allocator = decoder->config.allocator;
		out = static_cast<vmf_decoded_pdu *>(
			allocator.allocate(allocator.user, sizeof(*out)));
		if (!out)
			return fail(error, VMF_OUT_OF_MEMORY);
		*out = {};
		out->allocator = allocator;
	}
	out->allocated = sizeof(*out);
	out->budget = limits->max_working_bytes;
	out->profile = decoder->config.profile;
	out->event_limit = limits->max_events;

	collector c = {};

	c.out = out;
	c.schemas = decoder->config.schemas;
	c.descriptor = SIZE_MAX;
	vmf_input input = {data, size, 0, true};
	auto status = envelope_only ? vmf_decoder_begin_envelope(decoder)
				    : vmf_decoder_begin_pdu(decoder);

	while (status == VMF_OK) {
		vmf_event event = {};

		status = vmf_decoder_next(decoder, &input, &event);
		if (status == VMF_OK && !collect(&c, &event))
			status = out->status;
	}
	error->consumed = input.used;
	error->codec = vmf_decoder_error(decoder);
	if (status == VMF_DONE)
		status = VMF_OK;
	if (status == VMF_OK && !envelope_only && input.used != input.size) {
		error->codec.offset = static_cast<uint64_t>(input.used) * 8;
		error->trailing_input = true;
		status = VMF_MALFORMED;
	}
	if (status != VMF_OK) {
		const vmf_header_fields *header = vmf_decoded_pdu_header(out);
		size_t descriptor = error->codec.message_index;

		if (descriptor == SIZE_MAX)
			descriptor = c.descriptor;
		if (header && header->messages &&
			descriptor < header->message_count) {
			error->codec.message_index = descriptor;
			error->identity_present = true;
			error->identity = header->messages[descriptor].id;
		}
		vmf_decoded_pdu_destroy(out);
	} else {
		if (c.keys)
			for (size_t i = 0; i < c.schemas->message_count; ++i)
				release(out, c.keys[i]);
		release(out, c.keys);
		release(out, c.path);
		if (storage) {
			for (size_t i = 0; i < out->count / 2; ++i) {
				size_t j = out->count - 1 - i;
				vmf_decoded_event tmp = out->events[i];
				out->events[i] = out->events[j];
				out->events[j] = tmp;
			}
		}
		*result = out;
	}
	vmf_decoder_reset(decoder);
	return fail(error, status);
}

} /* namespace */

vmf_decode_limits vmf_decode_default_limits(void)
{
	return {65536, 64u * 1024u * 1024u};
}

vmf_status vmf_decode_pdu(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, vmf_decoded_pdu **result,
	vmf_decode_error *error)
{
	return decode(decoder, data, size, limits, result, error, false);
}

vmf_status vmf_inspect_envelope(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, vmf_decoded_pdu **result,
	vmf_decode_error *error)
{
	return decode(decoder, data, size, limits, result, error, true);
}

vmf_layout vmf_decode_storage_layout(const vmf_decode_limits *limits)
{
	if (!limits || !limits->max_events || !limits->max_working_bytes)
		return {};
	return {limits->max_working_bytes, alignof(std::max_align_t)};
}

vmf_layout vmf_inspect_storage_layout(const vmf_decode_limits *limits,
	const vmf_limits *codec_limits)
{
	vmf_layout layout = vmf_decode_storage_layout(limits);
	if (!codec_limits || !codec_limits->max_header_bytes)
		return {};
	/* Every nonempty header allocation needs less padding than its
	 * size. Its source objects all fit the decoder's header arena.
	 */
	const size_t fixed = sizeof(vmf_decoded_pdu) +
		sizeof(vmf_decoded_event) + alignof(vmf_decoded_event);
	if (layout.size >= fixed && codec_limits->max_header_bytes <=
		(layout.size - fixed) / 2)
		layout.size = fixed + 2 * codec_limits->max_header_bytes;
	return layout;
}

vmf_status vmf_decode_pdu_into(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, void *storage,
	size_t capacity, vmf_decoded_pdu **result, vmf_decode_error *error)
{
	return decode(storage ? decoder : nullptr, data, size, limits, result,
		error, false, storage, capacity);
}

vmf_status vmf_inspect_envelope_into(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, void *storage,
	size_t capacity, vmf_decoded_pdu **result, vmf_decode_error *error)
{
	return decode(storage ? decoder : nullptr, data, size, limits, result,
		error, true, storage, capacity);
}

const vmf_envelope_event *vmf_decoded_pdu_envelope(
	const vmf_decoded_pdu *result)
{
	return result ? &result->envelope : nullptr;
}

const vmf_header_fields *vmf_decoded_pdu_header(const vmf_decoded_pdu *result)
{
	return result ? vmf_internal::fields(&result->envelope) : nullptr;
}

vmf_envelope_version vmf_decoded_pdu_profile(const vmf_decoded_pdu *result)
{
	return result ? result->profile : VMF_ENVELOPE_UNSPECIFIED;
}

const vmf_decoded_event *vmf_decoded_pdu_events(const vmf_decoded_pdu *result,
	size_t *count)
{
	if (count)
		*count = result ? result->count : 0;
	return result ? result->events : nullptr;
}

void vmf_decoded_pdu_destroy(vmf_decoded_pdu *result)
{
	if (!result || !result->allocator.allocate)
		return;
	while (result->blocks)
		release(result, result->blocks + 1);
	result->allocator.deallocate(result->allocator.user, result);
}
