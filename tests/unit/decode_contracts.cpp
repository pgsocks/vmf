#include <gtest/gtest.h>
#include <vmf/author.h>
#include <vmf/decode.hpp>
#include "fixtures.hpp"
#include "managed_consumer.h"
#include <cstddef>
#include <cstdlib>

extern "C" int vmf_decode_c_consumer(void);

namespace
{

struct handles {
	vmf_decoder *decoder = nullptr;
	vmf_decoded_pdu *pdu = nullptr;

	~handles()
	{
		vmf_decoded_pdu_destroy(pdu);
		vmf_decoder_destroy(decoder);
	}
};

TEST(OwnedDecode, PublicC11Consumer)
{
	EXPECT_EQ(1, vmf_decode_c_consumer());
}

class Collected : public testing::TestWithParam<bool>
{
protected:
	alignas(std::max_align_t) uint8_t storage[65536];

	vmf_status decode(handles &h, const std::vector<uint8_t> &input,
		const vmf_decode_limits &limits)
	{
		if (GetParam())
			return vmf_decode_pdu_into(h.decoder, input.data(),
				input.size(), &limits, storage, sizeof(storage),
				&h.pdu, nullptr);
		return vmf_decode_pdu(h.decoder, input.data(), input.size(),
			&limits, &h.pdu, nullptr);
	}
};

INSTANTIATE_TEST_SUITE_P(Storage, Collected, testing::Bool());

TEST_P(Collected, CopiesEnvelopeAndFieldsOfMultipleBodies)
{
	handles h;
	char key[] = "value";

	{
		fixtures::example_schema schema = {};

		schema.schema.message_number = {1, 1};
		schema.schema.indexes = schema.indexes;
		schema.set = {VMF_ENVELOPE_C, &schema.schema, 1, {}};
		schema.set.standard.kind = VMF_STANDARD_RAW_CODE;
		fixtures::add_index(&schema, 1, 0, 8)->key = {key, 5};
		auto options = vmf_options_for_schemas(&schema.set);
		auto input = fixtures::packet(VMF_ENVELOPE_C, {0x5a}, true, 2);
		auto limits = vmf_decode_default_limits();

		ASSERT_EQ(VMF_OK,
			vmf_decoder_create(&options, &h.decoder, nullptr));
		ASSERT_EQ(VMF_OK, decode(h, input, limits));
		vmf_decoder_destroy(h.decoder);
		h.decoder = nullptr;
	}
	key[0] = 'x';
	auto *header = vmf_decoded_pdu_header(h.pdu);

	ASSERT_EQ(2u, header->message_count);
	EXPECT_EQ(1u, header->messages[1].file_name.value.size);
	EXPECT_EQ('x', header->messages[1].file_name.value.data[0]);
	size_t count = 0;
	const auto *events = vmf_decoded_pdu_events(h.pdu, &count);

	std::vector<const vmf_decoded_event *> fields;

	for (size_t i = 0; i < count; ++i)
		if (events[i].event.kind == VMF_EVENT_FIELD)
			fields.push_back(events + i);
	ASSERT_EQ(2u, fields.size());
	EXPECT_EQ(0u, fields[0]->descriptor_index);
	EXPECT_EQ(1u, fields[1]->descriptor_index);
	EXPECT_EQ(0u, fields[1]->schema_index);
	EXPECT_EQ(0u, fields[1]->index_position);
	EXPECT_EQ(nullptr, fields[1]->event.index);
	EXPECT_EQ(nullptr, fields[1]->event.schema);
	EXPECT_EQ("value", std::string(fields[1]->key.data,
		fields[1]->key.size));
	EXPECT_EQ(fields[0]->key.data, fields[1]->key.data);
	EXPECT_EQ(0x5au,
		fields[1]->event.as.field.value.unsigned_integer.value);
}

TEST_P(Collected, PreservesFullRepeatPath)
{
	managed_consumer fixture;
	managed_consumer_initialize(&fixture);
	auto input = fixtures::packet(VMF_ENVELOPE_D1, {0, 7, 11, 255});
	auto options = vmf_options_for_schemas(&fixture.set);
	auto limits = vmf_decode_default_limits();
	handles h;

	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &h.decoder, nullptr));
	ASSERT_EQ(VMF_OK, decode(h, input, limits));
	size_t count;
	auto *events = vmf_decoded_pdu_events(h.pdu, &count);
	size_t fields = 0;

	for (size_t i = 0; i < count; ++i) {
		const auto &event = events[i];

		if (event.event.kind != VMF_EVENT_FIELD)
			continue;
		ASSERT_EQ(2u, event.path_count);
		EXPECT_EQ(10u, event.path[0].id);
		EXPECT_EQ(fields / 2, event.path[0].occurrence);
		EXPECT_EQ(20u, event.path[1].id);
		EXPECT_EQ(fields % 2, event.path[1].occurrence);
		++fields;
	}
	EXPECT_EQ(4u, fields);
}

