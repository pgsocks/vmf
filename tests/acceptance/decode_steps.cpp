#include <gtest/gtest.h>
#include <cstddef>
#include <cucumber-cpp/autodetect.hpp>
#include <vmf/decode.h>
#include "../unit/fixtures.hpp"

namespace
{

struct inspection_context {
	std::vector<uint8_t> packet;
	alignas(std::max_align_t) uint8_t storage[4096];
	vmf_decoder *decoder = nullptr;
	vmf_decoded_pdu *result = nullptr;

	~inspection_context()
	{
		vmf_decoded_pdu_destroy(result);
		vmf_decoder_destroy(decoder);
	}
};

GIVEN("^a synthetic VMF packet with an unregistered body schema$")
{
	cucumber::ScenarioScope<inspection_context> context;
	auto *c = context.get();
	auto options = fixtures::options(VMF_ENVELOPE_C);

	c->packet = fixtures::packet(VMF_ENVELOPE_C, {0x5a});
	ASSERT_EQ(VMF_OK, vmf_decoder_create(&options, &c->decoder, nullptr));
}

WHEN("^I inspect the complete VMF envelope$")
{
	cucumber::ScenarioScope<inspection_context> context;
	auto *c = context.get();
	auto limits = vmf_decode_default_limits();
	vmf_decode_error error = {};

	ASSERT_EQ(VMF_OK, vmf_inspect_envelope(c->decoder, c->packet.data(),
		c->packet.size(), &limits, &c->result, &error));
	EXPECT_EQ(c->packet.size() - 1, error.consumed);
}

WHEN("^I inspect the envelope into my own aligned buffer$")
{
	cucumber::ScenarioScope<inspection_context> context;
	auto *c = context.get();
	auto limits = vmf_decode_default_limits();
	limits.max_working_bytes = sizeof(c->storage);
	vmf_decode_error error = {};

	ASSERT_EQ(VMF_OK, vmf_inspect_envelope_into(c->decoder,
		c->packet.data(), c->packet.size(), &limits, c->storage,
		sizeof(c->storage), &c->result, &error));
	EXPECT_EQ(static_cast<void *>(c->storage),
		static_cast<void *>(c->result));
	EXPECT_EQ(c->packet.size() - 1, error.consumed);
}

THEN("^the owned header identifies the unregistered message$")
{
	cucumber::ScenarioScope<inspection_context> context;
	auto *c = context.get();

	vmf_decoder_destroy(c->decoder);
	c->decoder = nullptr;
	const vmf_header_fields *header = vmf_decoded_pdu_header(c->result);

	ASSERT_NE(nullptr, header);
	ASSERT_EQ(1u, header->message_count);
	EXPECT_EQ(2u, header->messages[0].id.user_message_format);
	EXPECT_EQ(1u, header->messages[0].id.functional_area);
	EXPECT_EQ(1u, header->messages[0].id.message_number);
}

} /* namespace */
