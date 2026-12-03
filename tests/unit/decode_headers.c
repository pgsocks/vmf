#include <vmf/decode.h>

int vmf_decode_c_consumer(void)
{
	vmf_decode_limits limits = vmf_decode_default_limits();
	vmf_decoded_pdu *result = NULL;
	vmf_decode_error error = {0};

	vmf_decoded_pdu_destroy(result);
	return limits.max_events > 0 &&
		vmf_decode_pdu(NULL, NULL, 0, &limits, &result, &error) ==
			VMF_INVALID_ARGUMENT &&
		error.codec.status == VMF_INVALID_ARGUMENT && result == NULL;
}