TEST_P(Collected, CoalescesBitAndTextChunksAndPreservesAbsence)
{
	fixtures::example_schema schema = {};

	schema.schema.message_number = {1, 1};
	schema.schema.indexes = schema.indexes;
	schema.set = {VMF_ENVELOPE_D, &schema.schema, 1, {}};
	schema.set.standard.kind = VMF_STANDARD_RAW_CODE;
	auto *text = fixtures::add_index(&schema, 1, 0, 64);
	auto *bits = fixtures::add_index(&schema, 2, 0, 41);
	auto *optional = fixtures::optional_index(&schema, 3, 2);

	text->encode_type = VMF_ENCODE_TEXT;
	vmf_index_refinements refinement = {};

	refinement.text_encoding = VMF_TEXT_UTF_8;
	text->refinements = &refinement;
	bits->encode_type = VMF_ENCODE_BITS;
	optional->key = {"optional", 8};

	/* Eight UTF-8 octets, 41 bits, a false FPI and six zero pad bits. */
	auto input = fixtures::packet(VMF_ENVELOPE_D,
		{'a', 'b', 0xe2, 0x82, 0xac, 'x', 'y', 'z',
			1, 2, 3, 4, 5, 1});
	auto options = vmf_options_for_schemas(&schema.set);

	options.limits.field_chunk_bytes = 4;
	auto limits = vmf_decode_default_limits();
	handles h;

	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &h.decoder, nullptr));
	ASSERT_EQ(VMF_OK, decode(h, input, limits));
	size_t count;
	const auto *events = vmf_decoded_pdu_events(h.pdu, &count);

	std::vector<const vmf_decoded_event *> fields;
	const vmf_decoded_event *absent = nullptr;

	for (size_t i = 0; i < count; ++i) {
		if (events[i].event.kind == VMF_EVENT_FIELD)
			fields.push_back(events + i);
		if (events[i].event.kind == VMF_EVENT_ABSENT)
			absent = events + i;
	}
	ASSERT_EQ(2u, fields.size());
	EXPECT_EQ(VMF_FIELD_TEXT, fields[0]->event.field_kind);
	const auto &decoded_text = fields[0]->event.as.field.value.text;

	EXPECT_TRUE(decoded_text.last);
	EXPECT_EQ("ab\xe2\x82\xacxyz",
		std::string(decoded_text.data, decoded_text.size));
	EXPECT_EQ(0u, fields[0]->event.as.field.offset_units);
	EXPECT_EQ(8u, fields[0]->event.as.field.total_units);
	EXPECT_EQ(VMF_FIELD_BITS, fields[1]->event.field_kind);
	const auto &decoded_bits = fields[1]->event.as.field.value.bits;

	EXPECT_EQ(41u, decoded_bits.bit_count);
	EXPECT_TRUE(decoded_bits.last);
	const std::vector<uint8_t> expected = {1, 2, 3, 4, 5, 1};

	EXPECT_EQ(expected, std::vector<uint8_t>(
		decoded_bits.data, decoded_bits.data + 6));
	ASSERT_NE(nullptr, absent);
	EXPECT_EQ("optional", std::string(absent->key.data, absent->key.size));
}

TEST(OwnedDecode, ReportsUnknownDescriptorAndInspectsItsHeader)
{
	auto input = fixtures::packet(VMF_ENVELOPE_C, {0x5a});
	auto options = fixtures::options(VMF_ENVELOPE_C);
	auto limits = vmf_decode_default_limits();
	vmf_decode_error error = {};
	handles h;

	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &h.decoder, nullptr));
	EXPECT_EQ(VMF_UNKNOWN_MESSAGE, vmf_decode_pdu(h.decoder,
		input.data(), input.size(), &limits, &h.pdu, &error));
	EXPECT_EQ(nullptr, h.pdu);
	EXPECT_TRUE(error.identity_present);
	EXPECT_EQ(0u, error.codec.message_index);
	EXPECT_EQ(1u, error.identity.message_number);

	ASSERT_EQ(VMF_OK, vmf_inspect_envelope(h.decoder,
		input.data(), input.size(), &limits, &h.pdu, &error));
	ASSERT_EQ(1u, vmf_decoded_pdu_header(h.pdu)->message_count);
	EXPECT_EQ(input.size() - 1, error.consumed);
	EXPECT_EQ(VMF_ENVELOPE_C, vmf_decoded_pdu_profile(h.pdu));
	size_t count = 0;

	ASSERT_NE(nullptr, vmf_decoded_pdu_events(h.pdu, &count));
	EXPECT_EQ(1u, count);
}

