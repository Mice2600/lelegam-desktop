/*
Lelegam fork — Reader Mode: the local MTProto responder. See reader_mode.h.

In reader mode MTP::Instance never opens a socket. Every request it is handed is
routed here instead, answered from the archive, and delivered back through
MTP::Instance::processCallback exactly as a real reply would have been. The
client above the network layer is untouched and cannot tell the difference.

Anything this does not answer comes back as a plain RPC error, which is also how
every write method (sendMessage, readHistory, …) is refused: an archive can
never be mutated, by construction rather than by a UI check.
*/
#pragma once

namespace MTP {
class Instance;
namespace details {
class SerializedRequest;
} // namespace details
} // namespace MTP

namespace Lelegam::Reader {

// Answers one intercepted request. The reply is delivered asynchronously, so
// callers see the same "never completes inline" behaviour as the network.
void HandleRequest(
	not_null<MTP::Instance*> instance,
	mtpRequestId requestId,
	const MTP::details::SerializedRequest &request);

} // namespace Lelegam::Reader
