#ifndef VMF_DECODE_HPP_INCLUDED
#define VMF_DECODE_HPP_INCLUDED

#include <vmf/decode.h>

namespace vmf
{

using decode_limits = ::vmf_decode_limits;
using decode_error = ::vmf_decode_error;
using decoded_event = ::vmf_decoded_event;
using decoded_pdu = ::vmf_decoded_pdu;

using ::vmf_decode_default_limits;
using ::vmf_decode_pdu;
using ::vmf_inspect_envelope;
using ::vmf_decode_storage_layout;
using ::vmf_inspect_storage_layout;
using ::vmf_decode_pdu_into;
using ::vmf_inspect_envelope_into;
using ::vmf_decoded_pdu_envelope;
using ::vmf_decoded_pdu_header;
using ::vmf_decoded_pdu_profile;
using ::vmf_decoded_pdu_events;
using ::vmf_decoded_pdu_destroy;

} /* namespace vmf */
#endif