TEST(OwnedDecode, RejectsTrailingBytesAndHonorsIndependentLimits)
{
	const uint8_t shortened[] = {0xef, 0, 0, 0, 0x15, 0, 0, 0, 0xff};
	auto options = fixtures::options(VMF_ENVELOPE_D);
	auto limits = vmf_decode_default_limits();
	vmf_decode_error error = {};
	handles h;

	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &h.decoder, nullptr));
	EXPECT_EQ(VMF_MALFORMED, vmf_decode_pdu(h.decoder, shortened,
		sizeof(shortened), &limits, &h.pdu, &error));
	EXPECT_EQ(nullptr, h.pdu);
	EXPECT_TRUE(error.trailing_input);
	EXPECT_EQ(8u, error.consumed);
	limits.max_events = 1;
	EXPECT_EQ(VMF_LIMIT_EXCEEDED, vmf_decode_pdu(h.decoder, shortened,
		8, &limits, &h.pdu, &error));
	EXPECT_EQ(nullptr, h.pdu);
	limits.max_events = 2;
	limits.max_working_bytes = 1;
	EXPECT_EQ(VMF_LIMIT_EXCEEDED, vmf_decode_pdu(h.decoder, shortened,
		8, &limits, &h.pdu, &error));
	EXPECT_EQ(nullptr, h.pdu);
	limits = vmf_decode_default_limits();
	EXPECT_EQ(VMF_TRUNCATED, vmf_decode_pdu(h.decoder, shortened,
		7, &limits, &h.pdu, &error));
	EXPECT_EQ(nullptr, h.pdu);
	EXPECT_FALSE(error.trailing_input);
	ASSERT_EQ(VMF_OK, vmf_decode_pdu(h.decoder, shortened,
		8, &limits, &h.pdu, &error));
	EXPECT_EQ(0u, vmf_decoded_pdu_header(h.pdu)->message_count);
	size_t count = 0;

	const auto *events = vmf_decoded_pdu_events(h.pdu, &count);

	ASSERT_EQ(2u, count);
	EXPECT_EQ(VMF_EVENT_PDU_END, events[1].event.kind);
}

struct budget_probe {
	size_t calls = 0;
	size_t live = 0;
	size_t fail_at = SIZE_MAX;
};

static void *track_allocate(void *user, size_t bytes)
{
	auto *tracker = static_cast<budget_probe *>(user);

	if (tracker->calls++ == tracker->fail_at)
		return nullptr;
	void *memory = std::malloc(bytes);

	if (memory)
		++tracker->live;
	return memory;
}

static void track_free(void *user, void *memory)
{
	auto *tracker = static_cast<budget_probe *>(user);

	--tracker->live;
	std::free(memory);
}

TEST(OwnedDecode, CallerStorageOutlivesTheDecoderAndCanBeReused)
{
	budget_probe tracker;
	vmf_allocator allocator = {track_allocate, track_free, &tracker};
	managed_consumer fixture;
	managed_consumer_initialize(&fixture);
	auto options = vmf_options_for_schemas(&fixture.set);
	options.allocator = &allocator;
	auto limits = vmf_decode_default_limits();
	limits.max_working_bytes = 65536;
	const auto storage = vmf_decode_storage_layout(&limits);
	ASSERT_EQ(limits.max_working_bytes, storage.size);
	alignas(std::max_align_t) uint8_t first[65536], second[65536];
	auto input = fixtures::packet(VMF_ENVELOPE_D1, {0, 7, 11, 255});
	handles h;
	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &h.decoder, nullptr));
	const size_t calls = tracker.calls;
	tracker.fail_at = calls;
	vmf_decode_error error;
	vmf_decoded_pdu *pdu = nullptr;
	EXPECT_EQ(VMF_INVALID_ARGUMENT, vmf_decode_pdu_into(h.decoder,
		input.data(), input.size(), &limits, first + 1,
		sizeof(first) - 1,
		&pdu, &error));
	EXPECT_EQ(VMF_BUFFER_TOO_SMALL, vmf_decode_pdu_into(h.decoder,
		input.data(), input.size(), &limits, first, 64, &pdu, &error));
	EXPECT_EQ(nullptr, pdu);
	ASSERT_EQ(VMF_OK, vmf_decode_pdu_into(h.decoder, input.data(),
		input.size(), &limits, first, sizeof(first), &pdu, &error));
	ASSERT_EQ(static_cast<void *>(pdu), static_cast<void *>(first));
	size_t count = 0;
	auto *events = vmf_decoded_pdu_events(pdu, &count);
	ASSERT_GT(count, 2u);
	EXPECT_EQ(VMF_EVENT_ENVELOPE, events[0].event.kind);
	EXPECT_EQ(VMF_EVENT_PDU_END, events[count - 1].event.kind);
	vmf_decoded_pdu *other = nullptr;
	ASSERT_EQ(VMF_OK, vmf_inspect_envelope_into(h.decoder, input.data(),
		input.size(), &limits, second, sizeof(second), &other, &error));
	EXPECT_EQ(calls, tracker.calls);
	vmf_decoder_destroy(h.decoder);
	h.decoder = nullptr;
	EXPECT_EQ(0u, tracker.live);
	EXPECT_EQ(1u, vmf_decoded_pdu_header(other)->message_count);
	EXPECT_EQ(1u, vmf_decoded_pdu_header(pdu)->message_count);
	vmf_decoded_pdu_destroy(pdu);
	vmf_decoded_pdu_destroy(other);
}

