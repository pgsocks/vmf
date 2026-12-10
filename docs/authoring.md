# Complete-message authoring

`<vmf/author.h>` and the procedural C++17 forwards in `<vmf/author.hpp>`
provide complete-PDU authoring on top of the managed streaming encoder. Link
`vmf::vmf`; there is no JSON or CLI dependency. Use the streaming API directly
when the application must own incremental publication or inspection/replay.

Load or define and validate the schema registry, resolve canonical message and
index references once, and construct a native revision-specific envelope.
Choose its profile in `options.codec.profile`; named payload editions can use a
different profile from the registry's optional default. The native envelope must
use that revision. Resolve each header's exact body identity with
`vmf_schema_message_id_for_profile` for that profile. The authoring helper
validates those identities against the selected profile.
Supply `vmf_author_field` entries for raw field values and
`vmf_author_control` entries for GPI optional-group presence or FRI/GRI repeat
counts. Addresses include a descriptor position, the canonical message/index
or group/repeat scope, and **every** outer-to-inner repeat occurrence. Occurrence
positions are zero-based; a repeat's own count address excludes that repeat.

```c
vmf_author_options options = vmf_author_options_for_schemas(schemas);
options.codec.profile = VMF_ENVELOPE_D1;
vmf_author_result *result = NULL;
vmf_author_error error;
vmf_status status = vmf_author_encode(&options, &envelope,
	fields, field_count, controls, control_count, &result, &error);
if (status == VMF_OK) {
	/* Consume vmf_author_result_data/size before destroying result. */
}
vmf_author_result_destroy(result);
```

The function validates every supplied entry before encoding, including entries
in inactive branches and beyond a currently selected dynamic repeat count.
`vmf_author_validate_address`, `vmf_author_validate_field`, and
`vmf_author_validate_control` expose the same static checks independently of
an input event. They require an already validated registry. Scope inspection
returns the canonical control definition, repeat ancestry and absolute bounds.
`vmf_author_validate_header` checks authored envelope syntax and exact body
identities without requiring field values.

For managed streaming with identities generated from canonical schema
references, use `vmf_encoder_begin_schema_pdu`. It derives body identities for
the encoder's profile while retaining caller-supplied header metadata. Complete
authoring continues to take exact identities in its native envelope.

Optional field presence follows whether its complete raw entry exists. Optional
groups use an explicit GPI control when supplied; otherwise descendant field
and positive control membership determines presence at the current occurrence
path prefix. Fixed repeats, scalar-derived counts, conditional branches,
ordering and padding come from the schema and managed encoder. Constants,
preceding scalar length fields, and scalar/indicator repeat counts are explicit
inputs. The authoring helper does not guess application semantics or fill a
mandatory value. A missing active mandatory value or contradictory length/count
fails and returns no output.

Only envelope sizes are derived. Caller headers and field values are immutable
and remain borrowed during the synchronous call; complete text and binary spans
must set `last=true`. Text is counted UTF-8 interpreted using the schema's wire
encoding. Bits have an explicit bit count and zero unused high bits. The helper
measures and emits the same raw entries in separate managed passes. The result
owns its complete output and per-descriptor measurements. No partial bytes are
published and no file I/O occurs.

Use the activity getters to distinguish consumed values/controls from valid
dormant configuration. Unused entries are successful: deciding whether omitted
application data warrants a warning or a failure belongs to the caller. Errors
identify the offending input entry or missing canonical field/control, descriptor
and complete repeat path. Error paths copy the first 64 components and report
the full length; applications using deeper custom limits must account for that
explicit diagnostic truncation.

The default memory budget is 64 MiB and includes codec storage, output, activity
and measurement arrays. The caller's borrowed input storage is excluded.
Custom paired allocator callbacks apply to every owned allocation and must remain
callable through result destruction. Failures release every partial allocation.
Normal output uses 64 KiB slices; smaller slices can verify output exhaustion.
The entry/request match is a bounded linear scan, suitable for configured
message authoring with modest mapping tables.

## Reuse a schema across events

Use `vmf_prepared_schema_create` with the codec options to validate and
resolve a registry for one profile and set of limits. An encoder or decoder
created from the prepared schema owns its mutable state. Call its reset
function between PDUs to reuse that storage, including after a failed event.
Keep the immutable registry and prepared schema alive until their codecs
and author workspaces have been destroyed. Each caller uses its own mutable
workspace.

```c
vmf_prepared_schema *prepared = NULL;
vmf_author_workspace *workspace = NULL;
vmf_author_result *result = NULL;
vmf_author_error error;
vmf_status status = vmf_prepared_schema_create(&options.codec, &prepared, NULL);
if (status == VMF_OK)
	status = vmf_author_workspace_create(prepared, &options, &workspace,
		&error);
if (status == VMF_OK)
	status = vmf_author_workspace_encode(workspace, &envelope,
		fields, field_count, controls, control_count, &result, &error);
if (status == VMF_OK) {
	/* Consume the PDU or keep the result independently of workspace reuse. */
}
vmf_author_result_destroy(result);
vmf_author_workspace_destroy(workspace);
vmf_prepared_schema_destroy(prepared);
```

Create the workspace once per caller for repeated authoring. It reuses one
encoder for both measurement and emission and indexes assignments and group
membership once per event. Duplicate errors refer to the original input
positions. The authoring budget covers mutable workspace allocations and
the result under construction. Prepared schema storage and any prior results
belong to their respective owners. A result retains a copy of the allocator
callbacks, whose user state must survive until the result is released.

New authoring rejects all security groups and material, including authentication
bytes and signed acknowledgments, and rejects unsupported compression. The helper
does not authenticate messages. Raw envelope inspection and event replay retain
their separate codec behavior.

## Owning decoded packets

Include `<vmf/decode.h>` for the complete-input helpers. Create a decoder
for the desired profile and registry, then call `vmf_decode_pdu` with a
complete packet and explicit collection limits. A shortened envelope uses
the caller's selected C, D or D1 profile. Call `vmf_inspect_envelope` to
collect only the header, even for packets with an unregistered body schema.
Envelope inspection reports the header length in `vmf_decode_error.consumed`.

A successful result owns the logical envelope, a sequence of native events
and the field data. It can outlive the decoder and registry. Message and
field positions identify their source descriptors and canonical indexes.
Field events coalesce chunks and preserve exact bit counts and raw enum or
scaled codes. The result retains group and absence events and provides the
complete repeat occurrence path. The library copies each field key once
per canonical index.

The limits bound retained events and both transient and retained collection
allocations. An exhausted limit returns `VMF_LIMIT_EXCEEDED`. A failed
collection publishes no result. Its optional diagnostic reports consumed
bytes, the codec location and the offending message identity when available.
Full decode requires an exact packet boundary. Inspect the trailing-input
flag to distinguish a complete sized packet followed by extra input.

Both operations reset the decoder before and after collection. Use the same
decoder again after a successful or failed collection. Destroy each owned
result with `vmf_decoded_pdu_destroy`. With a custom allocator, keep the
allocator user state live until those results have been released.
