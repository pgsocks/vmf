#ifndef VMF_DECODE_H_INCLUDED
#define VMF_DECODE_H_INCLUDED

#include <vmf/wire.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bounds apply to one collection. max_events counts retained events after
 * coalescing field chunks. max_working_bytes includes result storage and
 * transient collector allocations, excluding the existing decoder and input.
 * Both limits are positive.
 */
typedef struct vmf_decode_limits {
	size_t max_events;
	size_t max_working_bytes;
} vmf_decode_limits;

/* Return 65536 retained events and 64 MiB of collector working storage. */
vmf_decode_limits vmf_decode_default_limits(void);

/* The codec's diagnostic, consumed bytes and optional offending descriptor
 * identity. A sized PDU followed by extra bytes reports VMF_MALFORMED with
 * trailing_input true. All fields are initialized on every return.
 */
typedef struct vmf_decode_error {
	vmf_error codec;
	size_t consumed;
	bool trailing_input;
	bool identity_present;
	vmf_message_id identity;
} vmf_decode_error;

/* Snapshot of a native event. Canonical schema and index pointers in event
 * are NULL. Positions are zero-based, or SIZE_MAX when unavailable. key is
 * shared by occurrences of the same canonical field. A repeat-body begin
 * or end includes that occurrence in path. A complete FIELD has offset 0,
 * with its original total_units and all chunk data in a single final value.
 */
typedef struct vmf_decoded_event {
	vmf_event event;
	size_t descriptor_index;
	size_t schema_index;
	size_t index_position;
	vmf_string key;
	const vmf_repeat_occurrence *path;
	size_t path_count;
} vmf_decoded_event;

typedef struct vmf_decoded_pdu vmf_decoded_pdu;

/* Decode exactly one complete PDU, including a header-only PDU. All inputs
 * except data for an empty span and error are required. The decoder is reset
 * at the beginning and end of a valid call. No input pointers are retained.
 * On OK, result owns all events, metadata and field storage. Otherwise result
 * is NULL. Results may outlive the decoder and registry. The copied decoder
 * allocator and its user state must remain usable through result destruction.
 */
vmf_status vmf_decode_pdu(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, vmf_decoded_pdu **result,
	vmf_decode_error *error);

/* Same ownership and error rules. Inspect just the envelope, consuming its
 * exact header length and leaving any following bytes uninterpreted. The
 * decoder may be created without a schema. The result has one ENVELOPE event.
 */
vmf_status vmf_inspect_envelope(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, vmf_decoded_pdu **result,
	vmf_decode_error *error);

/* Upper bounds for an aligned caller-owned result block. Invalid inputs
 * yield {0, 0}. For inspection, codec_limits are the decoder's limits.
 */
vmf_layout vmf_decode_storage_layout(const vmf_decode_limits *limits);
vmf_layout vmf_inspect_storage_layout(const vmf_decode_limits *limits,
	const vmf_limits *codec_limits);

/* Collect into aligned caller storage. Storage must be disjoint from the
 * decoder, input, and live results. A smaller block may suffice for a
 * particular input; insufficient capacity returns BUFFER_TOO_SMALL.
 * Exceeding a configured limit returns LIMIT_EXCEEDED. No allocator is
 * called. The result starts at storage and its views live until the caller
 * reuses the block. Destroying this result does not free the block.
 */
vmf_status vmf_decode_pdu_into(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, void *storage,
	size_t capacity, vmf_decoded_pdu **result, vmf_decode_error *error);
vmf_status vmf_inspect_envelope_into(vmf_decoder *decoder, const uint8_t *data,
	size_t size, const vmf_decode_limits *limits, void *storage,
	size_t capacity, vmf_decoded_pdu **result, vmf_decode_error *error);

/* All borrowed views survive until result destruction. NULL yields NULL or
 * UNSPECIFIED. The optional event count is set on every return.
 */
const vmf_envelope_event *vmf_decoded_pdu_envelope(
	const vmf_decoded_pdu *result);
const vmf_header_fields *vmf_decoded_pdu_header(const vmf_decoded_pdu *result);
vmf_envelope_version vmf_decoded_pdu_profile(const vmf_decoded_pdu *result);
const vmf_decoded_event *vmf_decoded_pdu_events(const vmf_decoded_pdu *result,
	size_t *count);
void vmf_decoded_pdu_destroy(vmf_decoded_pdu *result);

#ifdef __cplusplus
}
#endif
#endif