TEST(OwnedDecode, CallerCapacityAndErrorsLeaveTheDecoderReusable)
{
	managed_consumer fixture;
	managed_consumer_initialize(&fixture);
	auto options = vmf_options_for_schemas(&fixture.set);
	auto packet = fixtures::packet(VMF_ENVELOPE_D1, {0, 7, 11, 255});
	vmf_decode_limits limits = vmf_decode_default_limits();
	alignas(std::max_align_t) uint8_t storage[16384];
	handles h;
	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &h.decoder, nullptr));
	vmf_decode_error error = {};
	size_t lo = 0, hi = sizeof(storage);
	auto read = [&](size_t capacity) {
		return vmf_decode_pdu_into(h.decoder, packet.data(),
			packet.size(), &limits, storage, capacity, &h.pdu,
			&error);
	};
	ASSERT_EQ(VMF_OK, read(hi));
	while (lo + 1 < hi) {
		size_t mid = lo + (hi - lo) / 2;
		vmf_status status = read(mid);
		if (status == VMF_OK)
			hi = mid;
		else {
			ASSERT_EQ(VMF_BUFFER_TOO_SMALL, status);
			EXPECT_EQ(nullptr, h.pdu);
			EXPECT_EQ(status, error.codec.status);
			lo = mid;
		}
	}
	ASSERT_EQ(VMF_OK, read(hi));
	EXPECT_EQ(VMF_BUFFER_TOO_SMALL, read(hi - 1));
	EXPECT_EQ(nullptr, h.pdu);
	limits.max_working_bytes = hi - 1;
	EXPECT_EQ(VMF_LIMIT_EXCEEDED, read(sizeof(storage)));
	EXPECT_EQ(nullptr, h.pdu);
	limits = vmf_decode_default_limits();
	packet.push_back(0);
	EXPECT_EQ(VMF_MALFORMED, read(sizeof(storage)));
	EXPECT_TRUE(error.trailing_input);
	EXPECT_EQ(nullptr, h.pdu);
	packet.pop_back();
	ASSERT_EQ(VMF_OK, read(hi));
	EXPECT_EQ(VMF_INVALID_ARGUMENT, vmf_inspect_envelope_into(h.decoder,
		packet.data(), packet.size(), &limits, nullptr, 0, &h.pdu,
		&error));
	EXPECT_EQ(nullptr, h.pdu);
	EXPECT_EQ(0u, error.consumed);
	ASSERT_EQ(VMF_OK, read(hi));
}

TEST(OwnedDecode, RollsBackPartialOwnershipAfterAllocationFailure)
{
	budget_probe tracker;
	vmf_allocator allocator = {track_allocate, track_free, &tracker};
	managed_consumer fixture;
	managed_consumer_initialize(&fixture);
	auto options = vmf_options_for_schemas(&fixture.set);
	options.allocator = &allocator;
	handles h;

	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &h.decoder, nullptr));
	size_t decoder_blocks = tracker.live;
	auto input = fixtures::packet(VMF_ENVELOPE_D1, {0, 7, 11, 255});
	auto limits = vmf_decode_default_limits();

	for (size_t i = 0; i < 128; ++i) {
		tracker.fail_at = tracker.calls + i;
		auto status = vmf_decode_pdu(h.decoder, input.data(),
			input.size(), &limits, &h.pdu, nullptr);

		if (status == VMF_OK) {
			vmf_decoded_pdu_destroy(h.pdu);
			h.pdu = nullptr;
			EXPECT_EQ(decoder_blocks, tracker.live);
			return;
		}
		ASSERT_EQ(VMF_OUT_OF_MEMORY, status);
		EXPECT_EQ(nullptr, h.pdu);
		EXPECT_EQ(decoder_blocks, tracker.live);
	}
	FAIL() << "allocation-failure sequence never reached success";
}

} /* namespace */
